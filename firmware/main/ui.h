// Interface da tela: monta uma lista de desenho a partir do estado e desenha faixas de linhas num buffer RGB565.
// Codigo puro C99, sem nada do ESP-IDF: compila tambem no PC (tools/preview.c gera imagens das telas).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UI_W 240
#define UI_H 240
#define UI_TEXT_MAX 200
#define UI_CARDS 4
#define UI_ROWS 4

typedef struct {
    char label[24], value[24];   // UTF-8
    int8_t pct;                  // -1 = sem barra, 0..100 = barra
} ui_row_t;

typedef struct {
    char title[28];              // vazio = cartao desligado
    ui_row_t rows[UI_ROWS];
    uint8_t nrows;
} ui_card_t;

typedef struct {                 // notificacao do Windows (aparece por cima das outras telas por alguns segundos)
    char app[24], title[48], body[140];
} ui_notif_t;

typedef struct {                 // musica tocando no PC (title vazio = nada)
    char title[48], artist[40];
    bool playing;
    uint16_t pos, dur;           // segundos (dur 0 = sem barra)
} ui_music_t;

enum { UI_WX_SOL, UI_WX_PARCIAL, UI_WX_NUBLADO, UI_WX_CHUVA, UI_WX_TEMPESTADE, UI_WX_NEVE, UI_WX_NEBLINA, UI_WX_LUA, UI_WX_N };
typedef struct {                 // clima, buscado pelo PC (city vazio = nada)
    char city[24], desc[32];
    int8_t temp, tmin, tmax;
    uint8_t icon, hum;
} ui_weather_t;

typedef enum { UI_BT_START, UI_BT_IDLE, UI_BT_LINKING, UI_BT_OK, UI_BT_ERR } ui_bt_t;

typedef struct {
    ui_bt_t bt;
    int ble_err;
    bool passkey_on;
    uint32_t passkey;
    bool kept;
    uint32_t trial_min;          // minutos restantes do periodo de teste (se !kept)
    bool pair_open;
    bool time_set;
    int hour, min, wday, mday, mon, year;   // mon 0..11, wday 0 = domingo
    char text[UI_TEXT_MAX + 1];  // mensagem (UTF-8), vazia = sem tela de mensagem
    ui_card_t cards[UI_CARDS];
    ui_notif_t notif;
    bool notif_on;               // mostrar a notificacao agora (por cima de tudo, menos do pareamento)
    ui_music_t music;
    ui_weather_t weather;
    bool show_clock, show_cards, show_msg, show_anim, show_music, show_weather;   // telas ligadas
    const uint8_t *anim;         // animacao RA1 validada (ou NULL)
    size_t anim_len;
    int anim_frame;
} ui_state_t;

// ---- animacoes RA1 (formato em app/relogiobt/animacao.py) ----
#define UI_ANIM_MAX_SIDE   120
#define UI_ANIM_MAX_FRAMES 48
// Confere cabecalho, paleta, tabela e decodifica todos os quadros sem sair do buffer. Devolve o numero de quadros (0 = invalida).
int ui_anim_check(const uint8_t *d, size_t len);
uint16_t ui_anim_delay(const uint8_t *d, int frame);   // so para animacoes ja conferidas
uint32_t ui_crc32(uint32_t crc, const uint8_t *d, size_t len);   // CRC-32 (o mesmo do zlib): crc = 0 no comeco

// Telas na ordem: relogio, clima, musica, animacao, cada cartao com titulo, mensagem (cada uma so se ligada e com conteudo).
int ui_screen_count(const ui_state_t *s);
bool ui_screen_is_clock(const ui_state_t *s, int screen);
bool ui_screen_is_anim(const ui_state_t *s, int screen);
// Monta a lista de desenho da tela pedida (ou a de pareamento, se passkey_on).
void ui_build(const ui_state_t *s, int screen);
// Assinatura da lista atual: muda quando algo visivel muda.
uint32_t ui_sig(void);
// Desenha as linhas y0..y0+rows-1 em buf (UI_W * rows pixels, big-endian, como o painel recebe).
void ui_render(int y0, int rows, uint16_t *buf);

// Le "slot|titulo|rotulo;valor;pct|..." (UTF-8). pct vazio ou -1 = sem barra. Titulo vazio = cartao apagado.
// Altera a string (troca separadores por \0). Devolve false se o formato estiver errado.
bool ui_parse_card(char *payload, int *slot, ui_card_t *out);

// Informacoes do PC (UTF-8, campos separados por '|'). Devolve o tipo lido ('n', 'm' ou 'w') ou 0 se o formato estiver errado.
//   "n|app|titulo|texto"                                   notificacao
//   "m|tocando 0/1|posicao s|duracao s|titulo|artista"     musica ("m" sozinho apaga)
//   "w|cidade|temp|min|max|icone 0..7|umidade|descricao"   clima  ("w" sozinho apaga)
// Altera a string. So escreve na estrutura do tipo lido.
char ui_parse_info(char *payload, ui_notif_t *n, ui_music_t *m, ui_weather_t *w);
