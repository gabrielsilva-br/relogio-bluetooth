// Gera imagens (PPM) das telas usando o mesmo ui.c do firmware. Uso: tools/preview.sh
#include <stdio.h>
#include <string.h>
#include "../firmware/main/ui.h"
#include "../firmware/main/mascote.h"

static void shot(const ui_state_t *s, int screen, const char *path)
{
    static uint16_t buf[UI_W * 16];
    ui_build(s, screen);
    FILE *f = fopen(path, "wb");
    fprintf(f, "P6\n%d %d\n255\n", UI_W, UI_H);
    for (int y0 = 0; y0 < UI_H; y0 += 16) {
        ui_render(y0, 16, buf);
        for (int i = 0; i < UI_W * 16; i++) {
            uint16_t v = (uint16_t)((buf[i] << 8) | (buf[i] >> 8));
            unsigned char px[3] = { (unsigned char)((v >> 11) << 3), (unsigned char)(((v >> 5) & 0x3F) << 2), (unsigned char)((v & 0x1F) << 3) };
            fwrite(px, 1, 3, f);
        }
    }
    fclose(f);
}

int main(void)
{
    ui_state_t s;
    memset(&s, 0, sizeof s);
    s.bt = UI_BT_OK; s.kept = true; s.time_set = true;
    s.show_clock = s.show_cards = s.show_msg = s.show_anim = s.show_music = s.show_weather = true;
    for (int i = 0; i < N_MASCOTES; i++) {
        int nf = ui_anim_check(MASCOTES[i].dados, MASCOTES[i].tam);
        if (nf <= 0) { printf("mascote %s invalido\n", MASCOTES[i].nome); return 1; }
        static uint8_t ruim[4096];
        memcpy(ruim, MASCOTES[i].dados, MASCOTES[i].tam < sizeof ruim ? MASCOTES[i].tam : sizeof ruim);
        if (ui_anim_check(ruim, MASCOTES[i].tam - 3) != 0) { printf("corte nao detectado\n"); return 1; }
    }
    if (ui_crc32(0, (const uint8_t *)"123456789", 9) != 0xCBF43926u) { printf("crc errado\n"); return 1; }
    s.anim = MASCOTES[1].dados; s.anim_len = MASCOTES[1].tam; s.anim_frame = 2;
    s.hour = 10; s.min = 42; s.wday = 3; s.mday = 9; s.mon = 11; s.year = 2026;
    ui_card_t *c = &s.cards[0];
    strcpy(c->title, "Notebook");
    c->nrows = 3;
    strcpy(c->rows[0].label, "CPU"); strcpy(c->rows[0].value, "23%"); c->rows[0].pct = 23;
    strcpy(c->rows[1].label, "Mem\xc3\xb3ria"); strcpy(c->rows[1].value, "8,1 / 16 GB"); c->rows[1].pct = 74;
    strcpy(c->rows[2].label, "Disco C:"); strcpy(c->rows[2].value, "91%"); c->rows[2].pct = 91;
    c = &s.cards[1];
    strcpy(c->title, "Vendas de hoje");
    c->nrows = 4;
    strcpy(c->rows[0].label, "Pedidos"); strcpy(c->rows[0].value, "37"); c->rows[0].pct = -1;
    strcpy(c->rows[1].label, "Faturamento"); strcpy(c->rows[1].value, "R$ 18.420"); c->rows[1].pct = -1;
    strcpy(c->rows[2].label, "Meta do dia"); strcpy(c->rows[2].value, "62%"); c->rows[2].pct = 62;
    strcpy(c->rows[3].label, "Ticket m\xc3\xa9" "dio"); strcpy(c->rows[3].value, "R$ 497,84"); c->rows[3].pct = -1;
    strcpy(s.text, "Reuni\xc3\xa3o com a equipe \xc3\xa0s 14h na sala 3. Levar o relat\xc3\xb3rio de vendas.");
    {   // informacoes do PC: formato e limites
        char b[200];
        strcpy(b, "w|Curitiba|23|17|28|1|64|Parcialmente nublado");
        if (ui_parse_info(b, &s.notif, &s.music, &s.weather) != 'w' || s.weather.temp != 23 || s.weather.icon != 1) { printf("clima\n"); return 1; }
        strcpy(b, "m|1|83|225|Garota de Ipanema (ao vivo no Rio de Janeiro)|Tom Jobim e Vinicius de Moraes");
        if (ui_parse_info(b, &s.notif, &s.music, &s.weather) != 'm' || s.music.dur != 225) { printf("musica\n"); return 1; }
        strcpy(b, "n|Microsoft Teams|Ana Souza|Oi Gabriel, consegue revisar o relat\xc3\xb3rio de vendas antes da reuni\xc3\xa3o das 14h? Precisamos fechar os n\xc3\xbameros hoje.");
        if (ui_parse_info(b, &s.notif, &s.music, &s.weather) != 'n') { printf("notificacao\n"); return 1; }
        const char *ruins[] = { "w|X|200|1|1|1|1|a", "w|X|1|1|1|9|1|a", "m|2|1|1|t|a", "n|a", "x|1", "m|1|1|1|t|a|extra", "" };
        for (int i = 0; i < 7; i++) {
            ui_notif_t n; ui_music_t m; ui_weather_t w;
            strcpy(b, ruins[i]);
            if (ui_parse_info(b, &n, &m, &w) != 0) { printf("aceitou errado: %s\n", ruins[i]); return 1; }
        }
    }
    shot(&s, 0, "shot_relogio.ppm");
    shot(&s, 1, "shot_clima.ppm");
    shot(&s, 2, "shot_musica.ppm");
    shot(&s, 3, "shot_animacao.ppm");
    shot(&s, 4, "shot_cartao1.ppm");
    shot(&s, 5, "shot_cartao2.ppm");
    shot(&s, 6, "shot_mensagem.ppm");
    s.notif_on = true;
    shot(&s, 0, "shot_notificacao.ppm");
    s.notif_on = false;
    for (int i = 0; i < UI_WX_N; i++) {
        char nome[32];
        s.weather.icon = (uint8_t)i;
        snprintf(nome, sizeof nome, "shot_icone%d.ppm", i);
        shot(&s, 1, nome);
    }
    s.weather.icon = 1;
    s.music.playing = false;
    shot(&s, 2, "shot_musica_pausa.ppm");
    s.music.playing = true;
    strcpy(s.text, "Um texto bem mais comprido para testar a quebra em letra pequena quando nao cabe em quatro linhas grandes de vinte e quatro pixels.");
    shot(&s, 6, "shot_mensagem_longa.ppm");
    s.passkey_on = true; s.passkey = 48213;
    shot(&s, 0, "shot_parear.ppm");
    s.passkey_on = false; s.time_set = false; s.kept = false; s.trial_min = 9; s.bt = UI_BT_IDLE;
    memset(s.cards, 0, sizeof s.cards); s.text[0] = 0;
    shot(&s, 0, "shot_sem_hora.ppm");
    return 0;
}
