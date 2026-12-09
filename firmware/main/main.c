// Relogio-BT: firmware so-Bluetooth para o relogio SDC2 (ESP32-C2, ST7789 240x240).
//
// O Wi-Fi nunca e ligado. O relogio anuncia "Relogio-BT" por Bluetooth Low Energy e so aceita comandos de um computador
// pareado com senha (LE Secure Connections, MITM: o relogio mostra 6 digitos, o PC digita). Tudo vem do PC: a hora, as
// mensagens, o brilho, o comando de volta ao firmware de fabrica.
//
// A rede de seguranca e a do sdc2-desk-clock (safety_core.c, sem mudancas), na mesma ordem do main.c de la:
//   1. contador de travamentos: 3 reinicios que nao sejam liga/desliga seguidos -> firmware de fabrica
//   2. NVS + "alcapao" de tomada: ligar 3 vezes, tirando da tomada antes de 10 s cada vez -> firmware de fabrica
//   3. periodo de teste: um build cujo SHA nao foi "mantido" volta ao de fabrica 10 minutos depois de cada boot.
//      Ele vira "mantido" quando um PC pareado se conectou com criptografia, mandou a hora e o relogio rodou 60 s.
//   4. tela e Bluetooth por ultimo: uma falha neles nao impede nada acima.
// O bootloader deste relogio nunca volta sozinho (otadata UNDEFINED): um travamento antes do passo 1 seria um tijolo.
// newlib "nano" printf: nada de formatos 64 bits ou float neste arquivo.
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <time.h>
#include "esp_attr.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/ledc.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "safety_core.h"
#include "font8x8.h"

void ble_store_config_init(void);

#define VER            "0.1"
#define DEV_NAME       "Relogio-BT"
#define PAIR_WINDOW_S  180      // pareamento novo so com nenhum PC pareado ou nos primeiros 3 minutos depois de ligar
#define TEXT_MAX       200

// ---------------------------------------------------------------------------------------------------------------------
// Rede de seguranca (mesma logica do sdc2-desk-clock)

// O ESP32-C2 nao tem memoria RTC: .noinit em DRAM sobrevive a panic/WDT/reinicio por software, nao a falta de energia.
static __NOINIT_ATTR sc_rst_t s_rst;

static sc_state_t s_sc;
static int64_t s_deadline_us;
static esp_timer_handle_t s_timer, s_tick;
static nvs_handle_t s_nh;
static bool s_nvs_ok;
static uint32_t s_pwr;
static uint8_t s_sha[32];

static void rst_store(uint32_t n)
{
    sc_rst_make(&s_rst, n);
}

static const esp_partition_t *other_slot(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_partition_t *a = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    const esp_partition_t *b = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
    return (run == a) ? b : a;
}

// Pending-verify: o bootloader de fabrica nos aborta e sobe o outro slot, entao nao escreve nada.
// Senao aponta o otadata para o outro slot. Sempre reinicia, mesmo se isso falhar.
static void revert_and_restart(void)
{
    rst_store(0);
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) != ESP_OK ||
        st != ESP_OTA_IMG_PENDING_VERIFY) {
        const esp_partition_t *o = other_slot();
        if (o) esp_ota_set_boot_partition(o);
    }
    esp_restart();
}

static void timer_cb(void *arg)
{
    revert_and_restart();
}

static void restart_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(800));   // deixa a resposta do Bluetooth sair
    revert_and_restart();
    vTaskDelete(NULL);
}

static uint32_t ms_left(void)
{
    if (s_sc.kept) return 0;
    int64_t l = (s_deadline_us - esp_timer_get_time()) / 1000;
    return l < 0 ? 0 : (uint32_t)l;
}

// ---------------------------------------------------------------------------------------------------------------------
// Estado compartilhado (Bluetooth escreve, tela le). Tudo que nao e volatile simples fica sob s_mx.

static SemaphoreHandle_t s_mx;
static TaskHandle_t s_scr_task;
static volatile bool s_ble_up, s_connected, s_secure, s_secure_seen, s_time_set, s_passkey_on;
static volatile int s_ble_err;          // 0 = ok
static volatile int s_bonds;
static volatile uint32_t s_passkey;
static volatile uint8_t s_bright = 60;  // %
static int64_t s_epoch_at_set, s_us_at_set;
static int16_t s_tz_min;
static char s_text[TEXT_MAX + 1];
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint8_t s_own_addr_type;

