/* Previa da interface no PC: simula alguns segundos tocando e salva quadros PPM.
 * Compilar (MSVC):  cl /O2 /I..\source preview.c ..\source\ui.c ..\source\font8x16.c
 * Uso: preview.exe pasta_de_saida
 */
#include <stdio.h>
#include <string.h>
#include "ui.h"

static uint32_t fb[UI_W * UI_H_PX];

static void save(const char *dir, const char *name)
{
	char path[512];
	snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
	FILE *f = fopen(path, "wb");
	fprintf(f, "P6\n%d %d\n255\n", UI_W, UI_H_PX);
	for (int i = 0; i < UI_W * UI_H_PX; i++) {
		unsigned char p[3] = { (unsigned char)(fb[i] >> 16), (unsigned char)(fb[i] >> 8), (unsigned char)fb[i] };
		fwrite(p, 1, 3, f);
	}
	fclose(f);
	printf("salvo %s\n", path);
}

#define G (1 << UB_GREEN)
#define R (1 << UB_RED)
#define Y (1 << UB_YELLOW)
#define B (1 << UB_BLUE)
#define O (1 << UB_ORANGE)
#define SD (1 << UB_STRUM_DOWN)
#define SU (1 << UB_STRUM_UP)

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : ".";
	ui_state st;
	memset(&st, 0, sizeof(st));
	strcpy(st.wii_ip, "192.168.0.50");
	strcpy(st.pc_ip, "192.168.0.10");
	st.pc_ok = true;
	st.send_ret = 18;
	st.players[0] = (ui_player){ true, true, 72 };
	st.players[1] = (ui_player){ true, false, 18 };
	st.sel = 0;

	/* roteiro: (inicio ms, botoes) */
	struct { int t; uint16_t b; } script[] = {
		{ 0, 0 }, { 100, G }, { 150, G | SD }, { 220, G }, { 400, 0 },
		{ 450, R }, { 480, R | SD }, { 540, R }, { 600, 0 },
		{ 650, G | Y }, { 680, G | Y | SU }, { 740, G | Y }, { 1100, 0 },
		{ 1150, B }, { 1180, B | SD }, { 1240, 0 },
		{ 1300, O }, { 1320, O | SU }, { 1380, O }, { 1700, O },
		{ 1750, R | B }, { 1770, R | B | SD }, { 1830, R | B },
		{ 9999, 0 }
	};

	int k = 0;
	for (int t = 0; t <= 1900; t += 10) {
		while (script[k + 1].t <= t) k++;
		st.now_ms = 10000 + t;
		st.buttons = script[k].b;
		st.whammy = t > 1500 ? 180 : 40;
		st.pitch = t > 1500 ? 58 : -10;
		st.packets = t * 3;
		ui_feed(&st);
		if (t == 1840) {
			ui_draw(fb, &st);
			save(dir, "tocando");
			/* os 4 temas (botao 2 do Wiimote), com estatisticas da rede vindas do PC */
			static const uint16_t hist[NET_HIST] = { 0, 0, 4, 0, 12, 0, 0, 31, 6, 0, 0, 2 };
			static const char *names[THEME_COUNT] = { "", "tema_palco", "tema_painel", "tema_sofa", "tema_retro", "tema_canal" };
			st.net_ok = true;
			st.net_received = 4518; st.net_lost = 37; st.net_recovered = 5;
			memcpy(st.net_hist, hist, sizeof(hist));
			st.net_hist_n = NET_HIST;
			st.net_rtt_ms = 14;
			st.net_drops = 2; st.net_longest_ms = 15400; st.net_last_err = -116;
			st.tilt_on = true;
			for (int th = 1; th < THEME_COUNT; th++) {
				st.theme = th;
				ui_draw(fb, &st);
				save(dir, names[th]);
			}
			st.theme_changed_ms = st.now_ms - 300;   /* aviso "TEMA: ..." */
			ui_draw(fb, &st);
			save(dir, "tema_aviso");
			st.theme = THEME_CLASSIC; st.tilt_on = false; st.net_ok = false; st.theme_changed_ms = 0;
		}
	}

	/* aguardando PC, sem guitarra */
	memset(&st, 0, sizeof(st));
	strcpy(st.wii_ip, "192.168.0.50");
	st.players[0] = (ui_player){ true, false, 95 };
	st.send_ret = 0;
	st.now_ms = 50000;
	ui_feed(&st);
	ui_draw(fb, &st);
	save(dir, "aguardando");

	/* calibragem: passo "levante" e resumo */
	memset(&st, 0, sizeof(st));
	strcpy(st.wii_ip, "192.168.0.50");
	strcpy(st.pc_ip, "192.168.0.10");
	st.pc_ok = true; st.send_ret = 18;
	st.players[0] = (ui_player){ true, true, 72 };
	st.pitch = 52; st.roll = 31;
	st.calib.active = true;
	st.calib.step = CAL_UP;
	st.calib.rest_pitch = -9; st.calib.rest_roll = 30;
	st.now_ms = 60000;
	ui_draw(fb, &st);
	save(dir, "calib_levante");

	st.calib.step = CAL_WMAX;
	st.calib.wmin = 38; st.calib.whammy_raw = 231;
	ui_draw(fb, &st);
	save(dir, "calib_whammy");

	st.calib.step = CAL_DONE;
	st.calib.up_pitch = 55; st.calib.up_roll = 28;
	st.calib.wmax = 236; st.calib.threshold = 23;
	ui_draw(fb, &st);
	save(dir, "calib_pronto");

	/* tela normal ja calibrada, inclinada */
	st.calib.active = false; st.calib.has = true; st.calib.save_result = 1;
	st.tilt_on = true; st.whammy = 0;
	ui_draw(fb, &st);
	save(dir, "calibrado_inclinado");

	/* atualizacao pela rede */
	st.tilt_on = false;
	st.update.state = UPD_OFFER;
	strcpy(st.update.version, "1.1.2");
	st.update.size = 513000;
	ui_draw(fb, &st);
	save(dir, "atualizacao_oferta");

	st.update.state = UPD_DOWNLOADING;
	st.update.progress = 62;
	ui_draw(fb, &st);
	save(dir, "atualizacao_baixando");

	st.update.state = UPD_ERROR;
	strcpy(st.update.msg, "Arquivo corrompido (CRC nao bate)");
	ui_draw(fb, &st);
	save(dir, "atualizacao_erro");
	return 0;
}
