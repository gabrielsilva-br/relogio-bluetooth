// Telas do Relogio-BT: lista de desenho (retangulos arredondados e texto com bordas suaves) desenhada em faixas.
// C99 puro, sem ESP-IDF: tools/preview.c compila este arquivo no PC para gerar imagens das telas.
#include "ui.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "fonts.h"

#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define C_BG     RGB(18, 16, 14)
#define C_WHITE  RGB(242, 238, 230)
#define C_GREY   RGB(150, 143, 134)
#define C_DIM    RGB(62, 57, 52)
#define C_TRACK  RGB(44, 40, 36)
#define C_ORANGE RGB(217, 119, 87)
#define C_GREEN  RGB(96, 196, 124)
#define C_YELLOW RGB(232, 188, 76)
#define C_RED    RGB(228, 88, 76)
#define C_BLUE   RGB(96, 164, 236)
#define C_CLOUD  RGB(214, 210, 204)
#define C_CLOUD2 RGB(128, 124, 120)
#define C_MOON   RGB(240, 232, 196)

enum { F_BIG, F_NUM, F_MED, F_SMALL };
static const font_t *const FONTS[] = { &f_big, &f_num, &f_med, &f_small };

enum { IT_RECT, IT_TEXT, IT_ANIM };
typedef struct {
    uint8_t type, font, r;
    int16_t x, y, w, h;   // texto: x = inicio da linha de base, y = linha de base
    uint16_t color;
    char s[48];
} item_t;

#define MAX_ITEMS 64
static item_t s_it[MAX_ITEMS];
static int s_n;

// ---- texto ----