static void redraw(void)
{
    if (s_scr_task) xTaskNotifyGive(s_scr_task);
}

static bool pair_window_open(void)
{
    return s_bonds == 0 || esp_timer_get_time() < (int64_t)PAIR_WINDOW_S * 1000000;
}

// ---------------------------------------------------------------------------------------------------------------------
// Tela (ST7789 240x240, inicializacao igual a do estagio 1 do sdc2-desk-clock, provada no aparelho)

#define LCD_W      240
#define LCD_H      240
#define LCD_STRIP  16
#define PIN_SCLK   1
#define PIN_MOSI   2
#define PIN_DC     0
#define PIN_RST    3
#define PIN_BL     5      // ativo em nivel baixo

#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define C_BG     RGB(16, 14, 12)
#define C_WHITE  RGB(240, 236, 228)
#define C_GREY   RGB(150, 144, 136)
#define C_ORANGE RGB(217, 119, 87)
#define C_GREEN  RGB(90, 200, 120)
#define C_YELLOW RGB(230, 190, 70)
#define C_RED    RGB(230, 80, 70)

static SemaphoreHandle_t s_dma_done;
static ledc_channel_config_t s_lc;
static bool s_bl_ok;

static inline uint16_t be16(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }   // o painel recebe big-endian

typedef struct { int16_t x, y; uint8_t scale; uint16_t color; char s[32]; } item_t;
#define MAX_ITEMS 14
static item_t s_items[MAX_ITEMS];
static int s_nitems;

static void add(int x, int y, int scale, uint16_t color, const char *s)
{
    if (s_nitems >= MAX_ITEMS) return;
    item_t *it = &s_items[s_nitems++];
    it->x = (int16_t)x;
    it->y = (int16_t)y;
    it->scale = (uint8_t)scale;
    it->color = color;
    strlcpy(it->s, s, sizeof it->s);
}

static void addc(int y, int scale, uint16_t color, const char *s)
{
    int w = (int)strlen(s) * 8 * scale;
    add(w < LCD_W ? (LCD_W - w) / 2 : 0, y, scale, color, s);
}

// Quebra o texto em ate maxl linhas de no maximo 15 caracteres, cortando em espacos quando da.
static int wrap(const char *src, char lines[][16], int maxl)
{
    int n = 0;
    const char *p = src;
    while (*p && n < maxl) {
        while (*p == ' ') p++;
        if (!*p) break;
        int len = (int)strlen(p);
        if (len <= 15) {
            memcpy(lines[n], p, (size_t)len);
            lines[n][len] = 0;
            n++;
            break;
        }
        int cut = 15;
        while (cut > 0 && p[cut] != ' ') cut--;
        if (cut == 0) cut = 15;
        memcpy(lines[n], p, (size_t)cut);
        lines[n][cut] = 0;
        n++;
        p += cut;
    }
    return n;
}

