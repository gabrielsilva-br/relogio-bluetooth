// Relogio-BT: firmware so-Bluetooth para o relogio SDC2 (ESP32-C2, ST7789 240x240).
//
// O Wi-Fi nunca e ligado. O relogio anuncia "Relogio-BT" por Bluetooth Low Energy e so aceita comandos de um computador
// pareado com senha (LE Secure Connections, MITM: o relogio mostra 6 digitos, o PC digita). O app do PC manda a hora,
// cartoes, mensagens, animacoes e atualizacoes deste firmware (escritas no outro slot, com o periodo de teste valendo).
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
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <time.h>
#include "esp_attr.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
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
#include "ui.h"
#include "mascote.h"

void ble_store_config_init(void);

#define VER            "0.4"
#define DEV_NAME       "Relogio-BT"
#define PAIR_WINDOW_S  180      // pareamento novo so com nenhum PC pareado ou nos primeiros 3 minutos depois de ligar
#define TEXT_MAX       UI_TEXT_MAX
#define WRITE_MAX      300      // maior escrita aceita (um cartao completo)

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
static volatile uint8_t s_rot = 8;      // segundos por tela (o relogio fica o dobro)
static ui_card_t s_cards[UI_CARDS];
static int64_t s_epoch_at_set, s_us_at_set;
static int16_t s_tz_min;
static char s_text[TEXT_MAX + 1];
static ui_notif_t s_notif;
static ui_music_t s_music;
static ui_weather_t s_weather;
static volatile int64_t s_notif_until;   // mostra a notificacao ate este instante (esp_timer, us)
#define NOTIF_US (10 * 1000000LL)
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
// Configuracao salva, animacoes e area de dados.
//
// Animacoes podem vir de 3 lugares: as embutidas (mascote "Bit", na flash do programa), a enviada pelo app para a RAM
// (some ao desligar) e as gravadas na particao de dados "spiffs" (8 posicoes de 256 KB). A particao de dados e a mesma
// onde o firmware de fabrica guarda as fotos dele, entao ela so e usada depois que os DOIS slots de programa sao este
// firmware (comando "substituir-fabrica" ou uma atualizacao pelo app): enquanto o de fabrica existir, nada nela e tocado.

#define TELA_RELOGIO  0x01
#define TELA_CARTOES  0x02
#define TELA_MENSAGEM 0x04
#define TELA_ANIM     0x08
#define TELA_MUSICA   0x10
#define TELA_CLIMA    0x20
#define TELA_NOTIF    0x40
#define TELA_TODAS    0x7F
#define ANIM_RAM_MAX  40960
#define N_SLOTS       8
#define SLOT_SIZE     0x40000
#define SLOT_HDR      16
#define SECTOR        4096

static volatile uint8_t s_telas = TELA_TODAS;
static SemaphoreHandle_t s_anim_mx;   // protege a animacao em uso (a tela segura enquanto desenha)
static char s_anim_sel[8] = "m1";
static const uint8_t *s_anim_ptr;
static size_t s_anim_len;
static int s_anim_nf;
static esp_partition_mmap_handle_t s_anim_map;
static bool s_anim_mapped;
static uint8_t *s_ram;
static size_t s_ram_len;
static bool s_ram_ok;
static const esp_partition_t *s_data;
static volatile bool s_storage_ok;
static volatile uint8_t s_slots;      // bit k = posicao k tem animacao gravada
static volatile int s_copy = 0;       // substituir-fabrica: 0 nada, 1..100 copiando (%), 101 pronto, -1 erro

static void save_u8(const char *k, uint8_t v)
{
    if (s_nvs_ok && nvs_set_u8(s_nh, k, v) == ESP_OK) nvs_commit(s_nh);
}

static void save_str(const char *k, const char *v)
{
    if (s_nvs_ok && nvs_set_str(s_nh, k, v) == ESP_OK) nvs_commit(s_nh);
}

static bool other_is_ours(void)
{
    const esp_partition_t *o = other_slot();
    esp_app_desc_t d;
    return o && esp_ota_get_partition_description(o, &d) == ESP_OK && strncmp(d.project_name, "relogiobt", sizeof d.project_name) == 0;
}