static uint32_t utf8_next(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    uint32_t c = s[0];
    if (c < 0x80) { *p += 1; return c; }
    if ((c & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) { *p += 2; return ((c & 0x1F) << 6) | (s[1] & 0x3F); }
    // sequencias de 3 ou 4 bytes (fora do Latin-1) e bytes invalidos viram '?'
    int n = (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
    for (int i = 1; i < n; i++) if (!s[i]) { n = i; break; }
    *p += n;
    return '?';
}

static const glyph_t *glyph(const font_t *f, uint32_t cp)
{
    int lo = 0, hi = f->n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (f->g[mid].cp == cp) return &f->g[mid];
        if (f->g[mid].cp < cp) lo = mid + 1; else hi = mid - 1;
    }
    return cp == '?' ? &f->g[0] : glyph(f, '?');   // f->g[0] e o espaco: nunca falha
}

static int text_w(int font, const char *s)
{
    const font_t *f = FONTS[font];
    int w = 0;
    while (*s) w += glyph(f, utf8_next(&s))->adv;
    return w;
}

// Copia src para dst cortando (com "...") ate caber em maxw pixels.
static void fit(int font, const char *src, int maxw, char *dst, size_t n)
{
    snprintf(dst, n, "%s", src);
    if (text_w(font, dst) <= maxw) return;
    int dots = text_w(font, "...");
    size_t len = strlen(dst);
    while (len > 0) {
        do { len--; } while (len > 0 && ((unsigned char)dst[len] & 0xC0) == 0x80);   // nao corta no meio de um caractere
        dst[len] = 0;
        if (text_w(font, dst) + dots <= maxw) break;
    }
    if (strlen(dst) + 4 <= n) strcat(dst, "...");
}

// ---- lista de desenho ----

static void rect(int x, int y, int w, int h, int r, uint16_t color)
{
    if (s_n >= MAX_ITEMS || w <= 0 || h <= 0) return;
    item_t *it = &s_it[s_n++];
    it->type = IT_RECT;
    it->x = (int16_t)x; it->y = (int16_t)y; it->w = (int16_t)w; it->h = (int16_t)h;
    it->r = (uint8_t)(r * 2 > w ? w / 2 : r * 2 > h ? h / 2 : r);
    it->color = color;
}

enum { AL_LEFT, AL_CENTER, AL_RIGHT };

static void text(int font, int x, int y, int align, uint16_t color, const char *s)
{
    if (s_n >= MAX_ITEMS || !*s) return;
    item_t *it = &s_it[s_n++];
    it->type = IT_TEXT;
    it->font = (uint8_t)font;
    snprintf(it->s, sizeof it->s, "%s", s);
    int w = text_w(font, it->s);
    it->x = (int16_t)(align == AL_CENTER ? x - w / 2 : align == AL_RIGHT ? x - w : x);
    it->y = (int16_t)y;
    it->color = color;
}

// ---- telas ----

static const char *const DIAS[7] = { "domingo", "segunda-feira", "ter\xc3\xa7" "a-feira", "quarta-feira", "quinta-feira", "sexta-feira", "s\xc3\xa1" "bado" };
static const char *const MESES[12] = { "janeiro", "fevereiro", "mar\xc3\xa7o", "abril", "maio", "junho", "julho", "agosto", "setembro", "outubro", "novembro", "dezembro" };

enum { SK_CLOCK, SK_WEATHER, SK_MUSIC, SK_ANIM, SK_CARD, SK_MSG };

// Lista as telas ligadas e com conteudo. kind/card podem ser NULL. Sempre ha pelo menos uma (o relogio).
static int screens(const ui_state_t *s, int *kind, int *card)
{
    int n = 0;
    if (s->show_clock) { if (kind) kind[n] = SK_CLOCK; n++; }
    if (s->show_weather && s->weather.city[0]) { if (kind) kind[n] = SK_WEATHER; n++; }
    if (s->show_music && s->music.title[0]) { if (kind) kind[n] = SK_MUSIC; n++; }
    if (s->show_anim && s->anim) { if (kind) kind[n] = SK_ANIM; n++; }
    if (s->show_cards) {
        for (int i = 0; i < UI_CARDS; i++) {
            if (!s->cards[i].title[0]) continue;
            if (kind) { kind[n] = SK_CARD; card[n] = i; }
            n++;
        }
    }
    if (s->show_msg && s->text[0]) { if (kind) kind[n] = SK_MSG; n++; }
    if (n == 0) { if (kind) kind[0] = SK_CLOCK; n = 1; }
    return n;
}

#define MAX_SCREENS (4 + UI_CARDS + 1)

static int kind_of(const ui_state_t *s, int screen, int *card)
{
    int kind[MAX_SCREENS], cards[MAX_SCREENS] = { 0 };
    int n = screens(s, kind, cards);
    if (screen < 0 || screen >= n) screen = 0;
    if (card) *card = cards[screen];
    return kind[screen];
}

int ui_screen_count(const ui_state_t *s)
{
    return screens(s, NULL, NULL);
}

bool ui_screen_is_clock(const ui_state_t *s, int screen)
{
    return kind_of(s, screen, NULL) == SK_CLOCK;
}

bool ui_screen_is_anim(const ui_state_t *s, int screen)
{
    return kind_of(s, screen, NULL) == SK_ANIM;
}

static void header(const ui_state_t *s, bool clock_screen)
{
    uint16_t c;
    char st[24];
    switch (s->bt) {
    case UI_BT_OK: c = C_GREEN; snprintf(st, sizeof st, "conectado"); break;
    case UI_BT_LINKING: c = C_YELLOW; snprintf(st, sizeof st, "conectando"); break;
    case UI_BT_ERR: c = C_RED; snprintf(st, sizeof st, "erro %d", s->ble_err); break;
    case UI_BT_START: c = C_GREY; snprintf(st, sizeof st, "iniciando"); break;
    default: c = C_GREY; snprintf(st, sizeof st, "pronto"); break;
    }
    rect(14, 13, 9, 9, 5, c);
    text(F_SMALL, 30, 23, AL_LEFT, C_GREY, st);

    char r[24] = "";
    if (!s->kept) snprintf(r, sizeof r, "teste %u min", (unsigned)s->trial_min);
    else if (!clock_screen && s->time_set) snprintf(r, sizeof r, "%02d:%02d", s->hour, s->min);
    else if (s->pair_open) snprintf(r, sizeof r, "parear: on");
    if (r[0]) text(F_SMALL, 226, 23, AL_RIGHT, C_GREY, r);
}

static void dots(int n, int cur)
{
    if (n < 2) return;
    int gap = 14, x0 = UI_W / 2 - (n - 1) * gap / 2;
    for (int i = 0; i < n; i++) {
        bool on = i == cur;
        int r = on ? 4 : 3;
        rect(x0 + i * gap - r, 226 - r, r * 2, r * 2, r, on ? C_ORANGE : C_DIM);
    }
}

static void screen_clock(const ui_state_t *s)
{
    if (s->time_set) {
        char hh[16], dt[64];
        snprintf(hh, sizeof hh, "%02d:%02d", s->hour % 24, s->min % 60);
        text(F_BIG, UI_W / 2, 128, AL_CENTER, C_WHITE, hh);
        text(F_SMALL, UI_W / 2, 166, AL_CENTER, C_ORANGE, DIAS[((s->wday % 7) + 7) % 7]);
        snprintf(dt, sizeof dt, "%d de %s", s->mday, MESES[((s->mon % 12) + 12) % 12]);
        text(F_MED, UI_W / 2, 196, AL_CENTER, C_WHITE, dt);
    } else {
        text(F_BIG, UI_W / 2, 128, AL_CENTER, C_DIM, "--:--");
        text(F_SMALL, UI_W / 2, 170, AL_CENTER, C_GREY, "aguardando a hora do PC");
    }
}

static uint16_t bar_color(int pct)
{
    return pct < 70 ? C_GREEN : pct < 90 ? C_YELLOW : C_RED;
}

static void screen_card(const ui_card_t *c)
{
    char buf[48];
    fit(F_MED, c->title, 208, buf, sizeof buf);
    text(F_MED, 16, 62, AL_LEFT, C_ORANGE, buf);
    int n = c->nrows > UI_ROWS ? UI_ROWS : c->nrows;
    for (int i = 0; i < n; i++) {
        const ui_row_t *r = &c->rows[i];
        int y = 92 + i * 36;
        char val[40];
        fit(F_SMALL, r->value, 120, val, sizeof val);
        int vw = text_w(F_SMALL, val);
        text(F_SMALL, 224, y, AL_RIGHT, C_WHITE, val);
        fit(F_SMALL, r->label, 208 - vw - 10, buf, sizeof buf);
        text(F_SMALL, 16, y, AL_LEFT, C_GREY, buf);
        if (r->pct >= 0) {
            int p = r->pct > 100 ? 100 : r->pct;
            rect(16, y + 8, 208, 8, 4, C_TRACK);
            if (p > 0) rect(16, y + 8, p * 208 / 100 < 8 ? 8 : p * 208 / 100, 8, 4, bar_color(p));
        }
    }
    if (n == 0) text(F_SMALL, 16, 96, AL_LEFT, C_GREY, "sem dados");
}

// Quebra em linhas que cabem em maxw pixels, cortando em espacos. Devolve quantas linhas cabem em maxl (0 = nao cabe).
static int wrap(int font, const char *src, int maxw, char lines[][48], int maxl)
{
    int n = 0;
    const char *p = src;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        if (n == maxl) return 0;
        char line[48] = "";
        size_t len = 0;
        const char *best = NULL;
        size_t best_len = 0;
        const char *q = p;
        while (*q) {
            const char *start = q;
            utf8_next(&q);
            size_t cl = (size_t)(q - start);
            if (len + cl >= sizeof line) break;
            memcpy(line + len, start, cl);
            line[len + cl] = 0;
            if (text_w(font, line) > maxw) break;
            len += cl;
            if (*q == ' ' || !*q) { best = q; best_len = len; }
        }
        if (!best) {   // palavra maior que a linha: corta onde der
            best = p;
            best_len = 0;
            const char *t = p;
            while (*t) {
                const char *start = t;
                utf8_next(&t);
                if (best_len + (size_t)(t - start) >= sizeof line) break;
                memcpy(line + best_len, start, (size_t)(t - start));
                line[best_len + (size_t)(t - start)] = 0;
                if (text_w(font, line) > maxw) break;
                best_len += (size_t)(t - start);
                best = t;
            }
            if (best == p) { utf8_next(&best); best_len = (size_t)(best - p); }
        }
        memcpy(lines[n], p, best_len);
        lines[n][best_len] = 0;
        n++;
        p = best;
    }
    return n;
}