static void build_screen(void)
{
    static const char *dias[7] = { "dom", "seg", "ter", "qua", "qui", "sex", "sab" };
    char text[TEXT_MAX + 1];
    int64_t epoch_at = 0, us_at = 0;
    int tz = 0;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    strlcpy(text, s_text, sizeof text);
    epoch_at = s_epoch_at_set;
    us_at = s_us_at_set;
    tz = s_tz_min;
    xSemaphoreGive(s_mx);

    memset(s_items, 0, sizeof s_items);
    s_nitems = 0;

    if (s_passkey_on) {
        char pk[16];
        snprintf(pk, sizeof pk, "%06u", (unsigned)(s_passkey % 1000000u));
        addc(40, 2, C_ORANGE, "PAREAMENTO");
        addc(96, 4, C_WHITE, pk);
        addc(160, 2, C_GREY, "digite no PC");
        return;
    }

    char st[32];
    uint16_t sc;
    if (s_ble_err) { snprintf(st, sizeof st, "BT erro %d", s_ble_err); sc = C_RED; }
    else if (!s_ble_up) { strlcpy(st, "BT iniciando", sizeof st); sc = C_GREY; }
    else if (s_secure) { strlcpy(st, "BT conectado", sizeof st); sc = C_GREEN; }
    else if (s_connected) { strlcpy(st, "BT conectando", sizeof st); sc = C_YELLOW; }
    else { strlcpy(st, "BT aguardando", sizeof st); sc = C_GREY; }
    add(4, 4, 2, sc, st);

    char sm[32] = "";
    if (!s_sc.kept) snprintf(sm, sizeof sm, "teste %umin", (unsigned)((ms_left() + 59999u) / 60000u));
    if (s_ble_up && pair_window_open()) strlcat(sm, sm[0] ? "  parear: on" : "parear: on", sizeof sm);
    if (sm[0]) add(4, 24, 1, C_GREY, sm);

    char hh[16], dt[48];
    if (s_time_set) {
        int64_t now = epoch_at + (esp_timer_get_time() - us_at) / 1000000 + (int64_t)tz * 60;
        time_t t = (time_t)now;
        struct tm tm;
        gmtime_r(&t, &tm);
        snprintf(hh, sizeof hh, "%02d:%02d", tm.tm_hour, tm.tm_min);
        snprintf(dt, sizeof dt, "%s %02d/%02d/%04d", dias[tm.tm_wday % 7], tm.tm_mday, tm.tm_mon + 1, tm.tm_year + 1900);
    } else {
        strlcpy(hh, "--:--", sizeof hh);
        strlcpy(dt, "sem hora", sizeof dt);
    }
    addc(44, 5, C_ORANGE, hh);
    addc(96, 2, C_WHITE, dt);

    char lines[6][16];
    int n = wrap(text, lines, 6);
    for (int i = 0; i < n; i++) addc(126 + i * 18, 2, C_WHITE, lines[i]);
}

static uint32_t screen_sig(void)
{
    uint32_t h = 2166136261u;   // FNV-1a
    const uint8_t *p = (const uint8_t *)s_items;
    for (size_t i = 0; i < sizeof s_items; i++) { h ^= p[i]; h *= 16777619u; }
    return h ^ (uint32_t)s_nitems;
}

static bool render(esp_lcd_panel_handle_t panel, uint16_t *buf)
{
    const uint16_t bg = be16(C_BG);
    for (int y0 = 0; y0 < LCD_H; y0 += LCD_STRIP) {
        for (int i = 0; i < LCD_W * LCD_STRIP; i++) buf[i] = bg;
        for (int k = 0; k < s_nitems; k++) {
            const item_t *it = &s_items[k];
            int sc = it->scale, h = 8 * sc;
            if (sc < 1 || it->y >= y0 + LCD_STRIP || it->y + h <= y0) continue;
            uint16_t col = be16(it->color);
            int len = (int)strlen(it->s);
            int ys = it->y > y0 ? it->y : y0;
            for (int yy = ys; yy < y0 + LCD_STRIP && yy < it->y + h; yy++) {
                int gy = (yy - it->y) / sc;
                uint16_t *row = buf + (yy - y0) * LCD_W;
                for (int c = 0; c < len; c++) {
                    unsigned char ch = (unsigned char)it->s[c];
                    if (ch < FONT_FIRST || ch > FONT_LAST) ch = '?';
                    uint8_t bits = font8x8[ch - FONT_FIRST][gy];
                    if (!bits) continue;
                    for (int gx = 0; gx < 8; gx++) {
                        if (!(bits & (1u << gx))) continue;
                        int x = it->x + (c * 8 + gx) * sc;
                        for (int dx = 0; dx < sc; dx++) {
                            int xx = x + dx;
                            if (xx >= 0 && xx < LCD_W) row[xx] = col;
                        }
                    }
                }
            }
        }
        if (esp_lcd_panel_draw_bitmap(panel, 0, y0, LCD_W, y0 + LCD_STRIP, buf) != ESP_OK) return false;
        if (xSemaphoreTake(s_dma_done, pdMS_TO_TICKS(500)) != pdTRUE) return false;
    }
    return true;
}

static bool IRAM_ATTR color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *ev, void *ctx)
{
    BaseType_t w = pdFALSE;
    xSemaphoreGiveFromISR(s_dma_done, &w);
    return w == pdTRUE;
}