static void storage_refresh(void)
{
    s_storage_ok = s_data && other_is_ours();
    uint8_t bits = 0;
    if (s_storage_ok) {
        for (int k = 0; k < N_SLOTS; k++) {
            uint8_t h[SLOT_HDR];
            if (esp_partition_read(s_data, (size_t)k * SLOT_SIZE, h, sizeof h) != ESP_OK) continue;
            uint32_t len = (uint32_t)h[4] | (uint32_t)h[5] << 8 | (uint32_t)h[6] << 16 | (uint32_t)h[7] << 24;
            if (!memcmp(h, "RBT1", 4) && len > 0 && len <= SLOT_SIZE - SLOT_HDR) bits |= (uint8_t)(1u << k);
        }
    }
    s_slots = bits;
}

static void anim_drop_locked(void)
{
    if (s_anim_mapped) esp_partition_munmap(s_anim_map);
    s_anim_mapped = false;
    s_anim_ptr = NULL;
    s_anim_len = 0;
    s_anim_nf = 0;
}

// Escolhe a animacao: "off", "m1".."m5" (embutidas), "ram", "s0".."s7" (gravadas). Salva a escolha. false = nao deu.
static bool anim_select(const char *sel)
{
    bool ok = false;
    xSemaphoreTake(s_anim_mx, portMAX_DELAY);
    anim_drop_locked();
    if (!strcmp(sel, "off")) {
        ok = true;
    } else if (sel[0] == 'm' && sel[1] >= '1' && sel[1] < '1' + N_MASCOTES && !sel[2]) {
        s_anim_ptr = MASCOTES[sel[1] - '1'].dados;
        s_anim_len = MASCOTES[sel[1] - '1'].tam;
    } else if (!strcmp(sel, "ram") && s_ram_ok) {
        s_anim_ptr = s_ram;
        s_anim_len = s_ram_len;
    } else if (sel[0] == 's' && sel[1] >= '0' && sel[1] < '0' + N_SLOTS && !sel[2] && s_storage_ok && (s_slots & (1u << (sel[1] - '0')))) {
        size_t base = (size_t)(sel[1] - '0') * SLOT_SIZE;
        uint8_t h[SLOT_HDR];
        const void *p = NULL;
        if (esp_partition_read(s_data, base, h, sizeof h) == ESP_OK) {
            uint32_t len = (uint32_t)h[4] | (uint32_t)h[5] << 8 | (uint32_t)h[6] << 16 | (uint32_t)h[7] << 24;
            if (len > 0 && len <= SLOT_SIZE - SLOT_HDR &&
                esp_partition_mmap(s_data, base, SLOT_HDR + len, ESP_PARTITION_MMAP_DATA, &p, &s_anim_map) == ESP_OK) {
                s_anim_mapped = true;
                s_anim_ptr = (const uint8_t *)p + SLOT_HDR;
                s_anim_len = len;
            }
        }
    }
    if (s_anim_ptr) {
        s_anim_nf = ui_anim_check(s_anim_ptr, s_anim_len);
        ok = s_anim_nf > 0;
        if (!ok) anim_drop_locked();
    }
    if (ok) strlcpy(s_anim_sel, sel, sizeof s_anim_sel);
    xSemaphoreGive(s_anim_mx);
    if (ok) save_str("anim", sel);
    redraw();
    return ok;
}

// Tira a animacao de uso se ela estiver em `sel` (antes de sobrescrever a RAM ou uma posicao).
static void anim_release(const char *sel)
{
    xSemaphoreTake(s_anim_mx, portMAX_DELAY);
    if (!strcmp(s_anim_sel, sel)) anim_drop_locked();
    xSemaphoreGive(s_anim_mx);
}

