"""
Servico de Bluetooth: uma thread com um loop asyncio que mantem a conexao com o relogio, reenvia a configuracao ao
conectar e executa os pedidos da janela (fila). Fala com a interface so por sinais Qt.
"""
import asyncio
import copy
import logging
import os
import threading
import time

from PySide6.QtCore import QObject, Signal

from . import animacao, config, fontes, protocolo as P

log = logging.getLogger("relogiobt")

PROCURANDO, NAO_PAREADO, CONECTANDO, CONECTADO, SEM_BLUETOOTH, ATUALIZANDO = (
    "procurando", "nao_pareado", "conectando", "conectado", "sem_bluetooth", "atualizando")


def _endereco_int(addr):
    return int(addr.replace(":", "").replace("-", ""), 16)


async def _pareado(endereco):
    """True/False se o Windows diz que o relogio esta pareado; None se nao deu para saber."""
    try:
        from winrt.windows.devices.bluetooth import BluetoothLEDevice
        dev = await BluetoothLEDevice.from_bluetooth_address_async(_endereco_int(endereco))
        if dev is None:
            return None
        return bool(dev.device_information.pairing.is_paired)
    except Exception as e:   # fora do Windows ou API indisponivel
        log.debug("nao consegui consultar o pareamento: %s", e)
        return None


