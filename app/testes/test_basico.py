"""Testes que rodam sem Bluetooth nem tela: protocolo, formato de animacao e configuracao."""
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from PIL import Image, ImageDraw  # noqa: E402

from relogiobt import animacao, config, fontes, protocolo as P  # noqa: E402


def test_cartao():
    assert P.cartao(1, "Vendas", [("Pedidos", "37", None), ("Meta", "62%", 62)]) == b"1|Vendas|Pedidos;37;|Meta;62%;62"
    assert P.cartao(3) == b"3"
    assert P.cartao(1, "A|B", [("x;y", "1", 150)]) == b"1|A/B|x,y;1;100"


def test_textos():
    assert P.latin("Reunião → às 14h", 200) == "Reunião ? às 14h"
    assert len(P.texto("é" * 300)) <= 200
    assert P.telas(True, False, True, False) == b"telas 1010"
    assert P.telas(True, False, True, False, True, False, True) == b"telas 1010101"


def test_pacotes_binarios():
    assert P.anim_inicio(1000, P.RAM) == b"\x01" + struct.pack("<I", 1000) + b"\xff"
    assert P.anim_dados(7, b"ab") == b"\x02" + struct.pack("<I", 7) + b"ab"
    assert P.ota_inicio(5, True) == b"\x10" + struct.pack("<I", 5) + b"\x01"
    assert P.ler_status(b"ver=0.3 kept=1 outro=relogiobt")["outro"] == "relogiobt"
    assert P.versao_tupla("0.10") > P.versao_tupla("0.9")


def test_versao_do_firmware():
    desc = struct.pack("<III I", 0xABCD5432, 0, 0, 0) + b"0.3".ljust(32, b"\0") + b"relogiobt".ljust(32, b"\0")
    assert P.versao_do_firmware(b"\xe9" + b"x" * 31 + desc) == ("relogiobt", "0.3")


def test_gif_cabe_nos_limites():
    pasta = Path(tempfile.mkdtemp())
    quadros = []
    for k in range(30):
        im = Image.new("RGB", (160, 120), (240, 240, 240))
        d = ImageDraw.Draw(im)
        d.ellipse((k * 4, 20, k * 4 + 40, 60), fill=(200, 40, 40))
        d.rectangle((0, 90, 160, 120), fill=(30, 90, 160))
        quadros.append(im)
    gif = pasta / "a.gif"
    quadros[0].save(gif, save_all=True, append_images=quadros[1:], duration=60, loop=0)
    for limite in (P.RAM_MAX, P.SLOT_MAX):
        dados = animacao.de_gif(gif, limite)
        assert len(dados) <= limite
        q, atrasos, escala = animacao.decodificar(dados)
        assert 1 <= len(q) <= animacao.MAX_QUADROS and 1 <= escala <= 4
        assert q[0].width * escala <= 240 and q[0].height * escala <= 240


def test_config_padrao():
    cfg = config.carregar()
    assert len(cfg["cartoes"]) == 3 and all(len(c["linhas"]) == 4 for c in cfg["cartoes"])
    assert cfg["animacao"] == "m1"


def test_informacoes():
    assert P.INFO.startswith("7e1a0008")
    assert P.musica() == b"m" and P.clima() == b"w"
    assert P.musica(True, 83.6, 225.2, "Garota | de Ipanema", "Tom Jobim") == b"m|1|83|225|Garota / de Ipanema|Tom Jobim"
    assert P.clima("Curitiba", 23.4, 16.6, 28, 1, 64.2, "Parcialmente nublado") == \
        "w|Curitiba|23|17|28|1|64|Parcialmente nublado".encode()
    assert P.clima("X", 250, -300, 0, 12, 140, "") == b"w|X|99|-99|0|7|100|"
    n = P.notificacao("Microsoft Teams", "Ana", "palavra " * 60)
    assert len(n) <= 300 and n.endswith(b"...") and n.count(b"|") == 3
    assert P.notificacao("WhatsApp", "Jo\u00e3o \U0001F600", "oi").decode() == "n|WhatsApp|Jo\u00e3o ?|oi"


def test_clima_wmo():
    assert fontes.wmo(0) == (fontes.SOL, "C\u00e9u limpo")
    assert fontes.wmo(0, de_dia=False)[0] == fontes.LUA
    assert fontes.wmo(63)[0] == fontes.CHUVA and fontes.wmo(95)[0] == fontes.TEMPESTADE
    assert fontes.wmo(45)[0] == fontes.NEBLINA and fontes.wmo(73)[0] == fontes.NEVE
    assert fontes.wmo(3)[0] == fontes.NUBLADO