static void set_backlight(uint8_t pct)
{
    if (!s_bl_ok) return;
    if (pct > 100) pct = 100;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (uint32_t)pct * 255u / 100u);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static void screen_task(void *arg)
{
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;
    uint16_t *buf = NULL;

    const gpio_config_t bl = { .pin_bit_mask = 1ULL << PIN_BL, .mode = GPIO_MODE_OUTPUT };
    if (gpio_config(&bl) != ESP_OK || gpio_set_level(PIN_BL, 1) != ESP_OK) goto stop;   // luz de fundo apagada

    s_dma_done = xSemaphoreCreateBinary();
    buf = heap_caps_malloc(LCD_W * LCD_STRIP * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!s_dma_done || !buf) goto stop;

    const spi_bus_config_t bc = {
        .sclk_io_num = PIN_SCLK, .mosi_io_num = PIN_MOSI, .miso_io_num = -1,
        .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = LCD_W * LCD_STRIP * sizeof(uint16_t),
    };
    if (spi_bus_initialize(SPI2_HOST, &bc, SPI_DMA_CH_AUTO) != ESP_OK) goto stop;

    const esp_lcd_panel_io_spi_config_t ic = {
        .dc_gpio_num = PIN_DC, .cs_gpio_num = -1, .pclk_hz = 40 * 1000 * 1000,
        .lcd_cmd_bits = 8, .lcd_param_bits = 8, .spi_mode = 3, .trans_queue_depth = 1,
        .on_color_trans_done = color_done,
    };
    if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &ic, &io) != ESP_OK) goto stop;

    const esp_lcd_panel_dev_config_t pc = {
        .reset_gpio_num = PIN_RST, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB, .bits_per_pixel = 16,
    };
    if (esp_lcd_new_panel_st7789(io, &pc, &panel) != ESP_OK) goto stop;
    if (esp_lcd_panel_reset(panel) != ESP_OK) goto stop;
    if (esp_lcd_panel_init(panel) != ESP_OK) goto stop;
    if (esp_lcd_panel_invert_color(panel, true) != ESP_OK) goto stop;

    build_screen();
    uint32_t last = screen_sig();
    if (!render(panel, buf)) goto stop;
    if (esp_lcd_panel_disp_on_off(panel, true) != ESP_OK) goto stop;

    // Luz de fundo so agora: LEDC com saida invertida, duty = brilho.
    const ledc_timer_config_t lt = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_8_BIT, .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK,
    };
    if (ledc_timer_config(&lt) != ESP_OK) goto stop;
    s_lc = (ledc_channel_config_t){
        .gpio_num = PIN_BL, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE, .timer_sel = LEDC_TIMER_0, .duty = (uint32_t)s_bright * 255u / 100u, .hpoint = 0,
        .flags.output_invert = 1,
    };
    if (ledc_channel_config(&s_lc) != ESP_OK) goto stop;
    s_bl_ok = true;
    uint8_t bright = s_bright;

    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        if (s_bright != bright) {
            bright = s_bright;
            set_backlight(bright);
        }
        build_screen();
        uint32_t sig = screen_sig();
        if (sig != last) {
            if (!render(panel, buf)) goto stop;
            last = sig;
        }
    }
stop:
    vTaskDelete(NULL);   // tela morta: o resto (Bluetooth, rede de seguranca) continua
}

// ---------------------------------------------------------------------------------------------------------------------
// Bluetooth (NimBLE, so periferico). Servico proprio com 4 caracteristicas, todas exigindo link criptografado e
// autenticado (pareamento com senha):
//   7e1a0001 hora    (escrita): 6 bytes LE: epoch u32 + fuso em minutos i16
//   7e1a0002 texto   (escrita): ate 200 bytes ASCII, mostrado na tela; vazio apaga
//   7e1a0003 comando (escrita): "brilho N" | "limpar" | "esquecer" | "voltar-fabrica"
//   7e1a0004 status  (leitura): texto curto

enum { CH_TIME = 1, CH_TEXT, CH_CMD, CH_STATUS };

static const ble_uuid128_t UUID_SVC = BLE_UUID128_INIT(
    0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x0a, 0x3f, 0x9c, 0x8a, 0x4b, 0x2d, 0x5e, 0x00, 0x00, 0x1a, 0x7e);