class Dispositivo(QObject):
    estado = Signal(str)            # PROCURANDO, NAO_PAREADO, ...
    status = Signal(dict)           # status lido do relogio
    progresso = Signal(str, int)    # texto, 0..100 (-1 = terminou)
    aviso = Signal(str)             # mensagem para mostrar ao usuario
    pin_pedido = Signal()           # a janela deve perguntar o codigo mostrado no relogio
    config_mudou = Signal()         # o servico alterou a configuracao (ex.: posicao de uma animacao gravada)
    fonte = Signal(str, str)        # (musica|notificacoes|clima, texto da situacao) para a janela

    def __init__(self, cfg):
        super().__init__()
        self.cfg = cfg
        self.loop = None
        self.fila = None
        self.cliente = None
        self.endereco = None
        self.ultimo_status = {}
        self._pin = None
        self._rodando = True
        self.musica = fontes.Musica()
        self.notif = fontes.Notificacoes()
        self._clima_cache = None     # (lat, lon, momento, dados)
        self._sem_cache = False
        self._falhas_cache = 0
        self._thread = threading.Thread(target=self._executar, name="bluetooth", daemon=True)

    # ------------------------------------------------------------------ chamado pela janela

    def iniciar(self):
        self._thread.start()

    def parar(self):
        self._rodando = False
        if self.loop:
            self.loop.call_soon_threadsafe(self.loop.stop)

    def pedir(self, nome, *args):
        """Coloca um pedido na fila: aplicar, hora, brilho, parear, esquecer, ota, substituir, voltar_fabrica, anim."""
        if self.loop and self.fila is not None:
            self.loop.call_soon_threadsafe(self.fila.put_nowait, (nome, args))

    def responder_pin(self, pin):
        if self.loop and self._pin and not self._pin.done():
            self.loop.call_soon_threadsafe(self._pin.set_result, pin)

    # ------------------------------------------------------------------ thread

    def _executar(self):
        self.loop = asyncio.new_event_loop()
        asyncio.set_event_loop(self.loop)
        self.fila = asyncio.Queue()
        try:
            self.loop.run_until_complete(self._principal())
        except RuntimeError:
            pass   # loop parado ao sair

    async def _principal(self):
        from bleak import BleakClient, BleakScanner
        while self._rodando:
            try:
                self.estado.emit(PROCURANDO)
                dev = await BleakScanner.find_device_by_name(P.NOME, timeout=8.0)
                if dev is None:
                    await self._esperar_pedidos(6)
                    continue
                self.endereco = dev.address
                if await _pareado(dev.address) is False:
                    self.estado.emit(NAO_PAREADO)
                    await self._esperar_pedidos(10)
                    continue
                self.estado.emit(CONECTANDO)
                # O Windows guarda a lista de caracteristicas do relogio. Se ela estiver velha (de um firmware antigo),
                # tenta uma vez sem o cache; se o Windows nao aceitar isso, volta ao normal.
                opcoes = {"winrt": {"use_cached_services": False}} if self._sem_cache else {}
                async with BleakClient(dev, timeout=20.0, **opcoes) as c:
                    self.cliente = c
                    await self._ler_status(c)
                    self.estado.emit(CONECTADO)
                    await self._enviar_tudo(c)
                    await self._sessao(c)
            except Exception as e:
                msg = str(e) or type(e).__name__
                log.warning("bluetooth: %s%s", msg, " (sem cache)" if self._sem_cache else "")
                if "was not found" in msg:
                    self._falhas_cache += 1
                    self._sem_cache = not self._sem_cache
                    if self._falhas_cache == 4:
                        self.aviso.emit("O Windows guardou informações antigas do relógio. Para corrigir: abra o Bluetooth "
                                        "do Windows, remova o Relogio-BT e pareie de novo.")
                elif self._sem_cache:
                    self._sem_cache = False
                if "radio" in msg.lower() or "turned off" in msg.lower() or "not available" in msg.lower():
                    self.estado.emit(SEM_BLUETOOTH)
                await self._esperar_pedidos(5)
            finally:
                self.cliente = None

    async def _esperar_pedidos(self, segundos):
        """Espera um tempo, mas atende pedidos que nao precisam de conexao (parear, esquecer)."""
        fim = time.monotonic() + segundos
        while self._rodando and time.monotonic() < fim:
            try:
                nome, args = await asyncio.wait_for(self.fila.get(), timeout=max(0.1, fim - time.monotonic()))
            except asyncio.TimeoutError:
                return
            if nome == "parear":
                await self._parear()
                return
            if nome == "esquecer_windows":
                await self._desparear_windows()
            # os outros pedidos so fazem sentido conectado: a configuracao e reenviada ao conectar

    def _tem_info(self):
        return P.versao_tupla(self.ultimo_status.get("ver", "0")) >= P.VERSAO_INFO

    async def _sessao(self, c):
        ultimo_nb = ultimo_status = 0.0
        ultima_hora = time.monotonic()
        t_musica, t_notif, t_clima = fontes.Temporizador(3), fontes.Temporizador(2), fontes.Temporizador(900)
        self._musica_enviada, self._musica_quando = None, 0.0
        while self._rodando and c.is_connected:
            try:
                nome, args = await asyncio.wait_for(self.fila.get(), timeout=1)
                await self._atender(c, nome, args)
            except asyncio.TimeoutError:
                pass
            if self._tem_info():
                t = self.cfg["telas"]
                if t.get("musica", True) and t_musica.hora():
                    await self._enviar_musica(c)
                if t.get("notificacoes", True) and t_notif.hora():
                    await self._enviar_notificacoes(c)
                if t.get("clima", True) and t_clima.hora():
                    await self._enviar_clima(c)
            agora = time.monotonic()
            if agora - ultima_hora > 600:
                await self._w(c, P.HORA, P.hora())
                ultima_hora = agora
            if self.cfg.get("cartao_notebook") and agora - ultimo_nb > 15:
                await self._w(c, P.CARTAO, self._cartao_notebook())
                ultimo_nb = agora
            if agora - ultimo_status > 30:
                await self._ler_status(c)
                ultimo_status = agora

    # ------------------------------------------------------------------ pedidos

    async def _atender(self, c, nome, args):
        try:
            if nome == "aplicar":
                self.cfg = copy.deepcopy(args[0])
                await self._enviar_tudo(c)
            elif nome == "hora":
                await self._w(c, P.HORA, P.hora())
            elif nome == "brilho":
                await self._w(c, P.CMD, P.cmd(f"brilho {int(args[0])}"))
            elif nome == "anim":
                self.cfg = copy.deepcopy(args[0])
                await self._aplicar_anim(c)
            elif nome == "apagar_slot":
                await self._w(c, P.ANIM, P.anim_apagar(int(args[0])))
                await self._ler_status(c)
            elif nome == "substituir":
                await self._w(c, P.CMD, P.cmd("substituir-fabrica sim"))
                await self._acompanhar_copia(c)
            elif nome == "voltar_fabrica":
                await self._w(c, P.CMD, P.cmd("voltar-fabrica"))
                self.aviso.emit("O relógio está voltando para o firmware de fábrica.")
            elif nome == "ota":
                await self._ota(c, args[0], args[1])
            elif nome == "esquecer":
                await self._w(c, P.CMD, P.cmd("esquecer"))
                await self._desparear_windows()
            elif nome == "parear":
                self.aviso.emit("O relógio já está pareado e conectado.")
            await self._ler_status(c)
        except Exception as e:
            log.warning("pedido %s falhou: %s", nome, e)
            self.aviso.emit(f"Não deu certo ({nome}): {e}")

    # ------------------------------------------------------------------ musica, notificacoes, clima

    async def _enviar_musica(self, c, forcar=False):
        m = await self.musica.ler()
        if m is None:
            pacote = P.musica()
        else:
            pacote = P.musica(m["tocando"], m["posicao"], m["duracao"], m["titulo"], m["artista"])
        chave = pacote.split(b"|")[1:2] + pacote.split(b"|")[4:]   # tudo menos a posicao
        agora = time.monotonic()
        if forcar or chave != self._musica_enviada or (m and m["tocando"] and agora - self._musica_quando >= 9):
            await self._w(c, P.INFO, pacote)
            self._musica_enviada, self._musica_quando = chave, agora
        self.fonte.emit("musica", "Tocando: " + m["titulo"] if m else
                        ("Nada tocando agora." if self.musica.erro is None else "Não consegui ler a música do Windows."))

    async def _enviar_notificacoes(self, c):
        if self.notif.situacao == "desligado":
            await self.notif.preparar()
            self.fonte.emit("notificacoes", {
                "ok": "Funcionando.",
                "negado": "O Windows não liberou o acesso. Abra Configurações > Privacidade > Notificações e permita.",
                "indisponivel": "Este Windows não deixa o app ler as notificações.",
            }.get(self.notif.situacao, ""))
        for app, titulo, corpo in await self.notif.novas():
            if app.lower().startswith("rel\u00f3gio bt") or app == "Relogio-BT":
                continue
            if self.cfg.get("notif_privado"):
                titulo, corpo = "Nova notificação", ""
            await self._w(c, P.INFO, P.notificacao(app, titulo, corpo))
            await asyncio.sleep(0.2)

    async def _enviar_clima(self, c):
        cl = self.cfg.get("clima") or {}
        if cl.get("lat") is None or not cl.get("cidade"):
            await self._w(c, P.INFO, P.clima())
            self.fonte.emit("clima", "Escolha a cidade para ver o clima.")
            return
        try:
            d = await fontes.em_thread(fontes.clima_agora, cl["lat"], cl["lon"])
        except Exception as e:
            log.info("clima: %s", e)
            self.fonte.emit("clima", "Não consegui buscar o clima (sem internet no PC?). Tento de novo em 15 min.")
            return
        await self._w(c, P.INFO, P.clima(cl["cidade"], d["temp"], d["tmin"], d["tmax"], d["icone"], d["umidade"],
                                         d["descricao"]))
        self.fonte.emit("clima", f"{cl['cidade']}: {round(d['temp'])}° e {d['descricao'].lower()}.")

    async def _w(self, c, uuid, dados):
        await c.write_gatt_char(uuid, dados, response=True)

    async def _ler_status(self, c):
        st = P.ler_status(await c.read_gatt_char(P.STATUS))
        self.ultimo_status = st
        self.status.emit(st)
        return st

    def _bloco(self, c):
        mtu = getattr(c, "mtu_size", 23) or 23
        return max(20, min(232, mtu - 3 - 5))

    async def _enviar_tudo(self, c):
        cfg = self.cfg
        t = cfg["telas"]
        await self._w(c, P.HORA, P.hora())
        await self._w(c, P.CMD, P.cmd(f"rotacao {int(cfg['rotacao'])}"))
        await self._w(c, P.CMD, P.cmd(f"brilho {int(cfg['brilho'])}"))
        if self._tem_info():
            await self._w(c, P.CMD, P.telas(t["relogio"], t["cartoes"], t["mensagem"], t["animacao"],
                                            t.get("musica", True), t.get("clima", True), t.get("notificacoes", True)))
        else:
            await self._w(c, P.CMD, P.telas(t["relogio"], t["cartoes"], t["mensagem"], t["animacao"]))
        await self._w(c, P.CARTAO, self._cartao_notebook() if cfg.get("cartao_notebook") else P.cartao(0))
        for i, cart in enumerate(cfg["cartoes"][:3]):
            linhas = [(l["rotulo"], l["valor"], l.get("pct")) for l in cart["linhas"] if l["rotulo"] or l["valor"]]
            await self._w(c, P.CARTAO, P.cartao(i + 1, cart["titulo"], linhas))
        await self._w(c, P.TEXTO, P.texto(cfg.get("mensagem", "")))
        await self._aplicar_anim(c)
        if self._tem_info():
            if t.get("clima", True):
                await self._enviar_clima(c)
            if t.get("musica", True):
                self._musica_enviada = None
                await self._enviar_musica(c, forcar=True)

    def _cartao_notebook(self):
        try:
            import psutil
        except ImportError:
            return P.cartao(0)
        gb = 1024 ** 3
        cpu = psutil.cpu_percent(interval=None)
        mem = psutil.virtual_memory()
        linhas = [("CPU", f"{cpu:.0f}%", cpu),
                  ("Memória", f"{mem.used / gb:.1f} / {mem.total / gb:.0f} GB".replace(".", ","), mem.percent)]
        drive = os.environ.get("SystemDrive", "C:")
        try:
            d = psutil.disk_usage(drive + "\\")
            linhas.append((f"Disco {drive}", f"{d.percent:.0f}%", d.percent))
        except Exception:
            pass
        bat = psutil.sensors_battery() if hasattr(psutil, "sensors_battery") else None
        if bat is not None:
            linhas.append(("Bateria" + (" (na tomada)" if bat.power_plugged else ""), f"{bat.percent:.0f}%", bat.percent))
        return P.cartao(0, "Notebook", linhas)

    async def _aplicar_anim(self, c):
        sel = self.cfg.get("animacao", "m1")
        if not sel.startswith("u:"):
            await self._w(c, P.CMD, P.cmd(f"anim {sel}"))
            return
        item = next((b for b in self.cfg["biblioteca"] if b["id"] == sel[2:]), None)
        if item is None:
            await self._w(c, P.CMD, P.cmd("anim m1"))
            return
        arq = config.arquivos_da_animacao(item["id"])
        st = self.ultimo_status or await self._ler_status(c)
        if st.get("dados") == 1 and arq["grande"].exists():
            slots = int(st.get("slots", 0))
            slot = item.get("slot")
            if slot is not None and slots >> slot & 1:
                await self._w(c, P.CMD, P.cmd(f"anim s{slot}"))
                return
            usados = {b.get("slot") for b in self.cfg["biblioteca"] if b is not item}
            livres = [k for k in range(P.N_SLOTS) if k not in usados]
            if not livres:
                raise RuntimeError("todas as 8 posições do relógio estão ocupadas: apague uma animação")
            slot = livres[0]
            await self._enviar_anim(c, arq["grande"].read_bytes(), slot, item["nome"])
            item["slot"] = slot
            self.config_mudou.emit()
        else:
            await self._enviar_anim(c, arq["pequena"].read_bytes(), P.RAM, item["nome"])

    async def _enviar_anim(self, c, dados, destino, nome):
        bloco = self._bloco(c)
        await self._w(c, P.ANIM, P.anim_inicio(len(dados), destino))
        total = len(dados)
        for pos, pedaco in P.blocos(dados, bloco):
            await self._w(c, P.ANIM, P.anim_dados(pos, pedaco))
            self.progresso.emit(f"Enviando “{nome}”", int(100 * (pos + len(pedaco)) / total))
        await self._w(c, P.ANIM, P.anim_fim(animacao.crc32(dados)))
        self.progresso.emit("", -1)

    async def _acompanhar_copia(self, c):
        for _ in range(240):
            st = await self._ler_status(c)
            copia = int(st.get("copia", 0))
            if copia == 101:
                self.progresso.emit("", -1)
                self.aviso.emit("Pronto: o firmware de fábrica foi substituído. As animações agora podem ser gravadas no relógio.")
                return
            if copia < 0:
                self.progresso.emit("", -1)
                raise RuntimeError("a cópia falhou; o firmware de fábrica pode ter sido apagado, mas este continua funcionando")
            self.progresso.emit("Substituindo o firmware de fábrica", max(1, copia))
            await asyncio.sleep(1)
        self.progresso.emit("", -1)

    async def _ota(self, c, binario, pode_apagar_fabrica):
        self.estado.emit(ATUALIZANDO)
        bloco = self._bloco(c)
        total = len(binario)
        await self._w(c, P.OTA, P.ota_inicio(total, pode_apagar_fabrica))
        try:
            for pos, pedaco in P.blocos(binario, bloco):
                await self._w(c, P.OTA, P.ota_dados(pos, pedaco))
                self.progresso.emit("Atualizando o firmware do relógio", int(100 * (pos + len(pedaco)) / total))
            await self._w(c, P.OTA, P.ota_fim())
        except Exception:
            try:
                await self._w(c, P.OTA, P.ota_cancelar())
            except Exception:
                pass
            self.progresso.emit("", -1)
            raise
        self.progresso.emit("", -1)
        self.aviso.emit("Firmware enviado. O relógio vai reiniciar e o app reconecta sozinho para confirmar a atualização.")

    # ------------------------------------------------------------------ pareamento (Windows)

    async def _pedir_pin(self):
        self._pin = self.loop.create_future()
        self.pin_pedido.emit()
        try:
            return await asyncio.wait_for(self._pin, timeout=120)
        finally:
            self._pin = None

    async def _parear(self):
        if not self.endereco:
            self.aviso.emit("Não encontrei o relógio. Ligue-o na tomada e deixe-o perto do computador.")
            return
        try:
            from winrt.windows.devices.bluetooth import BluetoothLEDevice
            from winrt.windows.devices.enumeration import (DevicePairingKinds, DevicePairingProtectionLevel,
                                                           DevicePairingResultStatus)
        except ImportError:
            self.aviso.emit("O pareamento pelo app só funciona no Windows. Use as configurações de Bluetooth do sistema.")
            return
        dev = await BluetoothLEDevice.from_bluetooth_address_async(_endereco_int(self.endereco))
        if dev is None:
            self.aviso.emit("O Windows não encontrou o relógio. Tente de novo com ele perto do computador.")
            return
        pairing = dev.device_information.pairing
        if pairing.is_paired:
            return
        loop = self.loop

        def ao_pedir(_sender, args):
            adiamento = args.get_deferral()
            fut = asyncio.run_coroutine_threadsafe(self._pedir_pin(), loop)

            def concluir(f):
                try:
                    pin = f.result()
                    if pin:
                        args.accept(pin)
                finally:
                    adiamento.complete()
            fut.add_done_callback(concluir)

        custom = pairing.custom
        token = custom.add_pairing_requested(ao_pedir)
        try:
            res = await custom.pair_async(DevicePairingKinds.PROVIDE_PIN,
                                          DevicePairingProtectionLevel.ENCRYPTION_AND_AUTHENTICATION)
        finally:
            custom.remove_pairing_requested(token)
        if res.status in (DevicePairingResultStatus.PAIRED, DevicePairingResultStatus.ALREADY_PAIRED):
            self.aviso.emit("Relógio pareado!")
        else:
            self.aviso.emit(f"O pareamento não foi concluído ({res.status}). Confira o código e tente de novo "
                            "(o relógio aceita novos pareamentos nos 3 primeiros minutos depois de ligado).")

    async def _desparear_windows(self):
        if not self.endereco:
            return
        try:
            from winrt.windows.devices.bluetooth import BluetoothLEDevice
            dev = await BluetoothLEDevice.from_bluetooth_address_async(_endereco_int(self.endereco))
            if dev is not None and dev.device_information.pairing.is_paired:
                await dev.device_information.pairing.unpair_async()
        except Exception as e:
            log.warning("nao consegui desparear: %s", e)
