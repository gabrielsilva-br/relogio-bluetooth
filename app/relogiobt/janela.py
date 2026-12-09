"""Janela de configuracao e icone na bandeja do Relogio-BT (PySide6)."""
import copy
import os
import threading
from pathlib import Path

from PySide6.QtCore import QSize, Qt, Signal
from PySide6.QtGui import QAction, QIcon, QMovie, QPixmap
from PySide6.QtWidgets import (
    QAbstractItemView, QCheckBox, QFileDialog, QFrame, QGridLayout, QGroupBox, QHBoxLayout,
    QInputDialog, QLabel, QLineEdit, QListWidget, QListWidgetItem, QMainWindow, QMenu, QMessageBox, QPlainTextEdit,
    QProgressBar, QPushButton, QScrollArea, QSlider, QSpinBox, QStackedWidget, QSystemTrayIcon, QVBoxLayout, QWidget,
)

from . import VERSAO, animacao, config, fontes, protocolo as P
from .dispositivo import ATUALIZANDO, CONECTADO, CONECTANDO, NAO_PAREADO, PROCURANDO, SEM_BLUETOOTH, Dispositivo

LARANJA = "#d97757"

ESTILO = f"""
QWidget {{ background: #14120f; color: #f2eee6; font-family: 'Segoe UI', 'Inter', sans-serif; font-size: 10pt; }}
QListWidget#menu {{ background: #1c1915; border: none; padding: 8px; }}
QListWidget#menu::item {{ padding: 10px 12px; border-radius: 8px; margin: 2px 0; }}
QListWidget#menu::item:selected {{ background: #2b2621; color: {LARANJA}; }}
QGroupBox {{ border: 1px solid #2e2924; border-radius: 10px; margin-top: 14px; padding: 12px; }}
QGroupBox::title {{ subcontrol-origin: margin; left: 12px; padding: 0 4px; color: #b9b1a6; }}
QPushButton {{ background: #2b2621; border: 1px solid #3a342e; border-radius: 8px; padding: 7px 14px; }}
QPushButton:hover {{ border-color: {LARANJA}; }}
QPushButton:disabled {{ color: #6b645c; }}
QPushButton#principal {{ background: {LARANJA}; color: #14120f; border: none; font-weight: 600; }}
QPushButton#principal:disabled {{ background: #2b2621; color: #6b645c; }}
QLineEdit, QPlainTextEdit, QSpinBox {{ background: #1c1915; border: 1px solid #3a342e; border-radius: 6px; padding: 5px; }}
QProgressBar {{ background: #1c1915; border: none; border-radius: 4px; height: 8px; text-align: center; }}
QProgressBar::chunk {{ background: {LARANJA}; border-radius: 4px; }}
QLabel#titulo {{ font-size: 16pt; font-weight: 600; }}
QLabel#sutil {{ color: #9a9288; }}
QFrame#cartao {{ background: #1c1915; border-radius: 12px; }}
"""

TEXTO_ESTADO = {
    PROCURANDO: ("Procurando o relógio…", "#9a9288"),
    NAO_PAREADO: ("Relógio encontrado, falta parear", "#e8bc4c"),
    CONECTANDO: ("Conectando…", "#e8bc4c"),
    CONECTADO: ("Conectado", "#60c47c"),
    SEM_BLUETOOTH: ("O Bluetooth do computador está desligado", "#e4584c"),
    ATUALIZANDO: ("Atualizando o firmware…", LARANJA),
}


def _botao(texto, acao, principal=False):
    b = QPushButton(texto)
    if principal:
        b.setObjectName("principal")
    b.clicked.connect(acao)
    return b


def _sutil(texto):
    lb = QLabel(texto)
    lb.setObjectName("sutil")
    lb.setWordWrap(True)
    return lb