static void screen_message(const ui_state_t *s)
{
    text(F_MED, 16, 62, AL_LEFT, C_ORANGE, "Mensagem");
    char lines[6][48];
    int n = wrap(F_MED, s->text, 208, lines, 4);
    if (n > 0) {
        for (int i = 0; i < n; i++) text(F_MED, 16, 100 + i * 30, AL_LEFT, C_WHITE, lines[i]);
        return;
    }
    n = wrap(F_SMALL, s->text, 208, lines, 6);
    if (n == 0) {   // nem em letra pequena: mostra o que couber
        n = 6;
        wrap(F_SMALL, s->text, 208, lines, 6);
    }
    for (int i = 0; i < n; i++) text(F_SMALL, 16, 96 + i * 22, AL_LEFT, C_WHITE, lines[i]);
}

// Como wrap, mas se nao couber mostra as maxl primeiras linhas com "..." no fim da ultima.
static int wrap_cut(int font, const char *src, int maxw, char lines[][48], int maxl)
{
    int n = wrap(font, src, maxw, lines, maxl);
    if (n > 0 || !*src || maxl <= 0) return n;
    char *last = lines[maxl - 1], t[56];
    for (;;) {
        snprintf(t, sizeof t, "%s...", last);
        size_t len = strlen(last);
        if ((text_w(font, t) <= maxw && strlen(t) < 48) || len == 0) break;
        do { len--; } while (len > 0 && ((unsigned char)last[len] & 0xC0) == 0x80);
        last[len] = 0;
    }
    size_t tl = strlen(t) < 47 ? strlen(t) : 47;
    memcpy(last, t, tl);
    last[tl] = 0;
    return maxl;
}