// substituir-fabrica: copia este programa para o outro slot (o do firmware de fabrica). Nao muda o slot de boot.
static void copy_task(void *arg)
{
    static uint8_t b[SECTOR];
    const esp_partition_t *run = esp_ota_get_running_partition(), *o = other_slot();
    esp_ota_handle_t h;
    s_copy = 1;
    if (!run || !o || esp_ota_begin(o, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) { s_copy = -1; goto out; }
    for (size_t off = 0; off < run->size; off += SECTOR) {
        if (esp_partition_read(run, off, b, SECTOR) != ESP_OK || esp_ota_write(h, b, SECTOR) != ESP_OK) {
            esp_ota_abort(h);
            s_copy = -1;
            goto out;
        }
        s_copy = 1 + (int)(off * 99 / run->size);
        vTaskDelay(1);
    }
    s_copy = esp_ota_end(h) == ESP_OK ? 101 : -1;
    storage_refresh();
out:
    redraw();
    vTaskDelete(NULL);
}

static void reboot_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(800));
    rst_store(0);
    esp_restart();
}

// ---------------------------------------------------------------------------------------------------------------------
// Tela (ST7789 240x240, inicializacao igual a do estagio 1 do sdc2-desk-clock, provada no aparelho). O desenho em si
// esta em ui.c (C puro, testado no PC com tools/preview.c).

#define LCD_STRIP  16
#define PIN_SCLK   1
#define PIN_MOSI   2
#define PIN_DC     0
#define PIN_RST    3
#define PIN_BL     5      // ativo em nivel baixo

static SemaphoreHandle_t s_dma_done;
static ledc_channel_config_t s_lc;
static bool s_bl_ok;
static ui_state_t s_ui;   // so a tarefa da tela usa

static void snapshot(ui_state_t *u)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    memcpy(u->text, s_text, sizeof u->text);
    memcpy(u->cards, s_cards, sizeof u->cards);
    u->notif = s_notif;
    u->music = s_music;
    u->weather = s_weather;
    int64_t epoch_at = s_epoch_at_set, us_at = s_us_at_set;
    int tz = s_tz_min;
    xSemaphoreGive(s_mx);

    uint8_t telas = s_telas;
    u->show_clock = telas & TELA_RELOGIO;
    u->show_cards = telas & TELA_CARTOES;
    u->show_msg = telas & TELA_MENSAGEM;
    u->show_anim = telas & TELA_ANIM;
    u->show_music = telas & TELA_MUSICA;
    u->show_weather = telas & TELA_CLIMA;
    u->notif_on = (telas & TELA_NOTIF) && esp_timer_get_time() < s_notif_until;
    u->anim = s_anim_ptr;          // quem chama segura s_anim_mx ate terminar de desenhar
    u->anim_len = s_anim_len;
    u->ble_err = s_ble_err;
    u->bt = s_ble_err ? UI_BT_ERR : !s_ble_up ? UI_BT_START : s_secure ? UI_BT_OK : s_connected ? UI_BT_LINKING : UI_BT_IDLE;
    u->passkey_on = s_passkey_on;
    u->passkey = s_passkey;
    u->kept = s_sc.kept;
    u->trial_min = (ms_left() + 59999u) / 60000u;
    u->pair_open = s_ble_up && pair_window_open();
    u->time_set = s_time_set;
    if (u->time_set) {
        int64_t now = epoch_at + (esp_timer_get_time() - us_at) / 1000000 + (int64_t)tz * 60;
        time_t t = (time_t)now;
        struct tm tm;
        gmtime_r(&t, &tm);
        u->hour = tm.tm_hour;
        u->min = tm.tm_min;
        u->wday = tm.tm_wday;
        u->mday = tm.tm_mday;
        u->mon = tm.tm_mon;
        u->year = tm.tm_year + 1900;
    }
}

