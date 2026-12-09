"""
Gera o mascote original do Relogio-BT ("Bit", um robozinho em pixel art) e grava firmware/main/mascote.h
com as animacoes embutidas no formato RA1 (app/relogiobt/animacao.py).

Uso: python3 tools/gen_mascote.py [pasta_para_previas_gif]
"""
import sys
from pathlib import Path

from PIL import Image, ImageDraw

RAIZ = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(RAIZ / "app"))
from relogiobt.animacao import FUNDO, codificar, decodificar  # noqa: E402

S = 32
CORPO = (70, 168, 178)
CORPO_ESC = (44, 118, 128)
ROSTO = (26, 36, 48)
OLHO = (236, 248, 250)
BOCHECHA = (232, 120, 120)
ANTENA = (150, 160, 166)
LUZ = (244, 196, 80)
Z = (170, 190, 210)
CORACAO = (232, 86, 96)


def bit(dy=0, olhos="abertos", braco=0, luz=True, extra=None):
    im = Image.new("RGB", (S, S), FUNDO)
    d = ImageDraw.Draw(im)
    y = 9 + dy
    # antena
    d.rectangle((15, y - 5, 16, y - 1), fill=ANTENA)
    d.rectangle((14, y - 8, 17, y - 5), fill=LUZ if luz else ANTENA)
    # pes
    d.rectangle((9, y + 19, 13, y + 21), fill=CORPO_ESC)
    d.rectangle((18, y + 19, 22, y + 21), fill=CORPO_ESC)
    # bracos (esquerdo parado; direito pode acenar)
    d.rectangle((4, y + 9, 6, y + 14), fill=CORPO_ESC)
    if braco == 0:
        d.rectangle((25, y + 9, 27, y + 14), fill=CORPO_ESC)
    elif braco == 1:
        d.rectangle((25, y + 4, 27, y + 10), fill=CORPO_ESC)
    else:
        d.rectangle((26, y + 1, 28, y + 7), fill=CORPO_ESC)
    # corpo e rosto
    d.rounded_rectangle((6, y, 25, y + 19), radius=5, fill=CORPO)
    d.rounded_rectangle((9, y + 3, 22, y + 12), radius=3, fill=ROSTO)
    # olhos
    if olhos == "abertos":
        d.rectangle((12, y + 6, 13, y + 9), fill=OLHO)
        d.rectangle((18, y + 6, 19, y + 9), fill=OLHO)
    elif olhos == "fechados":
        d.rectangle((11, y + 8, 14, y + 8), fill=OLHO)
        d.rectangle((17, y + 8, 20, y + 8), fill=OLHO)
    elif olhos == "felizes":
        for x0 in (11, 17):
            d.point((x0, y + 8), fill=OLHO)
            d.point((x0 + 1, y + 7), fill=OLHO)
            d.point((x0 + 2, y + 7), fill=OLHO)
            d.point((x0 + 3, y + 8), fill=OLHO)
    # bochechas e barriga
    d.rectangle((8, y + 13, 9, y + 14), fill=BOCHECHA)
    d.rectangle((22, y + 13, 23, y + 14), fill=BOCHECHA)
    d.rectangle((13, y + 15, 18, y + 16), fill=CORPO_ESC)
    if extra:
        extra(d, y)
    return im


def z(x, yy, tam):
    def f(d, y):
        d.line((x, yy, x + tam, yy), fill=Z)
        d.line((x + tam, yy, x, yy + tam), fill=Z)
        d.line((x, yy + tam, x + tam, yy + tam), fill=Z)
    return f


def coracao(x, yy):
    def f(d, y):
        d.rectangle((x, yy, x + 1, yy + 1), fill=CORACAO)
        d.rectangle((x + 3, yy, x + 4, yy + 1), fill=CORACAO)
        d.rectangle((x, yy + 1, x + 4, yy + 2), fill=CORACAO)
        d.rectangle((x + 1, yy + 3, x + 3, yy + 3), fill=CORACAO)
        d.point((x + 2, yy + 4), fill=CORACAO)
    return f


ANIMACOES = [
    ("piscar", [(bit(), 900), (bit(olhos="fechados"), 120), (bit(), 1400), (bit(olhos="fechados"), 120), (bit(), 160), (bit(olhos="fechados"), 120)]),
    ("acenar", [(bit(braco=b, olhos="felizes" if b else "abertos"), 160) for b in (0, 1, 2, 1, 2, 1, 2, 1)]),
    ("dormir", [(bit(olhos="fechados", luz=False, extra=z(24, 6 - k, 2 + (k % 2))), 450) for k in range(4)]),
    ("pular", [(bit(dy=dy, olhos="felizes" if dy < 0 else "abertos"), 90) for dy in (0, 1, 0, -2, -4, -5, -4, -2)]),
    ("feliz", [(bit(olhos="felizes", extra=coracao(24, 4 - (k % 3))), 220) for k in range(6)]),
]


def main():
    previas = Path(sys.argv[1]) if len(sys.argv) > 1 else None
    linhas = [
        "// GERADO por tools/gen_mascote.py. Nao edite a mao.",
        "// \"Bit\": mascote original do Relogio-BT (pixel art propria, licenca MIT do projeto). Formato RA1 (veja ui.h).",
        "#pragma once",
        "#include <stdint.h>",
        "#include <stddef.h>",
        "",
    ]
    nomes = []
    for nome, quadros in ANIMACOES:
        dados = codificar([q for q, _ in quadros], [a for _, a in quadros], escala=4, cores=32)
        dec, ats, esc = decodificar(dados)
        linhas.append(f"static const uint8_t mascote_{nome}[{len(dados)}] = {{")
        for i in range(0, len(dados), 24):
            linhas.append("    " + ", ".join(f"0x{b:02x}" for b in dados[i:i + 24]) + ",")
        linhas.append("};")
        nomes.append(nome)
        if previas:
            previas.mkdir(parents=True, exist_ok=True)
            grandes = [q.resize((S * 4, S * 4), Image.NEAREST) for q in dec]
            grandes[0].save(previas / f"{nome}.gif", save_all=True, append_images=grandes[1:], duration=ats, loop=0)
        print(f"{nome}: {len(quadros)} quadros, {len(dados)} bytes")
    linhas.append("")
    linhas.append("typedef struct { const char *nome; const uint8_t *dados; size_t tam; } mascote_t;")
    linhas.append("static const mascote_t MASCOTES[] = {")
    for n in nomes:
        linhas.append(f"    {{ \"{n}\", mascote_{n}, sizeof mascote_{n} }},")
    linhas.append("};")
    linhas.append(f"#define N_MASCOTES {len(nomes)}")
    (RAIZ / "firmware" / "main" / "mascote.h").write_text("\n".join(linhas) + "\n")


if __name__ == "__main__":
    main()