static const ble_uuid128_t UUID_TIME = BLE_UUID128_INIT(
    0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x0a, 0x3f, 0x9c, 0x8a, 0x4b, 0x2d, 0x5e, 0x01, 0x00, 0x1a, 0x7e);
static const ble_uuid128_t UUID_TEXT = BLE_UUID128_INIT(
    0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x0a, 0x3f, 0x9c, 0x8a, 0x4b, 0x2d, 0x5e, 0x02, 0x00, 0x1a, 0x7e);
static const ble_uuid128_t UUID_CMD = BLE_UUID128_INIT(
    0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x0a, 0x3f, 0x9c, 0x8a, 0x4b, 0x2d, 0x5e, 0x03, 0x00, 0x1a, 0x7e);
static const ble_uuid128_t UUID_STATUS = BLE_UUID128_INIT(
    0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x0a, 0x3f, 0x9c, 0x8a, 0x4b, 0x2d, 0x5e, 0x04, 0x00, 0x1a, 0x7e);

static void bonds_refresh(void)
{
    int n = 0;
    if (ble_store_util_count(BLE_STORE_OBJ_TYPE_OUR_SEC, &n) == 0) s_bonds = n;
}

static int status_text(char *b, size_t n)
{
    int r = snprintf(b, n, "ver=%s up=%lu kept=%d teste_ms=%lu pcs=%d heap=%u pwr=%u",
                     VER, (unsigned long)(esp_timer_get_time() / 1000000), s_sc.kept ? 1 : 0, (unsigned long)ms_left(),
                     s_bonds, (unsigned)esp_get_free_heap_size(), (unsigned)s_pwr);
    if (r < 0) return 0;
    return r >= (int)n ? (int)n - 1 : r;
}

static bool starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

static int handle_cmd(char *c, uint16_t conn)
{
    if (starts(c, "brilho ")) {
        int v = 0;
        const char *p = c + 7;
        if (!*p) return BLE_ATT_ERR_UNLIKELY;
        for (; *p; p++) {
            if (*p < '0' || *p > '9') return BLE_ATT_ERR_UNLIKELY;
            v = v * 10 + (*p - '0');
            if (v > 100) return BLE_ATT_ERR_UNLIKELY;
        }
        s_bright = (uint8_t)(v < 5 ? 5 : v);
        redraw();
        return 0;
    }
    if (!strcmp(c, "limpar")) {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        s_text[0] = 0;
        xSemaphoreGive(s_mx);
        redraw();
        return 0;
    }
    if (!strcmp(c, "esquecer")) {   // apaga todos os pareamentos; o proximo PC pode parear de novo
        ble_store_clear();
        bonds_refresh();
        if (conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
        redraw();
        return 0;
    }
    if (!strcmp(c, "voltar-fabrica")) {
        if (xTaskCreate(restart_task, "rv", 3072, NULL, 5, NULL) != pdPASS) revert_and_restart();
        return 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static int chr_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    int which = (int)(intptr_t)arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        if (which != CH_STATUS) return BLE_ATT_ERR_UNLIKELY;
        char b[160];
        int n = status_text(b, sizeof b);
        return os_mbuf_append(ctxt->om, b, (uint16_t)n) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;

    uint8_t buf[TEXT_MAX + 1];
    uint16_t len = 0;
    if (OS_MBUF_PKTLEN(ctxt->om) > TEXT_MAX) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, TEXT_MAX, &len) != 0) return BLE_ATT_ERR_UNLIKELY;
    buf[len] = 0;

    switch (which) {
    case CH_TIME: {
        if (len != 6) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        uint32_t epoch = (uint32_t)buf[0] | (uint32_t)buf[1] << 8 | (uint32_t)buf[2] << 16 | (uint32_t)buf[3] << 24;
        int16_t tz = (int16_t)((uint16_t)buf[4] | (uint16_t)buf[5] << 8);
        if (epoch < 1700000000u || tz < -840 || tz > 840) return BLE_ATT_ERR_UNLIKELY;
        xSemaphoreTake(s_mx, portMAX_DELAY);
        s_epoch_at_set = (int64_t)epoch;
        s_us_at_set = esp_timer_get_time();
        s_tz_min = tz;
        xSemaphoreGive(s_mx);
        s_time_set = true;
        redraw();
        return 0;
    }
    case CH_TEXT: {
        for (uint16_t i = 0; i < len; i++) {
            if (buf[i] == '\n' || buf[i] == '\r' || buf[i] == '\t') buf[i] = ' ';
            else if (buf[i] < 0x20 || buf[i] > 0x7e) buf[i] = '?';
        }
        xSemaphoreTake(s_mx, portMAX_DELAY);
        strlcpy(s_text, (const char *)buf, sizeof s_text);
        xSemaphoreGive(s_mx);
        redraw();
        return 0;
    }
    case CH_CMD:
        return handle_cmd((char *)buf, conn);
    default:
        return BLE_ATT_ERR_UNLIKELY;
    }
}