static bool render(esp_lcd_panel_handle_t panel, uint16_t *buf)
{
    for (int y0 = 0; y0 < UI_H; y0 += LCD_STRIP) {
        ui_render(y0, LCD_STRIP, buf);
        if (esp_lcd_panel_draw_bitmap(panel, 0, y0, UI_W, y0 + LCD_STRIP, buf) != ESP_OK) return false;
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
    buf = heap_caps_malloc(UI_W * LCD_STRIP * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!s_dma_done || !buf) goto stop;

    const spi_bus_config_t bc = {
        .sclk_io_num = PIN_SCLK, .mosi_io_num = PIN_MOSI, .miso_io_num = -1,
        .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = UI_W * LCD_STRIP * sizeof(uint16_t),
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

    int screen = 0, frame = 0;
    bool was_anim = false;
    int64_t since = esp_timer_get_time(), next_frame = 0;
    xSemaphoreTake(s_anim_mx, portMAX_DELAY);
    snapshot(&s_ui);
    ui_build(&s_ui, screen);
    bool drawn = render(panel, buf);
    xSemaphoreGive(s_anim_mx);
    uint32_t last = ui_sig();
    if (!drawn) goto stop;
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

    int wait_ms = 500;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));
        if (s_bright != bright) {
            bright = s_bright;
            set_backlight(bright);
        }
        xSemaphoreTake(s_anim_mx, portMAX_DELAY);
        snapshot(&s_ui);
        int n = ui_screen_count(&s_ui);
        int64_t now = esp_timer_get_time();
        bool long_screen = ui_screen_is_clock(&s_ui, screen) || ui_screen_is_anim(&s_ui, screen);
        int64_t dwell = (int64_t)(s_rot < 3 ? 3 : s_rot) * 1000000 * (long_screen ? 2 : 1);
        if (screen >= n) { screen = 0; since = now; }
        else if (n > 1 && now - since >= dwell) { screen = (screen + 1) % n; since = now; }
        wait_ms = 500;
        bool is_anim = ui_screen_is_anim(&s_ui, screen) && s_anim_nf > 0;
        if (is_anim) {
            if (!was_anim) { frame = 0; next_frame = now + (int64_t)ui_anim_delay(s_anim_ptr, 0) * 1000; }
            else if (now >= next_frame) {
                frame = (frame + 1) % s_anim_nf;
                next_frame = now + (int64_t)ui_anim_delay(s_anim_ptr, frame) * 1000;
            }
            int64_t left = (next_frame - now) / 1000;
            wait_ms = left < 10 ? 10 : left > 500 ? 500 : (int)left;
        }
        was_anim = is_anim;
        s_ui.anim_frame = frame;
        ui_build(&s_ui, screen);
        uint32_t sig = ui_sig();
        bool ok = true;
        if (sig != last) {
            ok = render(panel, buf);
            last = sig;
        }
        xSemaphoreGive(s_anim_mx);
        if (!ok) goto stop;
    }
stop:
    vTaskDelete(NULL);   // tela morta: o resto (Bluetooth, rede de seguranca) continua
}

// ---------------------------------------------------------------------------------------------------------------------
// Bluetooth (NimBLE, so periferico). Servico proprio com 5 caracteristicas, todas exigindo link criptografado e
// autenticado (pareamento com senha):
//   7e1a0001 hora    (escrita): 6 bytes LE: epoch u32 + fuso em minutos i16
//   7e1a0002 texto   (escrita): ate 200 bytes UTF-8, mostrado na tela de mensagem; vazio apaga
//   7e1a0003 comando (escrita): "brilho N" | "rotacao N" | "telas RCMAPWN" (0/1: relogio cartoes mensagem animacao
//                               musica clima notificacoes; 4 a 7 digitos) | "anim m1..m5|ram|s0..s7|off" |
//                               "limpar" | "esquecer" | "voltar-fabrica" | "substituir-fabrica sim"
//   7e1a0004 status  (leitura): texto curto
//   7e1a0005 cartao  (escrita): "slot|titulo|rotulo;valor;pct|..." (UTF-8, ate 4 linhas; titulo vazio apaga o cartao)
//   7e1a0006 animacao (escrita): 1 inicio [u32 tamanho][u8 destino 0..7 ou 255=RAM] | 2 dados [u32 pos][bytes] |
//                               3 fim [u32 crc32] | 4 apagar [u8 posicao]
//   7e1a0007 atualizacao (escrita): 16 inicio [u32 tamanho][u8 1 = pode apagar o firmware de fabrica] |
//                               17 dados [u32 pos][bytes] | 18 fim (confere, troca o slot de boot e reinicia) | 19 cancelar
//   7e1a0008 informacoes (escrita): notificacao, musica ou clima vindos do PC (formato em ui.h, ui_parse_info)