static void circ(int cx, int cy, int r, uint16_t c) { rect(cx - r, cy - r, r * 2, r * 2, r, c); }

// ---- notificacao ----

static void screen_notif(const ui_state_t *s)
{
    const ui_notif_t *n = &s->notif;
    char buf[48], lines[6][48];
    circ(21, 56, 5, C_ORANGE);
    fit(F_SMALL, n->app[0] ? n->app : "Notifica\xc3\xa7\xc3\xa3o", 190, buf, sizeof buf);
    text(F_SMALL, 34, 62, AL_LEFT, C_ORANGE, buf);
    int y = 96, nt = wrap_cut(F_MED, n->title, 208, lines, 2);
    for (int i = 0; i < nt; i++, y += 28) text(F_MED, 16, y, AL_LEFT, C_WHITE, lines[i]);
    y += nt ? 2 : 0;
    int nb = (222 - y) / 22 + 1;
    if (nb > 6) nb = 6;
    nb = wrap_cut(F_SMALL, n->body, 208, lines, nb);
    for (int i = 0; i < nb; i++, y += 22) text(F_SMALL, 16, y, AL_LEFT, C_GREY, lines[i]);
}

// ---- musica ----

static void mmss(char *b, size_t n, unsigned t) { snprintf(b, n, "%u:%02u", t / 60 % 1000, t % 60); }

static void screen_music(const ui_state_t *s)
{
    const ui_music_t *m = &s->music;
    char buf[48], lines[2][48];
    text(F_SMALL, 16, 62, AL_LEFT, C_ORANGE, m->playing ? "Tocando agora" : "Pausado");
    if (m->playing) {   // tres barrinhas de equalizador
        rect(204, 50, 5, 12, 2, C_ORANGE);
        rect(212, 44, 5, 18, 2, C_ORANGE);
        rect(220, 53, 5, 9, 2, C_ORANGE);
    } else {            // pausa
        rect(206, 47, 5, 15, 2, C_GREY);
        rect(215, 47, 5, 15, 2, C_GREY);
    }
    int nt = wrap_cut(F_MED, m->title, 208, lines, 2);
    for (int i = 0; i < nt; i++) text(F_MED, 16, 104 + i * 28, AL_LEFT, C_WHITE, lines[i]);
    fit(F_SMALL, m->artist, 208, buf, sizeof buf);
    text(F_SMALL, 16, 104 + nt * 28 + 2, AL_LEFT, C_GREY, buf);
    if (m->dur > 0) {
        unsigned pos = m->pos > m->dur ? m->dur : m->pos;
        rect(16, 184, 208, 6, 3, C_TRACK);
        int w = (int)(pos * 208u / m->dur);
        if (w > 0) rect(16, 184, w < 6 ? 6 : w, 6, 3, C_ORANGE);
        mmss(buf, sizeof buf, pos);
        text(F_SMALL, 16, 210, AL_LEFT, C_GREY, buf);
        mmss(buf, sizeof buf, m->dur);
        text(F_SMALL, 224, 210, AL_RIGHT, C_GREY, buf);
    }
}

// ---- clima ----

static void sun(int cx, int cy, int r, bool rays)
{
    if (rays) {
        int a = r + 6, d = (r + 5) * 7 / 10;
        rect(cx - 3, cy - a - 8, 6, 9, 3, C_YELLOW);
        rect(cx - 3, cy + a - 1, 6, 9, 3, C_YELLOW);
        rect(cx - a - 8, cy - 3, 9, 6, 3, C_YELLOW);
        rect(cx + a - 1, cy - 3, 9, 6, 3, C_YELLOW);
        circ(cx - d - 3, cy - d - 3, 3, C_YELLOW);
        circ(cx + d + 3, cy - d - 3, 3, C_YELLOW);
        circ(cx - d - 3, cy + d + 3, 3, C_YELLOW);
        circ(cx + d + 3, cy + d + 3, 3, C_YELLOW);
    }
    circ(cx, cy, r, C_YELLOW);
}

static void cloud(int cx, int cy, uint16_t c)   // ~60 x 40, centrado em (cx, cy)
{
    circ(cx - 13, cy + 4, 12, c);
    circ(cx + 5, cy - 4, 16, c);
    circ(cx + 20, cy + 6, 10, c);
    rect(cx - 25, cy + 4, 55, 16, 8, c);
}