class Janela(QMainWindow):
    importado = Signal(str, str, str)   # id, nome, erro ("" = deu certo)
    cidades = Signal(list, str)          # resultados da busca de cidade, erro

    def __init__(self, cfg, disp, firmware_app):
        super().__init__()
        self.cfg = cfg
        self.disp = disp
        self.firmware_app = firmware_app   # (bytes, versao) do firmware que vem com o app, ou None
        self.estado_atual = PROCURANDO
        self.st = {}
        self.setWindowTitle("Relógio BT")
        self.setWindowIcon(QIcon(str(config.recurso("recursos/icone.png"))))
        self.resize(860, 600)
        self.setStyleSheet(ESTILO)

        raiz = QWidget()
        h = QHBoxLayout(raiz)
        h.setContentsMargins(0, 0, 0, 0)
        h.setSpacing(0)
        self.menu = QListWidget()
        self.menu.setObjectName("menu")
        self.menu.setFixedWidth(190)
        for nome in ("Dispositivo", "Telas", "Cartões", "Animações", "Sobre"):
            self.menu.addItem(nome)
        self.paginas = QStackedWidget()
        self.menu.currentRowChanged.connect(self.paginas.setCurrentIndex)
        h.addWidget(self.menu)
        corpo = QVBoxLayout()
        corpo.setContentsMargins(24, 18, 24, 18)
        corpo.addWidget(self._cabecalho())
        corpo.addWidget(self.paginas, 1)
        h.addLayout(corpo, 1)
        self.setCentralWidget(raiz)

        for f in (self._pag_dispositivo, self._pag_telas, self._pag_cartoes, self._pag_animacoes, self._pag_sobre):
            area = QScrollArea()
            area.setWidgetResizable(True)
            area.setFrameShape(QFrame.NoFrame)
            area.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
            area.setWidget(f())
            self.paginas.addWidget(area)
        self.menu.setCurrentRow(0)

        disp.estado.connect(self._ao_estado)
        disp.status.connect(self._ao_status)
        disp.progresso.connect(self._ao_progresso)
        disp.aviso.connect(self._ao_aviso)
        disp.pin_pedido.connect(self._ao_pedir_pin)
        disp.config_mudou.connect(self._ao_config_mudou)
        self.importado.connect(self._ao_importado)
        self.cidades.connect(self._ao_achar_cidades)
        disp.fonte.connect(self._ao_fonte)
        self._atualizar_botoes()

    # ------------------------------------------------------------------ cabecalho

    def _cabecalho(self):
        w = QFrame()
        w.setObjectName("cartao")
        lay = QHBoxLayout(w)
        lay.setContentsMargins(16, 12, 16, 12)
        self.bolinha = QLabel("●")
        self.lb_estado = QLabel()
        self.lb_estado.setObjectName("titulo")
        lay.addWidget(self.bolinha)
        lay.addWidget(self.lb_estado, 1)
        col = QVBoxLayout()
        self.lb_prog = QLabel()
        self.lb_prog.setObjectName("sutil")
        self.barra = QProgressBar()
        self.barra.setFixedWidth(220)
        self.barra.setTextVisible(False)
        col.addWidget(self.lb_prog)
        col.addWidget(self.barra)
        self.lb_prog.hide()
        self.barra.hide()
        lay.addLayout(col)
        self._ao_estado(PROCURANDO)
        return w

    # ------------------------------------------------------------------ paginas

    def _pag_dispositivo(self):
        w = QWidget()
        v = QVBoxLayout(w)

        g = QGroupBox("Relógio")
        f = QVBoxLayout(g)
        self.lb_info = _sutil("Ligue o relógio na tomada e deixe-o perto do computador.")
        f.addWidget(self.lb_info)
        linha = QHBoxLayout()
        self.bt_parear = _botao("Parear relógio", self._parear, principal=True)
        linha.addWidget(self.bt_parear)
        linha.addWidget(_botao("Abrir Bluetooth do Windows", lambda: os.startfile("ms-settings:bluetooth")))
        self.bt_hora = _botao("Acertar a hora agora", lambda: self.disp.pedir("hora"))
        linha.addWidget(self.bt_hora)
        linha.addStretch(1)
        f.addLayout(linha)
        v.addWidget(g)

        g = QGroupBox("Brilho da tela")
        f = QHBoxLayout(g)
        self.sl_brilho = QSlider(Qt.Horizontal)
        self.sl_brilho.setRange(5, 100)
        self.sl_brilho.setValue(int(self.cfg["brilho"]))
        self.lb_brilho = QLabel(f"{self.cfg['brilho']}%")
        self.sl_brilho.valueChanged.connect(lambda x: self.lb_brilho.setText(f"{x}%"))
        self.sl_brilho.sliderReleased.connect(self._brilho)
        f.addWidget(self.sl_brilho, 1)
        f.addWidget(self.lb_brilho)
        v.addWidget(g)

        g = QGroupBox("Firmware")
        f = QVBoxLayout(g)
        self.lb_fw = _sutil("")
        f.addWidget(self.lb_fw)
        linha = QHBoxLayout()
        self.bt_ota = _botao("Atualizar o firmware do relógio", self._atualizar_firmware)
        self.bt_subst = _botao("Substituir o firmware de fábrica…", self._substituir)
        self.bt_fabrica = _botao("Voltar ao firmware de fábrica", self._voltar_fabrica)
        for b in (self.bt_ota, self.bt_subst, self.bt_fabrica):
            linha.addWidget(b)
        linha.addStretch(1)
        f.addLayout(linha)
        v.addWidget(g)

        g = QGroupBox("Este computador")
        f = QVBoxLayout(g)
        self.ck_inicio = QCheckBox("Iniciar o Relógio BT junto com o Windows")
        self.ck_inicio.setChecked(bool(self.cfg.get("iniciar_com_windows", True)))
        self.ck_inicio.toggled.connect(self._inicio)
        f.addWidget(self.ck_inicio)
        linha = QHBoxLayout()
        self.bt_esquecer = _botao("Esquecer o pareamento", self._esquecer)
        linha.addWidget(self.bt_esquecer)
        linha.addStretch(1)
        f.addLayout(linha)
        v.addWidget(g)
        v.addStretch(1)
        return w

    def _pag_telas(self):
        w = QWidget()
        v = QVBoxLayout(w)
        g = QGroupBox("Telas que aparecem no relógio")
        f = QVBoxLayout(g)
        self.ck_telas = {}
        for chave, rotulo in (("relogio", "Relógio (hora e data)"), ("clima", "Clima"),
                              ("musica", "Música tocando no PC (só aparece quando tem música)"), ("animacao", "Animação"),
                              ("cartoes", "Cartões"), ("mensagem", "Mensagem"),
                              ("notificacoes", "Notificações do Windows (aparecem por 10 segundos quando chegam)")):
            ck = QCheckBox(rotulo)
            ck.setChecked(bool(self.cfg["telas"].get(chave, True)))
            self.ck_telas[chave] = ck
            f.addWidget(ck)
        self.ck_nb = QCheckBox("Cartão do notebook (CPU, memória, disco e bateria)")
        self.ck_nb.setChecked(bool(self.cfg.get("cartao_notebook", True)))
        f.addWidget(self.ck_nb)
        linha = QHBoxLayout()
        linha.addWidget(QLabel("Segundos em cada tela:"))
        self.sp_rot = QSpinBox()
        self.sp_rot.setRange(3, 60)
        self.sp_rot.setValue(int(self.cfg["rotacao"]))
        linha.addWidget(self.sp_rot)
        linha.addWidget(_sutil("(o relógio e a animação ficam o dobro)"))
        linha.addStretch(1)
        f.addLayout(linha)
        v.addWidget(g)

        g = QGroupBox("Clima")
        f = QVBoxLayout(g)
        linha = QHBoxLayout()
        self.ed_cidade = QLineEdit(self.cfg["clima"].get("cidade", ""))
        self.ed_cidade.setPlaceholderText("Sua cidade, ex.: Curitiba")
        self.ed_cidade.returnPressed.connect(self._buscar_cidade)
        linha.addWidget(self.ed_cidade, 1)
        self.bt_cidade = _botao("Buscar", self._buscar_cidade)
        linha.addWidget(self.bt_cidade)
        f.addLayout(linha)
        self.lb_cidade = _sutil(self.cfg["clima"].get("completo") or "Nenhuma cidade escolhida.")
        f.addWidget(self.lb_cidade)
        self.lb_fonte_clima = _sutil("")
        f.addWidget(self.lb_fonte_clima)
        f.addWidget(_sutil("O computador busca a previsão (Open-Meteo) a cada 15 minutos e manda para o relógio. "
                           "O relógio continua sem internet."))
        v.addWidget(g)

        g = QGroupBox("Notificações e música")
        f = QVBoxLayout(g)
        self.ck_privado = QCheckBox("Privacidade: mostrar só o nome do app, sem o conteúdo da notificação")
        self.ck_privado.setChecked(bool(self.cfg.get("notif_privado")))
        f.addWidget(self.ck_privado)
        self.lb_fonte_notif = _sutil("Notificações: o Windows pede permissão na primeira vez.")
        self.lb_fonte_musica = _sutil("Música: funciona com Spotify, YouTube no navegador e outros players.")
        f.addWidget(self.lb_fonte_notif)
        f.addWidget(self.lb_fonte_musica)
        v.addWidget(g)

        g = QGroupBox("Mensagem")
        f = QVBoxLayout(g)
        self.tx_msg = QPlainTextEdit(self.cfg.get("mensagem", ""))
        self.tx_msg.setFixedHeight(90)
        self.tx_msg.setPlaceholderText("Ex.: Reunião com a equipe às 14h")
        f.addWidget(self.tx_msg)
        f.addWidget(_sutil("Até 200 caracteres. Emojis e símbolos fora do português aparecem como “?”."))
        v.addWidget(g)
        v.addWidget(_botao("Aplicar no relógio", self._aplicar_telas, principal=True), 0, Qt.AlignLeft)
        v.addStretch(1)
        return w

    def _pag_cartoes(self):
        w = QWidget()
        v = QVBoxLayout(w)
        v.addWidget(_sutil("Até 3 cartões seus, com até 4 linhas. O % é opcional: com ele, a linha ganha uma barra."))
        self.ed_cartoes = []
        for i in range(3):
            c = self.cfg["cartoes"][i]
            g = QGroupBox(f"Cartão {i + 1}")
            grade = QGridLayout(g)
            titulo = QLineEdit(c["titulo"])
            titulo.setPlaceholderText("Título (vazio = cartão desligado)")
            titulo.setMaxLength(24)
            grade.addWidget(titulo, 0, 0, 1, 3)
            linhas = []
            for k in range(4):
                l = c["linhas"][k]
                ro = QLineEdit(l["rotulo"])
                ro.setPlaceholderText("Rótulo")
                ro.setMaxLength(20)
                va = QLineEdit(l["valor"])
                va.setPlaceholderText("Valor")
                va.setMaxLength(20)
                pc = QSpinBox()
                pc.setRange(-1, 100)
                pc.setSpecialValueText("sem barra")
                pc.setSuffix("%")
                pc.setValue(-1 if l.get("pct") is None else int(l["pct"]))
                grade.addWidget(ro, k + 1, 0)
                grade.addWidget(va, k + 1, 1)
                grade.addWidget(pc, k + 1, 2)
                linhas.append((ro, va, pc))
            self.ed_cartoes.append((titulo, linhas))
            v.addWidget(g)
        v.addWidget(_botao("Aplicar no relógio", self._aplicar_cartoes, principal=True), 0, Qt.AlignLeft)
        v.addStretch(1)
        return w

    def _pag_animacoes(self):
        w = QWidget()
        h = QHBoxLayout(w)
        esq = QVBoxLayout()
        self.ls_anim = QListWidget()
        self.ls_anim.setViewMode(QListWidget.IconMode)
        self.ls_anim.setIconSize(QSize(72, 72))
        self.ls_anim.setGridSize(QSize(112, 112))
        self.ls_anim.setMovement(QListWidget.Static)
        self.ls_anim.setResizeMode(QListWidget.Adjust)
        self.ls_anim.setSelectionMode(QAbstractItemView.SingleSelection)
        self.ls_anim.currentItemChanged.connect(self._ao_escolher_anim)
        esq.addWidget(self.ls_anim, 1)
        linha = QHBoxLayout()
        linha.addWidget(_botao("Importar GIF…", self._importar))
        self.bt_remover = _botao("Remover", self._remover_anim)
        linha.addWidget(self.bt_remover)
        linha.addStretch(1)
        esq.addLayout(linha)
        h.addLayout(esq, 3)

        dir_ = QVBoxLayout()
        self.lb_previa = QLabel()
        self.lb_previa.setFixedSize(240, 240)
        self.lb_previa.setAlignment(Qt.AlignCenter)
        self.lb_previa.setStyleSheet("background:#12100e; border-radius: 16px;")
        self.lb_nome_anim = QLabel()
        self.lb_nome_anim.setAlignment(Qt.AlignCenter)
        self.bt_mostrar = _botao("Mostrar no relógio", self._mostrar_anim, principal=True)
        dir_.addWidget(self.lb_previa, 0, Qt.AlignHCenter)
        dir_.addWidget(self.lb_nome_anim)
        dir_.addWidget(self.bt_mostrar)
        dir_.addWidget(_botao("Nenhuma animação", self._sem_anim))
        self.lb_anim_info = _sutil("")
        dir_.addWidget(self.lb_anim_info)
        dir_.addStretch(1)
        h.addLayout(dir_, 2)
        self._movie = None
        self._recarregar_lista()
        return w

    def _pag_sobre(self):
        w = QWidget()
        v = QVBoxLayout(w)
        t = QLabel(f"Relógio BT {VERSAO}")
        t.setObjectName("titulo")
        v.addWidget(t)
        fw = self.firmware_app[1] if self.firmware_app else "—"
        v.addWidget(_sutil(f"Firmware que acompanha o app: {fw}"))
        v.addWidget(_sutil("O relógio funciona só por Bluetooth, sem Wi-Fi e sem internet. Só um computador pareado com o código "
                           "mostrado na tela consegue configurá-lo."))
        v.addWidget(_sutil("Mascote “Bit”: criação original deste projeto. Fonte Inter (SIL Open Font License 1.1). "
                           "Rede de segurança do firmware baseada no sdc2-desk-clock (MIT)."))
        v.addWidget(_botao("Abrir a pasta de registros", lambda: os.startfile(str(config.LOGS))), 0, Qt.AlignLeft)
        v.addStretch(1)
        return w

    # ------------------------------------------------------------------ animacoes

    def _recarregar_lista(self):
        self.ls_anim.blockSignals(True)
        self.ls_anim.clear()
        for chave, nome, arquivo in config.MASCOTES:
            self._add_item(chave, nome, config.recurso(f"recursos/mascote/{arquivo}.gif"))
        for b in self.cfg["biblioteca"]:
            self._add_item("u:" + b["id"], b["nome"], config.arquivos_da_animacao(b["id"])["previa"])
        self.ls_anim.blockSignals(False)
        sel = self.cfg.get("animacao", "m1")
        for i in range(self.ls_anim.count()):
            if self.ls_anim.item(i).data(Qt.UserRole) == sel:
                self.ls_anim.setCurrentRow(i)
                break
        else:
            if self.ls_anim.count():
                self.ls_anim.setCurrentRow(0)
        self._info_anim()

    def _add_item(self, chave, nome, gif):
        it = QListWidgetItem(QIcon(QPixmap(str(gif))) if Path(gif).exists() else QIcon(), nome)
        it.setData(Qt.UserRole, chave)
        it.setData(Qt.UserRole + 1, str(gif))
        self.ls_anim.addItem(it)

    def _ao_escolher_anim(self, it, _anterior=None):
        if not it:
            return
        if self._movie:
            self._movie.stop()
        gif = it.data(Qt.UserRole + 1)
        self._movie = QMovie(gif)
        self._movie.setScaledSize(QSize(200, 200))
        self.lb_previa.setMovie(self._movie)
        self._movie.start()
        self.lb_nome_anim.setText(it.text())
        self.bt_remover.setEnabled(str(it.data(Qt.UserRole)).startswith("u:"))
        self._info_anim()

    def _info_anim(self):
        sel = self.cfg.get("animacao", "m1")
        nomes = {m[0]: m[1] for m in config.MASCOTES} | {"u:" + b["id"]: b["nome"] for b in self.cfg["biblioteca"]}
        atual = "nenhuma" if sel == "off" else nomes.get(sel, sel)
        gravar = "gravadas no relógio (ficam mesmo sem energia)" if self.st.get("dados") == 1 else \
            "enviadas para a memória do relógio (o app reenvia quando reconecta)"
        self.lb_anim_info.setText(f"No relógio agora: {atual}.\nAnimações importadas são {gravar}.")

    def _mostrar_anim(self):
        it = self.ls_anim.currentItem()
        if not it:
            return
        self.cfg["animacao"] = it.data(Qt.UserRole)
        self.cfg["telas"]["animacao"] = True
        self.ck_telas["animacao"].setChecked(True)
        self._salvar()
        self.disp.pedir("aplicar", copy.deepcopy(self.cfg))
        self._info_anim()

    def _sem_anim(self):
        self.cfg["animacao"] = "off"
        self._salvar()
        self.disp.pedir("anim", copy.deepcopy(self.cfg))
        self._info_anim()

    def _importar(self):
        caminho, _ = QFileDialog.getOpenFileName(self, "Escolha um GIF ou imagem", str(Path.home()),
                                                 "Imagens (*.gif *.png *.jpg *.jpeg *.webp)")
        if not caminho:
            return
        nome, ok = QInputDialog.getText(self, "Nome da animação", "Nome:", text=Path(caminho).stem[:24])
        if not ok:
            return
        anim_id = config.novo_id()
        self.lb_anim_info.setText("Convertendo a animação…")

        def converter():
            try:
                arq = config.arquivos_da_animacao(anim_id)
                pequena = animacao.de_gif(caminho, P.RAM_MAX)
                grande = animacao.de_gif(caminho, P.SLOT_MAX)
                arq["pequena"].write_bytes(pequena)
                arq["grande"].write_bytes(grande)
                quadros, atrasos, _ = animacao.decodificar(grande)
                lado = 200
                previas = []
                for q in quadros:
                    f = lado / max(q.size)
                    previas.append(q.resize((max(1, round(q.width * f)), max(1, round(q.height * f))), 0))
                previas[0].save(arq["previa"], save_all=True, append_images=previas[1:], duration=atrasos, loop=0)
                self.importado.emit(anim_id, nome.strip() or "Animação", "")
            except Exception as e:
                self.importado.emit(anim_id, "", str(e))

        threading.Thread(target=converter, daemon=True).start()

    def _ao_importado(self, anim_id, nome, erro):
        if erro:
            QMessageBox.warning(self, "Relógio BT", f"Não consegui converter esta imagem:\n{erro}")
            self._info_anim()
            return
        self.cfg["biblioteca"].append({"id": anim_id, "nome": nome, "slot": None})
        self._salvar()
        self.cfg["animacao"] = "u:" + anim_id
        self._recarregar_lista()
        self._mostrar_anim()

    def _remover_anim(self):
        it = self.ls_anim.currentItem()
        if not it or not str(it.data(Qt.UserRole)).startswith("u:"):
            return
        anim_id = it.data(Qt.UserRole)[2:]
        item = next((b for b in self.cfg["biblioteca"] if b["id"] == anim_id), None)
        if item is None:
            return
        if item.get("slot") is not None and self.estado_atual == CONECTADO:
            self.disp.pedir("apagar_slot", item["slot"])
        self.cfg["biblioteca"].remove(item)
        for p in config.arquivos_da_animacao(anim_id).values():
            try:
                p.unlink()
            except OSError:
                pass
        if self.cfg["animacao"] == "u:" + anim_id:
            self.cfg["animacao"] = "m1"
            self.disp.pedir("anim", copy.deepcopy(self.cfg))
        self._salvar()
        self._recarregar_lista()

    # ------------------------------------------------------------------ clima

    def _buscar_cidade(self):
        nome = self.ed_cidade.text().strip()
        if not nome:
            self.cfg["clima"] = {"cidade": "", "completo": "", "lat": None, "lon": None}
            self.lb_cidade.setText("Nenhuma cidade escolhida.")
            self._salvar()
            self.disp.pedir("aplicar", copy.deepcopy(self.cfg))
            return
        self.bt_cidade.setEnabled(False)
        self.lb_cidade.setText("Procurando…")

        def buscar():
            try:
                self.cidades.emit(fontes.buscar_cidade(nome), "")
            except Exception as e:
                self.cidades.emit([], str(e) or type(e).__name__)

        threading.Thread(target=buscar, daemon=True).start()

    def _ao_achar_cidades(self, lista, erro):
        self.bt_cidade.setEnabled(True)
        if erro or not lista:
            self.lb_cidade.setText("Não encontrei essa cidade." if not erro else
                                   f"Não consegui procurar (o PC está sem internet?): {erro}")
            return
        escolha = lista[0]
        if len(lista) > 1:
            nomes = [c["completo"] for c in lista]
            texto, ok = QInputDialog.getItem(self, "Qual delas?", "Cidade:", nomes, 0, False)
            if not ok:
                self.lb_cidade.setText(self.cfg["clima"].get("completo") or "Nenhuma cidade escolhida.")
                return
            escolha = lista[nomes.index(texto)]
        self.cfg["clima"] = {"cidade": escolha["nome"], "completo": escolha["completo"],
                             "lat": escolha["lat"], "lon": escolha["lon"]}
        self.ed_cidade.setText(escolha["nome"])
        self.lb_cidade.setText(escolha["completo"])
        self.cfg["telas"]["clima"] = True
        self.ck_telas["clima"].setChecked(True)
        self._salvar()
        self.disp.pedir("aplicar", copy.deepcopy(self.cfg))

    def _ao_fonte(self, nome, texto):
        lb = {"clima": self.lb_fonte_clima, "notificacoes": self.lb_fonte_notif, "musica": self.lb_fonte_musica}.get(nome)
        if lb is not None and texto:
            lb.setText(("Notificações: " if nome == "notificacoes" else "Música: " if nome == "musica" else "") + texto)

    # ------------------------------------------------------------------ acoes

    def _salvar(self):
        config.salvar(self.cfg)

    def _aplicar_telas(self):
        for k, ck in self.ck_telas.items():
            self.cfg["telas"][k] = ck.isChecked()
        self.cfg["cartao_notebook"] = self.ck_nb.isChecked()
        self.cfg["notif_privado"] = self.ck_privado.isChecked()
        self.cfg["rotacao"] = self.sp_rot.value()
        self.cfg["mensagem"] = P.latin(self.tx_msg.toPlainText(), 200)
        self._salvar()
        self.disp.pedir("aplicar", copy.deepcopy(self.cfg))
        self._ok_temporario()

    def _aplicar_cartoes(self):
        for i, (titulo, linhas) in enumerate(self.ed_cartoes):
            c = self.cfg["cartoes"][i]
            c["titulo"] = titulo.text().strip()
            c["linhas"] = [{"rotulo": ro.text().strip(), "valor": va.text().strip(),
                            "pct": None if pc.value() < 0 else pc.value()} for ro, va, pc in linhas]
        self._salvar()
        self.disp.pedir("aplicar", copy.deepcopy(self.cfg))
        self._ok_temporario()

    def _ok_temporario(self):
        if self.estado_atual != CONECTADO:
            self.statusBar().showMessage("Salvo. Vai para o relógio quando ele conectar.", 4000)
        else:
            self.statusBar().showMessage("Enviado para o relógio.", 3000)

    def _brilho(self):
        self.cfg["brilho"] = self.sl_brilho.value()
        self._salvar()
        self.disp.pedir("brilho", self.cfg["brilho"])

    def _inicio(self, ligar):
        self.cfg["iniciar_com_windows"] = ligar
        self._salvar()
        try:
            config.iniciar_com_windows(ligar)
        except OSError as e:
            QMessageBox.warning(self, "Relógio BT", f"Não consegui mudar a inicialização: {e}")

    def _parear(self):
        QMessageBox.information(
            self, "Parear relógio",
            "Vou pedir ao relógio para parear.\n\nQuando ele mostrar 6 números na tela, digite-os na próxima janela.\n\n"
            "Se o relógio já foi pareado com outro computador, ele só aceita um novo pareamento nos 3 primeiros "
            "minutos depois de ligado na tomada.")
        self.disp.pedir("parear")

    def _ao_pedir_pin(self):
        pin, ok = QInputDialog.getText(self, "Parear relógio", "Digite os 6 números que aparecem no relógio:")
        pin = "".join(ch for ch in pin if ch.isdigit())
        self.disp.responder_pin(pin if ok and len(pin) == 6 else None)

    def _esquecer(self):
        if QMessageBox.question(self, "Esquecer pareamento",
                                "O relógio vai esquecer este computador e você vai precisar parear de novo. Continuar?") \
                == QMessageBox.Yes:
            self.disp.pedir("esquecer")

    def _atualizar_firmware(self):
        if not self.firmware_app:
            return
        binario, versao = self.firmware_app
        fabrica = self.st.get("outro", "") != "relogiobt"
        texto = f"O relógio vai receber o firmware {versao}, reiniciar e entrar em teste por 10 minutos (o app confirma sozinho)."
        if fabrica:
            texto += ("\n\nATENÇÃO: o firmware de fábrica ainda está guardado no relógio e será APAGADO por esta atualização. "
                      "Depois disso, a única forma de voltar a ele é abrindo o aparelho.")
        if QMessageBox.question(self, "Atualizar firmware", texto + "\n\nContinuar?") == QMessageBox.Yes:
            self.disp.pedir("ota", binario, fabrica)

    def _substituir(self):
        texto = ("Isto copia o firmware atual para o lugar do firmware de fábrica.\n\n"
                 "O que você ganha: animações gravadas no relógio (ficam mesmo sem energia) e atualizações pelo app sempre "
                 "com uma versão anterior de reserva.\n\n"
                 "O que você perde: não dá mais para voltar ao firmware de fábrica (nem ao do mascote do sdc2-desk-clock) "
                 "sem abrir o aparelho e usar o backup que você fez.\n\nContinuar?")
        if QMessageBox.warning(self, "Substituir o firmware de fábrica", texto,
                               QMessageBox.Yes | QMessageBox.No, QMessageBox.No) == QMessageBox.Yes:
            self.disp.pedir("substituir")

    def _voltar_fabrica(self):
        if QMessageBox.question(self, "Voltar ao firmware de fábrica",
                                "O relógio vai reiniciar no firmware de fábrica (com Wi-Fi). Para voltar a este, "
                                "será preciso instalar de novo pelo painel de fábrica. Continuar?") == QMessageBox.Yes:
            self.disp.pedir("voltar_fabrica")

    # ------------------------------------------------------------------ sinais do servico

    def _ao_estado(self, estado):
        self.estado_atual = estado
        texto, cor = TEXTO_ESTADO.get(estado, (estado, "#9a9288"))
        self.lb_estado.setText(texto)
        self.bolinha.setStyleSheet(f"color: {cor}; font-size: 18pt;")
        if hasattr(self, "bt_parear"):
            self._atualizar_botoes()

    def _ao_status(self, st):
        self.st = st
        fabrica = st.get("outro", "") != "relogiobt"
        teste = "" if st.get("kept") == 1 else f" · em teste por mais {int(st.get('teste_ms', 0)) // 60000 + 1} min"
        self.lb_info.setText(f"Firmware {st.get('ver', '?')}{teste} · "
                             f"{'firmware de fábrica guardado' if fabrica else 'firmware de fábrica substituído'} · "
                             f"{'gravação de animações ligada' if st.get('dados') == 1 else 'animações na memória'}")
        fw = self.firmware_app[1] if self.firmware_app else None
        rel = str(st.get("ver", "?"))
        if fw and P.versao_tupla(fw) > P.versao_tupla(rel):
            self.lb_fw.setText(f"Há uma versão nova: {fw} (no relógio: {rel}).")
        else:
            self.lb_fw.setText(f"O relógio está com o firmware {rel}, o mais recente.")
        self._atualizar_botoes()
        self._info_anim()

    def _atualizar_botoes(self):
        con = self.estado_atual == CONECTADO
        st = self.st
        self.bt_parear.setEnabled(self.estado_atual == NAO_PAREADO)
        self.bt_hora.setEnabled(con)
        fw = self.firmware_app[1] if self.firmware_app else None
        self.bt_ota.setEnabled(bool(con and fw and P.versao_tupla(fw) > P.versao_tupla(st.get("ver", "0"))))
        fabrica = st.get("outro", "") != "relogiobt"
        self.bt_subst.setEnabled(con and fabrica)
        self.bt_fabrica.setEnabled(con and fabrica)
        self.bt_esquecer.setEnabled(con)

    def _ao_progresso(self, texto, pct):
        if pct < 0:
            self.lb_prog.hide()
            self.barra.hide()
            return
        self.lb_prog.setText(texto)
        self.barra.setValue(pct)
        self.lb_prog.show()
        self.barra.show()

    def _ao_aviso(self, texto):
        if self.isVisible():
            QMessageBox.information(self, "Relógio BT", texto)
        elif QSystemTrayIcon.isSystemTrayAvailable() and hasattr(self, "bandeja"):
            self.bandeja.showMessage("Relógio BT", texto)

    def _ao_config_mudou(self):
        self.cfg["biblioteca"] = copy.deepcopy(self.disp.cfg["biblioteca"])
        self._salvar()

    # ------------------------------------------------------------------ janela e bandeja

    def criar_bandeja(self, app):
        self.bandeja = QSystemTrayIcon(QIcon(str(config.recurso("recursos/icone.png"))), self)
        self.bandeja.setToolTip("Relógio BT")
        menu = QMenu()
        abrir = QAction("Abrir o Relógio BT", self)
        abrir.triggered.connect(self.mostrar)
        hora = QAction("Acertar a hora", self)
        hora.triggered.connect(lambda: self.disp.pedir("hora"))
        sair = QAction("Sair", self)
        sair.triggered.connect(lambda: self._sair(app))
        for a in (abrir, hora):
            menu.addAction(a)
        menu.addSeparator()
        menu.addAction(sair)
        self.bandeja.setContextMenu(menu)
        self.bandeja.activated.connect(lambda r: self.mostrar() if r == QSystemTrayIcon.Trigger else None)
        self.disp.estado.connect(lambda e: self.bandeja.setToolTip("Relógio BT — " + TEXTO_ESTADO.get(e, (e,))[0]))
        self.bandeja.show()

    def mostrar(self):
        self.showNormal()
        self.raise_()
        self.activateWindow()

    def closeEvent(self, ev):
        if hasattr(self, "bandeja") and self.bandeja.isVisible():
            ev.ignore()
            self.hide()
            self.bandeja.showMessage("Relógio BT", "Continuo rodando aqui na bandeja, mantendo o relógio atualizado.")
        else:
            ev.accept()

    def _sair(self, app):
        self.disp.parar()
        if hasattr(self, "bandeja"):
            self.bandeja.hide()
        app.quit()