#define WFLAGS (BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN)
#define RFLAGS (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN)

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &UUID_SVC.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            { .uuid = &UUID_TIME.u,   .access_cb = chr_access, .arg = (void *)(intptr_t)CH_TIME,   .flags = WFLAGS },
            { .uuid = &UUID_TEXT.u,   .access_cb = chr_access, .arg = (void *)(intptr_t)CH_TEXT,   .flags = WFLAGS },
            { .uuid = &UUID_CMD.u,    .access_cb = chr_access, .arg = (void *)(intptr_t)CH_CMD,    .flags = WFLAGS },
            { .uuid = &UUID_STATUS.u, .access_cb = chr_access, .arg = (void *)(intptr_t)CH_STATUS, .flags = RFLAGS },
            { 0 },
        },
    },
    { 0 },
};

static int gap_event(struct ble_gap_event *ev, void *arg);

static void advertise(void)
{
    struct ble_hs_adv_fields f;
    memset(&f, 0, sizeof f);
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    const char *name = ble_svc_gap_device_name();
    f.name = (uint8_t *)name;
    f.name_len = (uint8_t)strlen(name);
    f.name_is_complete = 1;
    if (ble_gap_adv_set_fields(&f) != 0) { s_ble_err = 2; redraw(); return; }

    struct ble_gap_adv_params p;
    memset(&p, 0, sizeof p);
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    int rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) { s_ble_err = 3; redraw(); }
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    struct ble_gap_conn_desc d;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn = ev->connect.conn_handle;
            s_connected = true;
        } else {
            advertise();
        }
        redraw();
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_connected = false;
        s_secure = false;
        s_passkey_on = false;
        advertise();
        redraw();
        return 0;
    case BLE_GAP_EVENT_ENC_CHANGE:
        if (ev->enc_change.status == 0 && ble_gap_conn_find(ev->enc_change.conn_handle, &d) == 0 &&
            d.sec_state.encrypted && d.sec_state.authenticated) {
            s_secure = true;
            s_secure_seen = true;
        }
        s_passkey_on = false;
        bonds_refresh();
        redraw();
        return 0;
    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (ev->passkey.params.action == BLE_SM_IOACT_DISP && pair_window_open()) {
            struct ble_sm_io pk;
            memset(&pk, 0, sizeof pk);
            pk.action = BLE_SM_IOACT_DISP;
            pk.passkey = esp_random() % 1000000u;
            s_passkey = pk.passkey;
            s_passkey_on = true;
            redraw();
            ble_sm_inject_io(ev->passkey.conn_handle, &pk);
        } else {
            ble_gap_terminate(ev->passkey.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        return 0;
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        if (!pair_window_open()) return BLE_GAP_REPEAT_PAIRING_IGNORE;
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        return 0;
    default:
        return 0;
    }
}

static void on_sync(void)
{
    if (ble_hs_util_ensure_addr(0) != 0) { s_ble_err = 4; redraw(); return; }
    if (ble_hs_id_infer_auto(0, &s_own_addr_type) != 0) { s_ble_err = 5; redraw(); return; }
    bonds_refresh();
    s_ble_up = true;
    advertise();
    redraw();
}

static void on_reset(int reason)
{
    s_ble_up = false;
    redraw();
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void ble_start(void)
{
    if (nimble_port_init() != ESP_OK) { s_ble_err = 1; redraw(); return; }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_gatts_count_cfg(s_svcs) != 0 || ble_gatts_add_svcs(s_svcs) != 0) { s_ble_err = 6; redraw(); return; }
    if (ble_svc_gap_device_name_set(DEV_NAME) != 0) { s_ble_err = 7; redraw(); return; }
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
}