static void weather_icon(int icon, int cx, int cy)
{
    switch (icon) {
    case UI_WX_SOL: sun(cx, cy, 20, true); break;
    case UI_WX_PARCIAL: sun(cx + 12, cy - 12, 15, false); cloud(cx - 4, cy + 6, C_CLOUD); break;
    case UI_WX_NUBLADO: cloud(cx + 10, cy - 10, C_CLOUD2); cloud(cx - 6, cy + 6, C_CLOUD); break;
    case UI_WX_CHUVA:
    case UI_WX_TEMPESTADE:
        cloud(cx, cy - 10, icon == UI_WX_CHUVA ? C_CLOUD : C_CLOUD2);
        if (icon == UI_WX_CHUVA) {
            for (int k = 0; k < 3; k++) rect(cx - 16 + k * 14, cy + 16 + (k & 1) * 6, 5, 12, 2, C_BLUE);
        } else {   // raio em zigue-zague
            rect(cx + 2, cy + 12, 6, 12, 2, C_YELLOW);
            rect(cx - 4, cy + 21, 14, 5, 2, C_YELLOW);
            rect(cx - 4, cy + 23, 6, 13, 2, C_YELLOW);
        }
        break;
    case UI_WX_NEVE:
        cloud(cx, cy - 10, C_CLOUD);
        for (int k = 0; k < 5; k++) circ(cx - 18 + k * 9, cy + 20 + (k & 1) * 8, 3, C_WHITE);
        break;
    case UI_WX_NEBLINA:
        for (int k = 0; k < 4; k++) rect(cx - 30 + (k & 1) * 8, cy - 20 + k * 12, 52, 6, 3, C_CLOUD2);
        break;
    default:   // lua
        circ(cx, cy, 20, C_MOON);
        circ(cx + 11, cy - 8, 17, C_BG);
        circ(cx + 22, cy + 14, 2, C_MOON);
        circ(cx + 14, cy + 26, 1, C_MOON);
        break;
    }
}

static void screen_weather(const ui_state_t *s)
{
    const ui_weather_t *w = &s->weather;
    char buf[64], b2[48];
    fit(F_MED, w->city, 208, buf, sizeof buf);
    text(F_MED, 16, 62, AL_LEFT, C_ORANGE, buf);
    weather_icon(w->icon < UI_WX_N ? w->icon : UI_WX_NUBLADO, 66, 112);
    snprintf(buf, sizeof buf, "%d\xc2\xb0", w->temp);
    text(F_NUM, 172, 130, AL_CENTER, C_WHITE, buf);
    fit(F_SMALL, w->desc, 208, b2, sizeof b2);
    text(F_SMALL, UI_W / 2, 176, AL_CENTER, C_WHITE, b2);
    snprintf(buf, sizeof buf, "%d\xc2\xb0 a %d\xc2\xb0 \xc2\xb7 umidade %u%%", w->tmin, w->tmax, (unsigned)w->hum);
    fit(F_SMALL, buf, 216, b2, sizeof b2);
    text(F_SMALL, UI_W / 2, 202, AL_CENTER, C_GREY, b2);
}

static void screen_pair(const ui_state_t *s)
{
    char pk[32];
    unsigned v = (unsigned)(s->passkey % 1000000u);
    snprintf(pk, sizeof pk, "%03u %03u", v / 1000, v % 1000);
    text(F_MED, UI_W / 2, 64, AL_CENTER, C_WHITE, "Parear com o PC");
    text(F_SMALL, UI_W / 2, 92, AL_CENTER, C_GREY, "digite no Windows");
    rect(20, 112, 200, 64, 12, C_TRACK);
    text(F_NUM, UI_W / 2, 161, AL_CENTER, C_ORANGE, pk);
}

// ---- animacao ----

static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

typedef struct { int scale, w, h, nf, nc; size_t pal, tab, base; } ahdr_t;

static bool ahdr(const uint8_t *d, size_t len, ahdr_t *a)
{
    if (!d || len < 12 || d[0] != 'R' || d[1] != 'A' || d[2] != 1) return false;
    a->scale = d[3];
    a->w = rd16(d + 4);
    a->h = rd16(d + 6);
    a->nf = rd16(d + 8);
    a->nc = rd16(d + 10);
    if (a->scale < 1 || a->scale > 4 || a->w < 1 || a->w > UI_ANIM_MAX_SIDE || a->h < 1 || a->h > UI_ANIM_MAX_SIDE ||
        a->nf < 1 || a->nf > UI_ANIM_MAX_FRAMES || a->nc < 1 || a->nc > 256) return false;
    a->pal = 12;
    a->tab = a->pal + 2u * (size_t)a->nc;
    a->base = a->tab + 6u * (size_t)a->nf;
    return a->base < len;
}

