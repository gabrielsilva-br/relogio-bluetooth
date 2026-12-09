"""
Conversa com o relogio (firmware Relogio-BT) por Bluetooth.

Instalacao (uma vez):
    pip install bleak

Antes do primeiro uso, pareie o relogio no Windows:
    Configuracoes > Bluetooth e dispositivos > Adicionar dispositivo > Bluetooth > "Relogio-BT"
    O relogio mostra 6 digitos; digite-os no Windows.

Uso:
    python relogio.py hora                 # acerta a hora do relogio com a do PC
    python relogio.py msg "Reuniao 14h"    # mostra um texto na tela
    python relogio.py limpar               # apaga o texto
    python relogio.py brilho 40            # brilho de 5 a 100
    python relogio.py status               # mostra o estado do relogio
    python relogio.py ficar                # fica rodando: hora a cada 10 min + CPU/RAM na tela (opcional: pip install psutil)
    python relogio.py esquecer             # apaga os pareamentos do relogio
    python relogio.py voltar-fabrica       # volta o relogio ao firmware de fabrica
"""

import asyncio
import struct
import sys
import time
import unicodedata

from bleak import BleakClient, BleakScanner

NOME = "Relogio-BT"
UUID_HORA = "7e1a0001-5e2d-4b8a-9c3f-0a1b2c3d4e5f"
UUID_TEXTO = "7e1a0002-5e2d-4b8a-9c3f-0a1b2c3d4e5f"
UUID_CMD = "7e1a0003-5e2d-4b8a-9c3f-0a1b2c3d4e5f"
UUID_STATUS = "7e1a0004-5e2d-4b8a-9c3f-0a1b2c3d4e5f"


def sem_acento(texto):
    """A fonte do relogio so tem ASCII: tira acentos e troca o resto por '?'."""
    t = unicodedata.normalize("NFKD", texto)
    t = "".join(c for c in t if not unicodedata.combining(c))
    return "".join(c if 32 <= ord(c) < 127 else "?" for c in t)[:200]


def pacote_hora():
    agora = int(time.time())
    fuso_min = int(time.localtime().tm_gmtoff // 60)
    return struct.pack("<Ih", agora, fuso_min)


async def achar():
    dev = await BleakScanner.find_device_by_name(NOME, timeout=15.0)
    if dev is None:
        sys.exit(f"Nao encontrei '{NOME}'. O relogio esta ligado e perto do PC?")
    return dev


async def escrever(cliente, uuid, dados):
    await cliente.write_gatt_char(uuid, dados, response=True)


async def um_comando(args):
    dev = await achar()
    async with BleakClient(dev) as c:
        cmd = args[0]
        if cmd == "hora":
            await escrever(c, UUID_HORA, pacote_hora())
            print("Hora enviada.")
        elif cmd == "msg":
            await escrever(c, UUID_TEXTO, sem_acento(" ".join(args[1:])).encode())
            print("Mensagem enviada.")
        elif cmd == "limpar":
            await escrever(c, UUID_CMD, b"limpar")
        elif cmd == "brilho":
            await escrever(c, UUID_CMD, f"brilho {int(args[1])}".encode())
        elif cmd == "status":
            print((await c.read_gatt_char(UUID_STATUS)).decode(errors="replace"))
        elif cmd == "esquecer":
            await escrever(c, UUID_CMD, b"esquecer")
            print("Pareamentos apagados no relogio. Remova 'Relogio-BT' tambem no Windows.")
        elif cmd == "voltar-fabrica":
            await escrever(c, UUID_CMD, b"voltar-fabrica")
            print("O relogio vai reiniciar no firmware de fabrica.")
        else:
            sys.exit(__doc__)


async def ficar():
    try:
        import psutil
    except ImportError:
        psutil = None
    while True:
        try:
            dev = await achar()
            async with BleakClient(dev) as c:
                print("Conectado.")
                ultima_hora = 0
                while c.is_connected:
                    if time.time() - ultima_hora > 600:
                        await escrever(c, UUID_HORA, pacote_hora())
                        ultima_hora = time.time()
                    if psutil:
                        cpu = psutil.cpu_percent(interval=None)
                        ram = psutil.virtual_memory().percent
                        await escrever(c, UUID_TEXTO, f"CPU {cpu:.0f}%  RAM {ram:.0f}%".encode())
                    await asyncio.sleep(30)
        except SystemExit as e:
            print(e)
        except Exception as e:  # conexao caiu: tenta de novo
            print(f"Conexao perdida ({e}). Tentando de novo em 15 s...")
        await asyncio.sleep(15)


def main():
    args = sys.argv[1:]
    if not args:
        sys.exit(__doc__)
    if args[0] == "ficar":
        asyncio.run(ficar())
    else:
        asyncio.run(um_comando(args))


if __name__ == "__main__":
    main()