// ---------------------------------------------------------------------------------------------------------------------
// 1 Hz: "mantido" / contadores. A parte de AP do safety_core nao se aplica (nao ha Wi-Fi): start_ap/stop_ap sao ignorados.

static void tick_cb(void *arg)
{
    sc_tick_in_t in = { (uint32_t)(esp_timer_get_time() / 1000000), s_secure_seen, s_time_set, s_nvs_ok };
    sc_tick_out_t o = sc_tick(&s_sc, &in);
    if (o.clear_pwr_boots && nvs_set_u8(s_nh, "pwr_boots", 0) == ESP_OK) nvs_commit(s_nh);
    if (o.clear_crash_counter) rst_store(0);
    if (o.write_kept) {
        bool ok = nvs_set_blob(s_nh, "kept_sha", s_sha, sizeof s_sha) == ESP_OK && nvs_commit(s_nh) == ESP_OK;
        sc_kept_write_done(&s_sc, ok);
        if (ok) esp_timer_stop(s_timer);
    }
}

void app_main(void)
{
    // 1. contador de travamentos, antes de qualquer coisa que possa travar
    sc_state_init(&s_sc, false);
    esp_reset_reason_t reason = esp_reset_reason();
    sc_reset_class_t cls = reason == ESP_RST_POWERON ? SC_RESET_POWERON : SC_RESET_OTHER;
    sc_crash_t cr = sc_crash_boot(&s_rst, cls);
    rst_store(cr.store_count);
    if (cr.revert) revert_and_restart();   // nao retorna

    // 2. NVS: qualquer erro = sem persistencia; nada aqui apaga o NVS
    bool nvs_init = nvs_flash_init() == ESP_OK;
    s_nvs_ok = nvs_init && nvs_open("relogiobt", NVS_READWRITE, &s_nh) == ESP_OK;
    if (s_nvs_ok && sc_pwr_hatch_active(cls, s_nvs_ok)) {   // 3. alcapao de tomada
        uint8_t v = 0;
        nvs_get_u8(s_nh, "pwr_boots", &v);
        v = sc_pwr_next(v);
        sc_pwr_t pw = sc_pwr_after_write(v, nvs_set_u8(s_nh, "pwr_boots", v) == ESP_OK && nvs_commit(s_nh) == ESP_OK);
        s_pwr = pw.shown;
        s_sc.pwr_pending = pw.pending;
        if (pw.revert) {
            nvs_set_u8(s_nh, "pwr_boots", 0);
            nvs_commit(s_nh);
            revert_and_restart();   // nao retorna
        }
    }

    // 4. periodo de teste: a menos que este ELF exato ja tenha sido mantido, volta ao de fabrica em 10 minutos
    memcpy(s_sha, esp_app_get_description()->app_elf_sha256, sizeof s_sha);
    uint8_t saved[SC_SHA_LEN];
    size_t sl = sizeof saved;
    bool got = s_nvs_ok && nvs_get_blob(s_nh, "kept_sha", saved, &sl) == ESP_OK;
    s_sc.kept = sc_kept_matches(s_nvs_ok, got, sl, saved, s_sha);
    s_deadline_us = esp_timer_get_time() + SC_TRIAL_US;
    const esp_timer_create_args_t ta = { .callback = timer_cb, .name = "fallback" };
    if (esp_timer_create(&ta, &s_timer) != ESP_OK || (sc_arm_trial(s_sc.kept) && esp_timer_start_once(s_timer, SC_TRIAL_US) != ESP_OK)) {
        revert_and_restart();   // sem timer nao ha garantia de volta
    }
    const esp_timer_create_args_t ka = { .callback = tick_cb, .name = "tick" };
    if (esp_timer_create(&ka, &s_tick) != ESP_OK || esp_timer_start_periodic(s_tick, 1000000) != ESP_OK) revert_and_restart();

    // 5. tela e Bluetooth por ultimo: tudo acima ja esta armado
    s_mx = xSemaphoreCreateMutex();
    if (!s_mx) return;   // sem memoria: o periodo de teste volta ao de fabrica
    if (xTaskCreate(screen_task, "screen", 4096, NULL, 2, &s_scr_task) != pdPASS) s_scr_task = NULL;
    ble_start();
}