int ui_anim_check(const uint8_t *d, size_t len)
{
    ahdr_t a;
    if (!ahdr(d, len, &a)) return 0;
    size_t px = (size_t)a.w * (size_t)a.h;
    for (int k = 0; k < a.nf; k++) {
        size_t q = a.base + rd32(d + a.tab + 6u * (size_t)k + 2);
        if (q >= len) return 0;
        size_t got = 0;
        while (got < px) {
            if (q + 1 >= len) return 0;
            uint8_t n = d[q], i = d[q + 1];
            if (n == 0 || i >= a.nc || got + n > px) return 0;
            got += n;
            q += 2;
        }
    }
    return a.nf;
}

uint16_t ui_anim_delay(const uint8_t *d, int frame)
{
    ahdr_t a;
    if (!ahdr(d, (size_t)-1, &a) || frame < 0 || frame >= a.nf) return 100;
    return rd16(d + a.tab + 6u * (size_t)frame);
}

uint32_t ui_crc32(uint32_t crc, const uint8_t *d, size_t len)
{
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= d[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static const uint8_t *s_anim;   // animacao da tela atual (para o desenho)
static size_t s_anim_len;

static void screen_anim(const ui_state_t *s)
{
    ahdr_t a;
    if (!ahdr(s->anim, s->anim_len, &a)) return;
    int w = a.w * a.scale, h = a.h * a.scale;
    if (s_n >= MAX_ITEMS) return;
    item_t *it = &s_it[s_n++];
    it->type = IT_ANIM;
    it->x = (int16_t)((UI_W - w) / 2);
    it->y = (int16_t)(124 - h / 2 < 34 ? 34 : 124 - h / 2);
    it->w = (int16_t)w;
    it->h = (int16_t)h;
    it->font = (uint8_t)a.scale;
    it->r = (uint8_t)(s->anim_frame % a.nf);
    s_anim = s->anim;
    s_anim_len = s->anim_len;
}

void ui_build(const ui_state_t *s, int screen)
{
    memset(s_it, 0, sizeof s_it);
    s_n = 0;
    s_anim = NULL;
    s_anim_len = 0;
    if (s->passkey_on) {
        screen_pair(s);
        return;
    }
    if (s->notif_on) {
        header(s, false);
        screen_notif(s);
        return;
    }
    int n = ui_screen_count(s);
    if (screen < 0 || screen >= n) screen = 0;
    int card = 0, kind = kind_of(s, screen, &card);
    header(s, kind == SK_CLOCK);
    switch (kind) {
    case SK_CLOCK: screen_clock(s); break;
    case SK_WEATHER: screen_weather(s); break;
    case SK_MUSIC: screen_music(s); break;
    case SK_ANIM: screen_anim(s); break;
    case SK_CARD: screen_card(&s->cards[card]); break;
    default: screen_message(s); break;
    }
    dots(n, screen);
}

uint32_t ui_sig(void)
{
    uint32_t h = 2166136261u;   // FNV-1a
    const uint8_t *p = (const uint8_t *)s_it;
    for (size_t i = 0; i < sizeof s_it; i++) { h ^= p[i]; h *= 16777619u; }
    return h ^ (uint32_t)s_n;
}

// ---- desenho ----

static inline uint16_t swap16(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }

static uint16_t blend(uint16_t bg, uint16_t fg, int a)   // a = 0..15
{
    int br = bg >> 11, bgc = (bg >> 5) & 0x3F, bb = bg & 0x1F;
    int fr = fg >> 11, fgc = (fg >> 5) & 0x3F, fb = fg & 0x1F;
    int r = (fr * a + br * (15 - a) + 7) / 15;
    int g = (fgc * a + bgc * (15 - a) + 7) / 15;
    int b = (fb * a + bb * (15 - a) + 7) / 15;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static void draw_rect(const item_t *it, int y0, int rows, uint16_t *buf)
{
    int ya = it->y > y0 ? it->y : y0, yb = it->y + it->h < y0 + rows ? it->y + it->h : y0 + rows;
    uint16_t col = swap16(it->color);
    for (int yy = ya; yy < yb; yy++) {
        int d = yy - it->y, e = it->y + it->h - 1 - yy;
        if (e < d) d = e;
        int inset = 0;
        if (d < it->r) {
            float t = (float)it->r - (float)d - 0.5f;
            float q = (float)it->r * (float)it->r - t * t;
            inset = (int)((float)it->r - (q > 0 ? sqrtf(q) : 0.0f) + 0.5f);
        }
        int xa = it->x + inset, xb = it->x + it->w - inset;
        if (xa < 0) xa = 0;
        if (xb > UI_W) xb = UI_W;
        uint16_t *row = buf + (yy - y0) * UI_W;
        for (int x = xa; x < xb; x++) row[x] = col;
    }
}

static void draw_text(const item_t *it, int y0, int rows, uint16_t *buf)
{
    const font_t *f = FONTS[it->font];
    if (it->y - f->ascent - 4 >= y0 + rows || it->y + f->descent + 4 < y0) return;
    int pen = it->x;
    const char *p = it->s;
    while (*p) {
        const glyph_t *g = glyph(f, utf8_next(&p));
        int gx = pen + g->x, gy = it->y + g->y;
        int bpr = (g->w + 1) / 2;
        const uint8_t *bmp = f->bmp + g->off;
        for (int r = 0; r < g->h; r++) {
            int yy = gy + r;
            if (yy < y0 || yy >= y0 + rows) continue;
            uint16_t *row = buf + (yy - y0) * UI_W;
            const uint8_t *src = bmp + r * bpr;
            for (int c = 0; c < g->w; c++) {
                int a = (c & 1) ? (src[c >> 1] & 0x0F) : (src[c >> 1] >> 4);
                int x = gx + c;
                if (!a || x < 0 || x >= UI_W) continue;
                row[x] = a == 15 ? swap16(it->color) : swap16(blend(swap16(row[x]), it->color, a));
            }
        }
        pen += g->adv;
    }
}

// Decodificador da animacao: as faixas chegam de cima para baixo, entao o RLE e lido uma vez por quadro.
static struct { bool on; ahdr_t a; size_t q; int row, left; uint8_t idx; uint8_t line[UI_ANIM_MAX_SIDE]; } s_dec;

static void dec_row(void)
{
    for (int x = 0; x < s_dec.a.w; x++) {
        if (s_dec.left == 0) {
            if (s_dec.q + 1 >= s_anim_len) { s_dec.idx = 0; s_dec.left = 0x7fffffff; }
            else {
                s_dec.left = s_anim[s_dec.q];
                s_dec.idx = s_anim[s_dec.q + 1] < s_dec.a.nc ? s_anim[s_dec.q + 1] : 0;
                s_dec.q += 2;
                if (s_dec.left == 0) s_dec.left = 1;
            }
        }
        s_dec.line[x] = s_dec.idx;
        s_dec.left--;
    }
    s_dec.row++;
}

static void draw_anim(const item_t *it, int y0, int rows, uint16_t *buf)
{
    if (!s_anim) return;
    if (!s_dec.on) {
        if (!ahdr(s_anim, s_anim_len, &s_dec.a)) return;
        s_dec.on = true;
        s_dec.q = s_dec.a.base + rd32(s_anim + s_dec.a.tab + 6u * it->r + 2);
        s_dec.row = 0;
        s_dec.left = 0;
    }
    int sc = it->font;
    int ya = it->y > y0 ? it->y : y0, yb = it->y + it->h < y0 + rows ? it->y + it->h : y0 + rows;
    for (int yy = ya; yy < yb; yy++) {
        int sy = (yy - it->y) / sc;
        while (s_dec.row <= sy) dec_row();
        uint16_t *row = buf + (yy - y0) * UI_W;
        for (int x = 0; x < it->w; x++) {
            int xx = it->x + x;
            if (xx < 0 || xx >= UI_W) continue;
            row[xx] = swap16(rd16(s_anim + s_dec.a.pal + 2u * s_dec.line[x / sc]));
        }
    }
}

void ui_render(int y0, int rows, uint16_t *buf)
{
    uint16_t bg = swap16(C_BG);
    if (y0 == 0) s_dec.on = false;
    for (int i = 0; i < UI_W * rows; i++) buf[i] = bg;
    for (int k = 0; k < s_n; k++) {
        if (s_it[k].type == IT_RECT) draw_rect(&s_it[k], y0, rows, buf);
        else if (s_it[k].type == IT_ANIM) draw_anim(&s_it[k], y0, rows, buf);
        else draw_text(&s_it[k], y0, rows, buf);
    }
}

// ---- cartoes vindos do PC ----

static void copy_clean(char *dst, size_t n, const char *src)
{
    size_t i = 0;
    for (; src[i] && i + 1 < n; i++) dst[i] = ((unsigned char)src[i] < 0x20 || src[i] == 0x7f) ? ' ' : src[i];
    dst[i] = 0;
    // nao deixa um caractere UTF-8 cortado no fim
    while (i > 0 && ((unsigned char)dst[i - 1] & 0xC0) == 0x80) i--;
    if (i > 0 && ((unsigned char)dst[i - 1] & 0xC0) == 0xC0) {
        size_t need = ((unsigned char)dst[i - 1] & 0xE0) == 0xC0 ? 2 : ((unsigned char)dst[i - 1] & 0xF0) == 0xE0 ? 3 : 4;
        if (strlen(dst + i - 1) < need) dst[i - 1] = 0;
    }
}

static char *split(char **p, char sep)
{
    char *start = *p;
    if (!start) return NULL;
    char *e = strchr(start, sep);
    if (e) { *e = 0; *p = e + 1; } else *p = NULL;
    return start;
}

bool ui_parse_card(char *payload, int *slot, ui_card_t *out)
{
    char *p = payload;
    char *f = split(&p, '|');
    if (!f || f[0] < '0' || f[0] >= '0' + UI_CARDS || f[1]) return false;
    *slot = f[0] - '0';
    memset(out, 0, sizeof *out);
    f = split(&p, '|');
    if (!f) return true;   // so o numero: apaga o cartao
    copy_clean(out->title, sizeof out->title, f);
    while ((f = split(&p, '|')) != NULL) {
        if (out->nrows >= UI_ROWS) return false;
        char *q = f;
        char *label = split(&q, ';'), *value = split(&q, ';'), *pct = split(&q, ';');
        if (!label || !value || q) return false;
        ui_row_t *r = &out->rows[out->nrows++];
        copy_clean(r->label, sizeof r->label, label);
        copy_clean(r->value, sizeof r->value, value);
        r->pct = -1;
        if (pct && *pct && strcmp(pct, "-1") != 0) {
            int v = 0;
            for (const char *c = pct; *c; c++) {
                if (*c < '0' || *c > '9') return false;
                v = v * 10 + (*c - '0');
                if (v > 100) return false;
            }
            r->pct = (int8_t)v;
        }
    }
    if (!out->title[0]) memset(out, 0, sizeof *out);
    return true;
}

// ---- informacoes do PC ----

static bool num(const char *p, long lo, long hi, long *out)
{
    if (!p || !*p) return false;
    long v = 0;
    bool neg = *p == '-';
    if (neg) p++;
    if (!*p) return false;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return false;
        v = v * 10 + (*p - '0');
        if (v > 100000) return false;
    }
    if (neg) v = -v;
    if (v < lo || v > hi) return false;
    *out = v;
    return true;
}

char ui_parse_info(char *payload, ui_notif_t *n, ui_music_t *m, ui_weather_t *w)
{
    char *p = payload;
    char *f = split(&p, '|');
    if (!f || !f[0] || f[1]) return 0;
    char kind = f[0];
    if (kind == 'n') {
        char *app = split(&p, '|'), *title = split(&p, '|'), *body = split(&p, '|');
        if (!app || !title || p) return 0;
        memset(n, 0, sizeof *n);
        copy_clean(n->app, sizeof n->app, app);
        copy_clean(n->title, sizeof n->title, title);
        if (body) copy_clean(n->body, sizeof n->body, body);
        return 'n';
    }
    if (kind == 'm') {
        if (!p) { memset(m, 0, sizeof *m); return 'm'; }
        long pl, pos, dur;
        char *a = split(&p, '|'), *b = split(&p, '|'), *c = split(&p, '|'), *title = split(&p, '|'), *artist = split(&p, '|');
        if (!num(a, 0, 1, &pl) || !num(b, 0, 65535, &pos) || !num(c, 0, 65535, &dur) || !title || p) return 0;
        memset(m, 0, sizeof *m);
        m->playing = pl == 1;
        m->pos = (uint16_t)pos;
        m->dur = (uint16_t)dur;
        copy_clean(m->title, sizeof m->title, title);
        if (artist) copy_clean(m->artist, sizeof m->artist, artist);
        return 'm';
    }
    if (kind == 'w') {
        if (!p) { memset(w, 0, sizeof *w); return 'w'; }
        long t, lo, hi, ic, hum;
        char *city = split(&p, '|'), *a = split(&p, '|'), *b = split(&p, '|'), *c = split(&p, '|');
        char *d = split(&p, '|'), *e = split(&p, '|'), *desc = split(&p, '|');
        if (!city || !num(a, -99, 99, &t) || !num(b, -99, 99, &lo) || !num(c, -99, 99, &hi) ||
            !num(d, 0, UI_WX_N - 1, &ic) || !num(e, 0, 100, &hum) || p) return 0;
        memset(w, 0, sizeof *w);
        copy_clean(w->city, sizeof w->city, city);
        if (!w->city[0]) return 'w';   // cidade vazia = apagar
        if (desc) copy_clean(w->desc, sizeof w->desc, desc);
        w->temp = (int8_t)t; w->tmin = (int8_t)lo; w->tmax = (int8_t)hi;
        w->icon = (uint8_t)ic; w->hum = (uint8_t)hum;
        return 'w';
    }
    return 0;
}