enum { CH_TIME = 1, CH_TEXT, CH_CMD, CH_STATUS, CH_CARD, CH_ANIM, CH_OTA, CH_INFO };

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
static const ble_uuid128_t UUID_CARD = BLE_UUID128_INIT(
    0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x0a, 0x3f, 0x9c, 0x8a, 0x4b, 0x2d, 0x5e, 0x05, 0x00, 0x1a, 0x7e);
static const ble_uuid128_t UUID_ANIM = BLE_UUID128_INIT(
    0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x0a, 0x3f, 0x9c, 0x8a, 0x4b, 0x2d, 0x5e, 0x06, 0x00, 0x1a, 0x7e);
static const ble_uuid128_t UUID_OTA = BLE_UUID128_INIT(
    0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x0a, 0x3f, 0x9c, 0x8a, 0x4b, 0x2d, 0x5e, 0x07, 0x00, 0x1a, 0x7e);
static const ble_uuid128_t UUID_INFO = BLE_UUID128_INIT(
    0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x0a, 0x3f, 0x9c, 0x8a, 0x4b, 0x2d, 0x5e, 0x08, 0x00, 0x1a, 0x7e);

static void bonds_refresh(void)
{
    int n = 0;
    if (ble_store_util_count(BLE_STORE_OBJ_TYPE_OUR_SEC, &n) == 0) s_bonds = n;
}

