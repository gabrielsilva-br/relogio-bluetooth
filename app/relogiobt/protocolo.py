"""Pacotes do protocolo Bluetooth do Relogio-BT (firmware/main/main.c). Sem dependencias de Bluetooth: testavel."""
import struct
import time
import unicodedata

NOME = "Relogio-BT"
_BASE = "7e1a{:04x}-5e2d-4b8a-9c3f-0a1b2c3d4e5f"
HORA, TEXTO, CMD, STATUS, CARTAO, ANIM, OTA, INFO = (_BASE.format(i) for i in range(1, 9))
VERSAO_INFO = (0, 4)   # firmware a partir do qual existem INFO e as telas de musica, clima e notificacao

RAM = 255
N_SLOTS = 8
SLOT_MAX = 0x40000 - 16
RAM_MAX = 40960


def latin(texto, limite):
    """Mantem o que a fonte do relogio tem (ASCII + Latin-1); o resto vira '?'. Corta em `limite` bytes UTF-8."""
    t = unicodedata.normalize("NFC", str(texto or ""))
    t = "".join(c if (32 <= ord(c) < 127 or 0xA0 <= ord(c) <= 0xFF) else ("?" if ord(c) >= 32 else " ") for c in t)
    while len(t.encode()) > limite:
        t = t[:-1]
    return t


def hora(agora=None):
    agora = time.time() if agora is None else agora
    return struct.pack("<Ih", int(agora), int(time.localtime(agora).tm_gmtoff // 60))


def texto(msg):
    return latin(msg, 200).encode()


def cartao(slot, titulo="", linhas=()):
    """linhas: (rotulo, valor, pct ou None). Titulo vazio apaga o cartao do slot (0..3)."""
    if not titulo:
        return str(slot).encode()
    partes = [str(slot), latin(titulo, 27).replace("|", "/")]
    for rotulo, valor, pct in list(linhas)[:4]:
        r = latin(rotulo, 23).replace("|", "/").replace(";", ",")
        v = latin(valor, 23).replace("|", "/").replace(";", ",")
        p = "" if pct is None or pct == "" else str(max(0, min(100, int(round(float(pct))))))
        partes.append(f"{r};{v};{p}")
    return "|".join(partes).encode()[:300]


def telas(relogio=True, cartoes=True, mensagem=True, animacao=True, musica=None, clima=None, notificacoes=None):
    """Sem musica/clima/notificacoes: formato antigo de 4 digitos (firmware ate 0.3)."""
    v = [relogio, cartoes, mensagem, animacao]
    if musica is not None:
        v += [musica, bool(clima), bool(notificacoes)]
    return ("telas " + "".join("1" if x else "0" for x in v)).encode()


def _campo(t, limite):
    return latin(t, limite).replace("|", "/")


def notificacao(app, titulo, corpo=""):
    corpo = " ".join(str(corpo or "").split())
    c = _campo(corpo, 139)
    if c != latin(corpo, 10000).replace("|", "/"):   # cortado: termina com reticencias
        c = _campo(corpo, 136).rstrip() + "..."
    return f"n|{_campo(app, 23)}|{_campo(' '.join(str(titulo or '').split()), 47)}|{c}".encode()


def musica(tocando=False, posicao=0, duracao=0, titulo="", artista=""):
    if not titulo:
        return b"m"
    p = max(0, min(65535, int(posicao or 0)))
    d = max(0, min(65535, int(duracao or 0)))
    return f"m|{1 if tocando else 0}|{p}|{d}|{_campo(titulo, 47)}|{_campo(artista, 39)}".encode()


def clima(cidade="", temp=0, tmin=0, tmax=0, icone=0, umidade=0, descricao=""):
    if not cidade:
        return b"w"
    lim = lambda x: max(-99, min(99, int(round(float(x)))))   # noqa: E731
    return (f"w|{_campo(cidade, 23)}|{lim(temp)}|{lim(tmin)}|{lim(tmax)}|{max(0, min(7, int(icone)))}|"
            f"{max(0, min(100, int(round(float(umidade)))))}|{_campo(descricao, 31)}").encode()


def cmd(texto_cmd):
    return texto_cmd.encode()


def blocos(dados, tamanho):
    for pos in range(0, len(dados), tamanho):
        yield pos, dados[pos:pos + tamanho]


def anim_inicio(total, destino):
    return struct.pack("<BIB", 1, total, destino)


def anim_dados(pos, pedaco):
    return struct.pack("<BI", 2, pos) + pedaco


def anim_fim(crc):
    return struct.pack("<BI", 3, crc)


def anim_apagar(slot):
    return struct.pack("<BB", 4, slot)


def ota_inicio(total, pode_apagar_fabrica):
    return struct.pack("<BIB", 16, total, 1 if pode_apagar_fabrica else 0)


def ota_dados(pos, pedaco):
    return struct.pack("<BI", 17, pos) + pedaco


def ota_fim():
    return bytes((18,))


def ota_cancelar():
    return bytes((19,))


def ler_status(raw):
    """'ver=0.3 up=12 kept=1 ...' -> dict com numeros convertidos quando der."""
    out = {}
    for parte in raw.decode(errors="replace").split():
        if "=" in parte:
            k, v = parte.split("=", 1)
            try:
                out[k] = int(v)
            except ValueError:
                out[k] = v
    return out


def versao_tupla(v):
    try:
        return tuple(int(x) for x in str(v).split("."))
    except ValueError:
        return (0,)


def versao_do_firmware(binario):
    """Le a versao gravada no cabecalho do app ESP-IDF (esp_app_desc_t, logo depois do primeiro segmento)."""
    i = binario.find(b"\x32\x54\xcd\xab")   # ESP_APP_DESC_MAGIC_WORD (little-endian)
    if i < 0:
        return None
    versao = binario[i + 16:i + 48].split(b"\0")[0].decode(errors="replace")
    projeto = binario[i + 48:i + 80].split(b"\0")[0].decode(errors="replace")
    return projeto, versao
