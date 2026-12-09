"""
Formato de animacao do Relogio-BT ("RA1"): paleta de ate 256 cores RGB565 + quadros completos comprimidos em RLE.

Cabecalho (little-endian):
    0  'R' 'A'          marca
    2  u8  versao = 1
    3  u8  escala (1..4): o relogio desenha cada pixel como escala x escala
    4  u16 largura (1..120)
    6  u16 altura (1..120)
    8  u16 quadros (1..48)
    10 u16 cores (1..256)
    12 cores * u16      paleta RGB565
    .. quadros * (u16 atraso_ms, u32 deslocamento)   deslocamento relativo ao inicio dos dados
    .. dados: por quadro, pares (repeticao 1..255, indice da cor) cobrindo largura*altura pixels
O firmware (firmware/main/ui.c) le exatamente este formato.
"""

import struct
import zlib

from PIL import Image, ImageSequence

FUNDO = (18, 16, 14)       # mesma cor de fundo das telas do relogio
LIMITE = 40960             # memoria reservada no relogio para a animacao enviada pelo app
AREA = (200, 160)          # espaco util da tela de animacao, em pixels do relogio
MAX_LADO = 120
MAX_QUADROS = 48


def rgb565(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def _rle(indices):
    out = bytearray()
    i, n = 0, len(indices)
    while i < n:
        v = indices[i]
        j = i + 1
        while j < n and indices[j] == v and j - i < 255:
            j += 1
        out += bytes((j - i, v))
        i = j
    return out


def codificar(quadros, atrasos_ms, escala, cores=255):
    """quadros: lista de imagens RGB do mesmo tamanho. Devolve os bytes RA1."""
    w, h = quadros[0].size
    if not (1 <= w <= MAX_LADO and 1 <= h <= MAX_LADO and 1 <= len(quadros) <= MAX_QUADROS):
        raise ValueError("tamanho ou numero de quadros fora do limite")
    tira = Image.new("RGB", (w, h * len(quadros)))
    for k, q in enumerate(quadros):
        tira.paste(q.convert("RGB"), (0, k * h))
    pal_img = tira.quantize(colors=max(2, min(256, cores)), method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    pal = pal_img.getpalette()[: 3 * 256]
    usados = sorted(set(pal_img.tobytes()))
    remap = {old: new for new, old in enumerate(usados)}
    paleta = [rgb565(*pal[3 * u: 3 * u + 3]) for u in usados]
    dados, tabela = bytearray(), []
    for k in range(len(quadros)):
        q = pal_img.crop((0, k * h, w, (k + 1) * h))
        idx = [remap[v] for v in q.tobytes()]
        tabela.append((max(20, min(65535, int(atrasos_ms[k]))), len(dados)))
        dados += _rle(idx)
    cab = struct.pack("<2sBBHHHH", b"RA", 1, escala, w, h, len(quadros), len(paleta))
    cab += struct.pack(f"<{len(paleta)}H", *paleta)
    for atraso, off in tabela:
        cab += struct.pack("<HI", atraso, off)
    return bytes(cab + dados)


def decodificar(dados):
    """Inverso de codificar (para pre-visualizar e testar). Devolve (quadros RGB, atrasos, escala)."""
    marca, ver, escala, w, h, nq, nc = struct.unpack_from("<2sBBHHHH", dados, 0)
    if marca != b"RA" or ver != 1:
        raise ValueError("nao e uma animacao RA1")
    p = 12
    pal = struct.unpack_from(f"<{nc}H", dados, p)
    p += 2 * nc
    tab = [struct.unpack_from("<HI", dados, p + 6 * k) for k in range(nq)]
    base = p + 6 * nq
    quadros = []
    for atraso, off in tab:
        px, q = [], base + off
        while len(px) < w * h:
            n, i = dados[q], dados[q + 1]
            q += 2
            c = pal[i]
            px += [((c >> 11) << 3, ((c >> 5) & 0x3F) << 2, (c & 0x1F) << 3)] * n
        img = Image.new("RGB", (w, h))
        img.putdata(px[: w * h])
        quadros.append(img)
    return quadros, [a for a, _ in tab], escala


def crc32(dados):
    return zlib.crc32(dados) & 0xFFFFFFFF


def _quadros_do_gif(caminho):
    im = Image.open(caminho)
    quadros, atrasos = [], []
    for f in ImageSequence.Iterator(im):
        rgba = f.convert("RGBA")
        fundo = Image.new("RGBA", rgba.size, FUNDO + (255,))
        fundo.alpha_composite(rgba)
        quadros.append(fundo.convert("RGB"))
        atrasos.append(f.info.get("duration", im.info.get("duration", 100)) or 100)
    return quadros, atrasos


def de_gif(caminho, limite=LIMITE):
    """Converte um GIF (ou PNG/JPG) para RA1 cabendo em `limite` bytes: reduz tamanho, cores e quadros se precisar."""
    quadros, atrasos = _quadros_do_gif(caminho)
    if len(quadros) > MAX_QUADROS:   # junta quadros para caber no maximo
        passo = -(-len(quadros) // MAX_QUADROS)
        atrasos = [sum(atrasos[i:i + passo]) for i in range(0, len(quadros), passo)]
        quadros = quadros[::passo]
    w0, h0 = quadros[0].size
    for lado in (120, 100, 80, 64, 56, 48, 40, 32, 24):
        f = min(1.0, lado / max(w0, h0))
        w, h = max(1, round(w0 * f)), max(1, round(h0 * f))
        escala = max(1, min(4, AREA[0] // w, AREA[1] // h))
        menores = [q.resize((w, h), Image.LANCZOS if f < 1 else Image.NEAREST) for q in quadros]
        for cores in (128, 64, 32, 16):
            for pulo in (1, 2, 3):
                qs, ats = menores[::pulo], [sum(atrasos[i:i + pulo]) for i in range(0, len(menores), pulo)]
                dados = codificar(qs, ats, escala, cores)
                if len(dados) <= limite:
                    return dados
    raise ValueError("nao consegui reduzir esta animacao para caber no relogio")