static int status_text(char *b, size_t n)
{
    char other[33] = "-";
    const esp_partition_t *o = other_slot();
    esp_app_desc_t d;
    if (o && esp_ota_get_partition_description(o, &d) == ESP_OK) {
        size_t i = 0;
        for (; i < sizeof other - 1 && d.project_name[i]; i++) {
            char c = d.project_name[i];
            other[i] = (c > 0x20 && c < 0x7f) ? c : '_';
        }
        other[i] = 0;
    }
    int r = snprintf(b, n, "ver=%s up=%lu kept=%d teste_ms=%lu pcs=%d heap=%u pwr=%u outro=%s dados=%d slots=%u anim=%s telas=%u copia=%d",
                     VER, (unsigned long)(esp_timer_get_time() / 1000000), s_sc.kept ? 1 : 0, (unsigned long)ms_left(),
                     s_bonds, (unsigned)esp_get_free_heap_size(), (unsigned)s_pwr, other, s_storage_ok ? 1 : 0,
                     (unsigned)s_slots, s_anim_sel, (unsigned)s_telas, s_copy);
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
        save_u8("bright", s_bright);
        redraw();
        return 0;
    }
    if (starts(c, "rotacao ")) {
        int v = 0;
        const char *p = c + 8;
        if (!*p) return BLE_ATT_ERR_UNLIKELY;
        for (; *p; p++) {
            if (*p < '0' || *p > '9') return BLE_ATT_ERR_UNLIKELY;
            v = v * 10 + (*p - '0');
            if (v > 60) return BLE_ATT_ERR_UNLIKELY;
        }
        s_rot = (uint8_t)(v < 3 ? 3 : v);
        save_u8("rot", s_rot);
        redraw();
        return 0;
    }
    if (starts(c, "telas ")) {
        const char *p = c + 6;
        size_t np = strlen(p);
        if (np < 4 || np > 7) return BLE_ATT_ERR_UNLIKELY;
        uint8_t v = np < 7 ? (uint8_t)(TELA_TODAS & ~((1u << np) - 1)) : 0;   // app antigo: as telas novas ficam ligadas
        for (size_t i = 0; i < np; i++) {
            if (p[i] != '0' && p[i] != '1') return BLE_ATT_ERR_UNLIKELY;
            if (p[i] == '1') v |= (uint8_t)(1u << i);
        }
        s_telas = v;
        save_u8("telas", v);
        redraw();
        return 0;
    }
    if (starts(c, "anim ")) {
        return anim_select(c + 5) ? 0 : BLE_ATT_ERR_UNLIKELY;
    }
    if (!strcmp(c, "substituir-fabrica sim")) {
        if (other_is_ours()) { s_copy = 101; storage_refresh(); return 0; }
        if (s_copy > 0 && s_copy <= 100) return 0;   // ja copiando
        return xTaskCreate(copy_task, "copia", 3072, NULL, 3, NULL) == pdPASS ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (!strcmp(c, "limpar")) {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        s_text[0] = 0;
        memset(s_cards, 0, sizeof s_cards);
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

static inline uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

// ---- envio de animacao (so a tarefa do NimBLE mexe em s_up) ----
static struct { bool active; int dest; uint32_t total, got, erased; } s_up;   // dest 255 = RAM

static int up_fail(void)
{
    s_up.active = false;
    return BLE_ATT_ERR_UNLIKELY;
}

static int anim_write(const uint8_t *b, uint16_t len)
{
    if (len < 1) return BLE_ATT_ERR_UNLIKELY;
    switch (b[0]) {
    case 1: {   // inicio
        if (len != 6) return up_fail();
        uint32_t total = le32(b + 1);
        int dest = b[5];
        if (total == 0) return up_fail();
        if (dest == 255) {
            if (total > ANIM_RAM_MAX) return up_fail();
            anim_release("ram");
            s_ram_ok = false;
            if (!s_ram) s_ram = malloc(ANIM_RAM_MAX);
            if (!s_ram) return up_fail();
        } else {
            if (dest >= N_SLOTS || !s_storage_ok || total > SLOT_SIZE - SLOT_HDR) return up_fail();
            char sel[4] = { 's', (char)('0' + dest), 0, 0 };
            anim_release(sel);
            s_slots &= (uint8_t)~(1u << dest);
            if (esp_partition_erase_range(s_data, (size_t)dest * SLOT_SIZE, SECTOR) != ESP_OK) return up_fail();
        }
        s_up.active = true;
        s_up.dest = dest;
        s_up.total = total;
        s_up.got = 0;
        s_up.erased = SECTOR;
        return 0;
    }
    case 2: {   // dados
        if (!s_up.active || len < 6) return up_fail();
        uint32_t off = le32(b + 1), n = (uint32_t)len - 5;
        if (off != s_up.got || n > s_up.total - s_up.got) return up_fail();
        if (s_up.dest == 255) {
            memcpy(s_ram + off, b + 5, n);
        } else {
            size_t base = (size_t)s_up.dest * SLOT_SIZE;
            while (s_up.erased < SLOT_HDR + off + n) {
                if (esp_partition_erase_range(s_data, base + s_up.erased, SECTOR) != ESP_OK) return up_fail();
                s_up.erased += SECTOR;
            }
            if (esp_partition_write(s_data, base + SLOT_HDR + off, b + 5, n) != ESP_OK) return up_fail();
        }
        s_up.got += n;
        return 0;
    }
    case 3: {   // fim: confere o CRC e o formato, depois passa a mostrar
        if (!s_up.active || len != 5 || s_up.got != s_up.total) return up_fail();
        uint32_t want = le32(b + 1), crc = 0;
        s_up.active = false;
        if (s_up.dest == 255) {
            crc = ui_crc32(0, s_ram, s_up.total);
            if (crc != want || ui_anim_check(s_ram, s_up.total) <= 0) return BLE_ATT_ERR_UNLIKELY;
            s_ram_len = s_up.total;
            s_ram_ok = true;
            return anim_select("ram") ? 0 : BLE_ATT_ERR_UNLIKELY;
        }
        size_t base = (size_t)s_up.dest * SLOT_SIZE;
        uint8_t chunk[128];
        for (uint32_t p = 0; p < s_up.total; p += sizeof chunk) {
            uint32_t m = s_up.total - p < sizeof chunk ? s_up.total - p : sizeof chunk;
            if (esp_partition_read(s_data, base + SLOT_HDR + p, chunk, m) != ESP_OK) return BLE_ATT_ERR_UNLIKELY;
            crc = ui_crc32(crc, chunk, m);
        }
        if (crc != want) return BLE_ATT_ERR_UNLIKELY;
        uint8_t h[SLOT_HDR] = { 'R', 'B', 'T', '1' };
        for (int i = 0; i < 4; i++) {
            h[4 + i] = (uint8_t)(s_up.total >> (8 * i));
            h[8 + i] = (uint8_t)(crc >> (8 * i));
        }
        if (esp_partition_write(s_data, base, h, sizeof h) != ESP_OK) return BLE_ATT_ERR_UNLIKELY;
        s_slots |= (uint8_t)(1u << s_up.dest);
        char sel[4] = { 's', (char)('0' + s_up.dest), 0, 0 };
        return anim_select(sel) ? 0 : BLE_ATT_ERR_UNLIKELY;
    }
    case 4: {   // apagar posicao
        if (len != 2 || b[1] >= N_SLOTS || !s_storage_ok) return BLE_ATT_ERR_UNLIKELY;
        char sel[4] = { 's', (char)('0' + b[1]), 0, 0 };
        anim_release(sel);
        s_slots &= (uint8_t)~(1u << b[1]);
        return esp_partition_erase_range(s_data, (size_t)b[1] * SLOT_SIZE, SECTOR) == ESP_OK ? 0 : BLE_ATT_ERR_UNLIKELY;
    }
    default:
        return BLE_ATT_ERR_UNLIKELY;
    }
}

// ---- atualizacao do firmware pelo Bluetooth: grava o OUTRO slot; o novo programa entra em periodo de teste e, se nao
// for mantido, o relogio volta para este. Se o outro slot ainda e o firmware de fabrica, so com confirmacao explicita. ----
static struct { bool active; esp_ota_handle_t h; const esp_partition_t *p; uint32_t total, got; } s_ota;

static int ota_fail(void)
{
    if (s_ota.active) esp_ota_abort(s_ota.h);
    s_ota.active = false;
    return BLE_ATT_ERR_UNLIKELY;
}

static int ota_write(const uint8_t *b, uint16_t len)
{
    if (len < 1) return BLE_ATT_ERR_UNLIKELY;
    switch (b[0]) {
    case 16: {
        if (len != 6) return ota_fail();
        if (s_ota.active) ota_fail();
        uint32_t total = le32(b + 1);
        const esp_partition_t *o = other_slot();
        if (!o || total == 0 || total > o->size) return ota_fail();
        if (!other_is_ours() && b[5] != 1) return ota_fail();   // ainda e o de fabrica: precisa de confirmacao
        if (s_copy > 0 && s_copy <= 100) return ota_fail();     // copia em andamento
        if (esp_ota_begin(o, OTA_WITH_SEQUENTIAL_WRITES, &s_ota.h) != ESP_OK) return BLE_ATT_ERR_UNLIKELY;
        s_storage_ok = false;   // o outro slot deixa de ser um programa valido ate o fim
        s_ota.active = true;
        s_ota.p = o;
        s_ota.total = total;
        s_ota.got = 0;
        return 0;
    }
    case 17: {
        if (!s_ota.active || len < 6) return ota_fail();
        uint32_t off = le32(b + 1), n = (uint32_t)len - 5;
        if (off != s_ota.got || n > s_ota.total - s_ota.got) return ota_fail();
        if (esp_ota_write(s_ota.h, b + 5, n) != ESP_OK) return ota_fail();
        s_ota.got += n;
        return 0;
    }
    case 18: {
        if (!s_ota.active || s_ota.got != s_ota.total) return ota_fail();
        s_ota.active = false;
        if (esp_ota_end(s_ota.h) != ESP_OK) { storage_refresh(); return BLE_ATT_ERR_UNLIKELY; }   // imagem invalida: nada muda
        if (esp_ota_set_boot_partition(s_ota.p) != ESP_OK) { storage_refresh(); return BLE_ATT_ERR_UNLIKELY; }
        if (xTaskCreate(reboot_task, "rb", 2048, NULL, 5, NULL) != pdPASS) { rst_store(0); esp_restart(); }
        return 0;
    }
    case 19:
        ota_fail();
        storage_refresh();
        return 0;
    default:
        return BLE_ATT_ERR_UNLIKELY;
    }
}

static int chr_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    int which = (int)(intptr_t)arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        if (which != CH_STATUS) return BLE_ATT_ERR_UNLIKELY;
        char b[256];
        int n = status_text(b, sizeof b);
        return os_mbuf_append(ctxt->om, b, (uint16_t)n) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;

    static uint8_t buf[WRITE_MAX + 1];   // so a tarefa do NimBLE chama isto: um buffer estatico poupa a pilha dela
    uint16_t len = 0;
    if (OS_MBUF_PKTLEN(ctxt->om) > WRITE_MAX) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, WRITE_MAX, &len) != 0) return BLE_ATT_ERR_UNLIKELY;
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
        if (len > TEXT_MAX) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        for (uint16_t i = 0; i < len; i++) {   // UTF-8 passa; controles viram espaco (ui.c troca o que nao souber por '?')
            if (buf[i] < 0x20 || buf[i] == 0x7f) buf[i] = ' ';
        }
        xSemaphoreTake(s_mx, portMAX_DELAY);
        strlcpy(s_text, (const char *)buf, sizeof s_text);
        xSemaphoreGive(s_mx);
        redraw();
        return 0;
    }
    case CH_CARD: {
        int slot;
        static ui_card_t card;
        if (!ui_parse_card((char *)buf, &slot, &card)) return BLE_ATT_ERR_UNLIKELY;
        xSemaphoreTake(s_mx, portMAX_DELAY);
        s_cards[slot] = card;
        xSemaphoreGive(s_mx);
        redraw();
        return 0;
    }
    case CH_INFO: {
        static ui_notif_t n;
        static ui_music_t m;
        static ui_weather_t w;
        char k = ui_parse_info((char *)buf, &n, &m, &w);
        if (!k) return BLE_ATT_ERR_UNLIKELY;
        if (k == 'n' && !(s_telas & TELA_NOTIF)) return 0;   // notificacoes desligadas: ignora
        xSemaphoreTake(s_mx, portMAX_DELAY);
        if (k == 'n') s_notif = n;
        else if (k == 'm') s_music = m;
        else s_weather = w;
        xSemaphoreGive(s_mx);
        if (k == 'n') s_notif_until = esp_timer_get_time() + NOTIF_US;
        redraw();
        return 0;
    }
    case CH_CMD:
        return handle_cmd((char *)buf, conn);
    case CH_ANIM:
        return anim_write(buf, len);
    case CH_OTA:
        return ota_write(buf, len);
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
            { .uuid = &UUID_CARD.u,   .access_cb = chr_access, .arg = (void *)(intptr_t)CH_CARD,   .flags = WFLAGS },
            { .uuid = &UUID_ANIM.u,   .access_cb = chr_access, .arg = (void *)(intptr_t)CH_ANIM,   .flags = WFLAGS },
            { .uuid = &UUID_OTA.u,    .access_cb = chr_access, .arg = (void *)(intptr_t)CH_OTA,    .flags = WFLAGS },
            { .uuid = &UUID_INFO.u,   .access_cb = chr_access, .arg = (void *)(intptr_t)CH_INFO,   .flags = WFLAGS },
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
        xSemaphoreTake(s_mx, portMAX_DELAY);
        memset(&s_music, 0, sizeof s_music);   // sem o PC nao ha como saber o que toca
        xSemaphoreGive(s_mx);
        s_notif_until = 0;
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
    s_anim_mx = xSemaphoreCreateMutex();
    if (!s_mx || !s_anim_mx) return;   // sem memoria: o periodo de teste volta ao de fabrica

    // configuracao salva (brilho, tempo por tela, telas ligadas, animacao escolhida)
    char sel[8] = "m1";
    if (s_nvs_ok) {
        uint8_t v;
        if (nvs_get_u8(s_nh, "bright", &v) == ESP_OK && v >= 5 && v <= 100) s_bright = v;
        if (nvs_get_u8(s_nh, "rot", &v) == ESP_OK && v >= 3 && v <= 60) s_rot = v;
        if (nvs_get_u8(s_nh, "telas", &v) == ESP_OK && v <= TELA_TODAS) s_telas = v;
        size_t n = sizeof sel;
        if (nvs_get_str(s_nh, "anim", sel, &n) != ESP_OK) strlcpy(sel, "m1", sizeof sel);
    }
    s_data = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "spiffs");
    storage_refresh();
    if (!anim_select(sel)) anim_select("m1");
    if (xTaskCreate(screen_task, "screen", 4096, NULL, 2, &s_scr_task) != pdPASS) s_scr_task = NULL;
    ble_start();
}
