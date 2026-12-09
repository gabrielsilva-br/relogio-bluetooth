"""
Gera firmware/main/fonts.h a partir da fonte Inter (SIL Open Font License 1.1, The Inter Project Authors).
Cada glifo vira um bitmap de 4 bits por pixel (16 niveis de transparencia, para bordas suaves).

Uso: python3 tools/gen_fonts.py [pasta_das_fontes_inter]
"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

DIR = Path(sys.argv[1] if len(sys.argv) > 1 else "/usr/share/fonts/opentype/inter")
OUT = Path(__file__).resolve().parent.parent / "firmware" / "main" / "fonts.h"

LATIN = [c for c in range(0x20, 0x7F)] + [c for c in range(0xA0, 0x100)]
NUMS = [ord(c) for c in " -:0123456789\u00b0"]

FONTS = [
    # nome, arquivo, tamanho, caracteres, digitos de largura fixa
    ("f_big", "InterDisplay-Bold.otf", 72, NUMS, True),
    ("f_num", "InterDisplay-SemiBold.otf", 46, NUMS, True),
    ("f_med", "Inter-SemiBold.otf", 24, LATIN, True),
    ("f_small", "Inter-Medium.otf", 17, LATIN, True),
]


def gen(name, file, size, chars, tabular):
    font = ImageFont.truetype(str(DIR / file), size)
    ascent, descent = font.getmetrics()
    digit_adv = max(round(font.getlength(str(d))) for d in range(10))
    glyphs, data = [], bytearray()
    for cp in sorted(set(chars)):
        ch = chr(cp)
        adv = round(font.getlength(ch))
        l, t, r, b = font.getbbox(ch, anchor="ls")
        w, h = max(0, r - l), max(0, b - t)
        shift = 0
        if tabular and ch.isdigit():
            shift = (digit_adv - adv) // 2
            adv = digit_adv
        off = len(data)
        if w and h:
            img = Image.new("L", (w, h), 0)
            ImageDraw.Draw(img).text((-l, -t), ch, font=font, fill=255, anchor="ls")
            px = img.load()
            for y in range(h):
                row = []
                for x in range(w):
                    row.append(px[x, y] >> 4)
                if len(row) % 2:
                    row.append(0)
                for i in range(0, len(row), 2):
                    data.append(row[i] << 4 | row[i + 1])
        else:
            w = h = 0
        glyphs.append((cp, w, h, l + shift, t, adv, off))
    out = [f"// {name}: {file} {size}px, {len(glyphs)} glifos, {len(data)} bytes de bitmap"]
    out.append(f"static const uint8_t {name}_bmp[{max(1, len(data))}] = {{")
    for i in range(0, len(data), 24):
        out.append("    " + ", ".join(f"0x{v:02x}" for v in data[i:i + 24]) + ",")
    if not data:
        out.append("    0x00,")
    out.append("};")
    out.append(f"static const glyph_t {name}_glyphs[{len(glyphs)}] = {{")
    for cp, w, h, x, y, adv, off in glyphs:
        out.append(f"    {{ 0x{cp:04x}, {w}, {h}, {x}, {y}, {adv}, {off} }},")
    out.append("};")
    out.append(f"static const font_t {name} = {{ {name}_glyphs, {len(glyphs)}, {name}_bmp, {ascent}, {descent} }};")
    return "\n".join(out), len(data)


def main():
    parts = [
        "// GERADO por tools/gen_fonts.py. Nao edite a mao.",
        "// Fonte: Inter, Copyright 2016-2023 The Inter Project Authors (github.com/rsms/inter),",
        "// SIL Open Font License 1.1 (veja fonts-OFL.txt). Bitmaps de 4 bits por pixel, linha a linha, 2 pixels por byte.",
        "#pragma once",
        "#include <stdint.h>",
        "",
        "typedef struct { uint16_t cp; uint8_t w, h; int8_t x, y; uint8_t adv; uint32_t off; } glyph_t;",
        "// x, y: canto superior esquerdo do bitmap em relacao a origem na linha de base (y negativo = acima)",
        "typedef struct { const glyph_t *g; uint16_t n; const uint8_t *bmp; uint8_t ascent, descent; } font_t;",
        "",
    ]
    total = 0
    for f in FONTS:
        text, n = gen(*f)
        parts.append(text)
        parts.append("")
        total += n
    OUT.write_text("\n".join(parts))
    print(f"{OUT}: {total} bytes de bitmap")


if __name__ == "__main__":
    main()
