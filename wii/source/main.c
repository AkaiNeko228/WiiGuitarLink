/*
 * WiiGuitar Link - lado do Wii
 *
 * Le a guitarra (Guitar Hero) conectada no Wiimote e envia o estado
 * por UDP para o PC. O PC "se apresenta" mandando "WGHI" para a porta
 * 4242 do Wii; o Wii responde para o IP do PC na porta 4243.
 *
 * Pacote (big-endian, 20 bytes):
 *   0  char[4] "WGTR"
 *   4  u8      versao (2)
 *   5  u8      jogador (0-3)
 *   6  u16     botoes (ver UB_* em ui.h)
 *   8  u8      whammy 0-255
 *   9  u8      flags (bit0 = guitarra conectada, bit1 = inclinada (Star Power),
 *                     bit2 = calibrado: bit1 e o whammy ja vem calibrados)
 *  10  s16     pitch (graus)
 *  12  s16     roll  (graus)
 *  14  u32     sequencia
 *  18  u8      contador de palhetadas (o PC recupera palhetadas cujo pacote se perdeu)
 *  19  u8      trastes na ultima palhetada (bits 0-4), bit7 = palheta para cima
 *
 * Confiabilidade: palheta e trastes passam por um filtro anti-repique e a
 * guitarra que "pisca" no conector por menos de 200 ms mantem o estado
 * (logic.c); cada mudanca e enviada 3 vezes (mesma sequencia) e o estado e
 * reenviado a cada 25 ms.
 *
 * Atualizacao pela rede: o PC oferece um boot.dol novo ("WGUO", ver logic.h); se
 * o jogador aceitar, o Wii baixa por TCP (porta 4244), confere CRC e cabecalho,
 * grava boot.new, confere de novo, guarda o atual em boot.bak e troca.
 *
 * Estrutura: uma thread le os controles e cuida da rede a cada 1 ms;
 * a thread principal so desenha a interface (ui.c) a 60 quadros/s.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <gccore.h>
#include <network.h>
#include <wiiuse/wpad.h>
#include <ogc/lwp_watchdog.h>
#include <fat.h>
#include "ui.h"
#include "logic.h"

#define IOS_O_NONBLOCK 0x04   /* "nao bloquear" no IOS (o O_NONBLOCK do newlib e outro valor) */

#define PORT          4242   /* Wii escuta aqui */
#define PC_PORT       4243   /* PC escuta aqui */
#define HEARTBEAT_MS  25     /* reenvia o estado mesmo sem mudancas */
#define REPEATS       2      /* copias extras de cada mudanca (Wi-Fi perde pacotes) */
#define REPEAT_MS     4      /* intervalo entre as copias */
#define PC_TIMEOUT_MS 5000   /* sem "WGHI" por esse tempo = PC desconectado */
#define BATTERY_MS    10000  /* pede o status (bateria) do Wiimote */
#define RUMBLE_MS     150    /* vibrada quando o PC conecta */

/* calibragem em uso */
static calib_t cal = { false, false, 45, 1, 0, 255 };
static ui_calib ucal;          /* estado da tela de calibragem */
static int cal_chan = -1;
static char calib_path[160] = "sd:/apps/wiiguitarlink/calib.txt";
static int theme = THEME_CLASSIC, theme_saved = THEME_CLASSIC;
static u32 theme_changed_ms = 0;
static bool sd_ok = false;

static void *xfb[2];
static GXRModeObj *rmode;
static volatile bool running = true;

static s32 sock = -1;
static char wii_ip[16];

/* estado compartilhado entre a thread de entrada e a de desenho */
static mutex_t lock;
static ui_state shared;
static u16 latched;          /* botoes vistos desde o ultimo quadro (nao perde palhetadas rapidas) */

static void on_reset(u32 irq, void *ctx) { running = false; }
static void on_power(void) { running = false; }
static void on_wpad_power(s32 chan) { running = false; }

static u64 now_ms(void) { return ticks_to_millisecs(gettime()); }

/* ------------------------------------------------------------------ video */
static void video_init(void)
{
	VIDEO_Init();
	rmode = VIDEO_GetPreferredMode(NULL);
	for (int i = 0; i < 2; i++)
		xfb[i] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
	console_init(xfb[0], 20, 20, rmode->fbWidth, rmode->xfbHeight,
	             rmode->fbWidth * VI_DISPLAY_PIX_SZ);
	VIDEO_Configure(rmode);
	VIDEO_SetNextFramebuffer(xfb[0]);
	VIDEO_SetBlack(false);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	if (rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
}

/* RGB 640x480 -> YUY2 no framebuffer da TV (centralizado verticalmente) */
static void blit(const u32 *rgb, void *dst)
{
	u32 *out = (u32 *)dst;
	int fw = rmode->fbWidth / 2;                 /* u32 por linha (2 pixels) */
	int h = rmode->xfbHeight;
	int oy = (h - UI_H_PX) / 2;
	if (oy < 0) oy = 0;
	int ox = (rmode->fbWidth - UI_W) / 4;
	if (ox < 0) ox = 0;

	const u32 black = (16 << 24) | (128 << 16) | (16 << 8) | 128;
	for (int y = 0; y < h; y++) {
		u32 *row = out + y * fw;
		int sy = y - oy;
		if (sy < 0 || sy >= UI_H_PX) {
			for (int x = 0; x < fw; x++) row[x] = black;
			continue;
		}
		const u32 *src = rgb + sy * UI_W;
		for (int x = 0; x < fw; x++) {
			int sx = (x - ox) * 2;
			if (sx < 0 || sx >= UI_W) { row[x] = black; continue; }
			u32 p0 = src[sx], p1 = src[sx + 1];
			int r0 = (p0 >> 16) & 255, g0 = (p0 >> 8) & 255, b0 = p0 & 255;
			int r1 = (p1 >> 16) & 255, g1 = (p1 >> 8) & 255, b1 = p1 & 255;
			int y0 = 16 + ((66 * r0 + 129 * g0 + 25 * b0 + 128) >> 8);
			int y1 = 16 + ((66 * r1 + 129 * g1 + 25 * b1 + 128) >> 8);
			int r = (r0 + r1) >> 1, g = (g0 + g1) >> 1, b = (b0 + b1) >> 1;
			int cb = 128 + ((-38 * r - 74 * g + 112 * b + 128) >> 8);
			int cr = 128 + ((112 * r - 94 * g - 18 * b + 128) >> 8);
			row[x] = (y0 << 24) | (cb << 16) | (y1 << 8) | cr;
		}
	}
}

/* ------------------------------------------------------------- controles */
static void read_pad(int chan, pad_state *st)
{
	memset(st, 0, sizeof(*st));
	u32 held = WPAD_ButtonsHeld(chan);
	WPADData *wd = WPAD_Data(chan);

	if (held & WPAD_BUTTON_A) st->buttons |= 1 << UB_WM_A;
	if (held & WPAD_BUTTON_B) st->buttons |= 1 << UB_WM_B;
	if (held & WPAD_BUTTON_1) st->buttons |= 1 << UB_WM_1;

	st->pitch = (s16)wd->orient.pitch;
	st->roll  = (s16)wd->orient.roll;

	if (wd->exp.type != WPAD_EXP_GUITARHERO3) return;
	st->flags |= 1;

	if (held & WPAD_GUITAR_HERO_3_BUTTON_GREEN)      st->buttons |= 1 << UB_GREEN;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_RED)        st->buttons |= 1 << UB_RED;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_YELLOW)     st->buttons |= 1 << UB_YELLOW;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_BLUE)       st->buttons |= 1 << UB_BLUE;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_ORANGE)     st->buttons |= 1 << UB_ORANGE;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_STRUM_UP)   st->buttons |= 1 << UB_STRUM_UP;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_STRUM_DOWN) st->buttons |= 1 << UB_STRUM_DOWN;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_PLUS)       st->buttons |= 1 << UB_PLUS;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_MINUS)      st->buttons |= 1 << UB_MINUS;

	float w = wd->exp.gh3.whammy_bar;
	if (w < 0) w = 0;
	if (w > 1) w = 1;
	st->whammy_raw = (u8)(w * 255.0f);

	/* analogico em 8 direcoes (diagonais ligam dois bits):
	 * angulo 0 = cima, 90 = direita, 180 = baixo, 270 = esquerda */
	const struct joystick_t *js = &wd->exp.gh3.js;
	if (js->mag > 0.5f) {
		float a = js->ang;
		if (a >= 292.5f || a < 67.5f)    st->buttons |= 1 << UB_JOY_UP;
		if (a >= 22.5f && a < 157.5f)    st->buttons |= 1 << UB_JOY_RIGHT;
		if (a >= 112.5f && a < 247.5f)   st->buttons |= 1 << UB_JOY_DOWN;
		if (a >= 202.5f && a < 337.5f)   st->buttons |= 1 << UB_JOY_LEFT;
	}
}

/* ------------------------------------------------------------ calibragem */
static void calib_compute(void)
{
	tilt_result r = calib_tilt(ucal.rest_pitch, ucal.rest_roll, ucal.up_pitch, ucal.up_roll);
	ucal.axis_roll = r.axis_roll;
	ucal.threshold = r.threshold;
	ucal.small_tilt = r.small_tilt;
	if (ucal.wmax < ucal.wmin) { int t = ucal.wmax; ucal.wmax = ucal.wmin; ucal.wmin = t; }
}

static void calib_apply_from_ui(void)
{
	tilt_result r = calib_tilt(ucal.rest_pitch, ucal.rest_roll, ucal.up_pitch, ucal.up_roll);
	cal.has = true;
	cal.axis_roll = ucal.axis_roll;
	cal.threshold = ucal.threshold;
	cal.sign = r.sign;
	cal.wmin = ucal.wmin;
	cal.wmax = ucal.wmax;
	ucal.has = true;
}

static int calib_save(void)
{
	if (!sd_ok) return -1;
	FILE *f = fopen(calib_path, "w");
	if (!f) return -1;
	fprintf(f, "axis=%s\nrest_pitch=%d\nrest_roll=%d\nup_pitch=%d\nup_roll=%d\nthreshold=%d\nwmin=%d\nwmax=%d\n",
	        ucal.axis_roll ? "roll" : "pitch", ucal.rest_pitch, ucal.rest_roll,
	        ucal.up_pitch, ucal.up_roll, ucal.threshold, ucal.wmin, ucal.wmax);
	int ok = fclose(f) == 0;
	return ok ? 1 : -1;
}

static void calib_load(void)
{
	if (!sd_ok) return;
	FILE *f = fopen(calib_path, "r");
	if (!f) return;
	char line[64], axis[16] = "pitch";
	int n = 0;
	while (fgets(line, sizeof(line), f)) {
		n += sscanf(line, "axis=%15s", axis);
		n += sscanf(line, "rest_pitch=%d", &ucal.rest_pitch);
		n += sscanf(line, "rest_roll=%d", &ucal.rest_roll);
		n += sscanf(line, "up_pitch=%d", &ucal.up_pitch);
		n += sscanf(line, "up_roll=%d", &ucal.up_roll);
		n += sscanf(line, "threshold=%d", &ucal.threshold);
		n += sscanf(line, "wmin=%d", &ucal.wmin);
		n += sscanf(line, "wmax=%d", &ucal.wmax);
	}
	fclose(f);
	if (n < 8) return;
	ucal.axis_roll = strcmp(axis, "roll") == 0;
	calib_apply_from_ui();
	ucal.save_result = 1;
}

/* tema da tela: settings.txt na pasta do app (so grava ao sair, se mudou) */
static void settings_path(char *out, int len)
{
	strncpy(out, calib_path, len - 1);
	out[len - 1] = 0;
	char *slash = strrchr(out, '/');
	if (slash && (int)(slash - out) + 14 < len) strcpy(slash + 1, "settings.txt");
}

static void settings_load(void)
{
	if (!sd_ok) return;
	char path[176], line[64];
	settings_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (!f) return;
	int v;
	while (fgets(line, sizeof(line), f))
		if (sscanf(line, "theme=%d", &v) == 1 && v >= 0 && v < THEME_COUNT) theme = theme_saved = v;
	fclose(f);
}

static void settings_save(void)
{
	if (!sd_ok || theme == theme_saved) return;
	char path[176];
	settings_path(path, sizeof(path));
	FILE *f = fopen(path, "w");
	if (!f) return;
	fprintf(f, "theme=%d\n", theme);
	if (fclose(f) == 0) theme_saved = theme;
}

/* estatisticas da rede que o PC manda: "WGST" + recebidos, perdidos, recuperados (u32) */
static u32 net_prev_recv, net_prev_lost;
static bool net_have_prev;
static u64 net_last_ms;

static u32 rd32(const u8 *b) { return ((u32)b[0] << 24) | ((u32)b[1] << 16) | ((u32)b[2] << 8) | b[3]; }

static void net_stats_packet(const u8 *b, int n, u64 t)
{
	u32 recv = rd32(b + 4), lost = rd32(b + 8), rec = rd32(b + 12);
	int rtt = n >= 20 ? (int)rd32(b + 16) : -1;
	if (rtt > 9999) rtt = 9999;
	LWP_MutexLock(lock);
	if (net_have_prev && recv >= net_prev_recv && lost >= net_prev_lost) {
		u32 dr = recv - net_prev_recv, dl = lost - net_prev_lost;
		u16 pm = (dr + dl) ? (u16)(dl * 1000 / (dr + dl)) : 0;
		if (shared.net_hist_n == NET_HIST) {
			memmove(shared.net_hist, shared.net_hist + 1, sizeof(u16) * (NET_HIST - 1));
			shared.net_hist_n--;
		}
		shared.net_hist[shared.net_hist_n++] = pm;
	} else if (net_have_prev) {
		shared.net_hist_n = 0;          /* receptor reiniciou */
	}
	net_prev_recv = recv;
	net_prev_lost = lost;
	net_have_prev = true;
	shared.net_received = recv;
	shared.net_lost = lost;
	shared.net_recovered = rec;
	shared.net_rtt_ms = rtt;
	shared.net_ok = true;
	net_last_ms = t;
	LWP_MutexUnlock(lock);
}

/* trata os botoes na tela de calibragem (canal que abriu) */
static void calib_input(int c, const pad_state *st)
{
	u32 down = WPAD_ButtonsDown(c);
	bool ok = down & (WPAD_GUITAR_HERO_3_BUTTON_GREEN | WPAD_BUTTON_A);
	bool back = down & (WPAD_GUITAR_HERO_3_BUTTON_RED | WPAD_BUTTON_B);
	ucal.whammy_raw = st->whammy_raw;

	if (back) {
		if (ucal.step == 0) ucal.active = false;
		else ucal.step--;
		return;
	}
	if (!ok) return;
	switch (ucal.step) {
	case CAL_REST: ucal.rest_pitch = st->pitch; ucal.rest_roll = st->roll; ucal.step++; break;
	case CAL_UP:   ucal.up_pitch = st->pitch;   ucal.up_roll = st->roll;   ucal.step++; break;
	case CAL_WMIN: ucal.wmin = st->whammy_raw; ucal.step++; break;
	case CAL_WMAX: ucal.wmax = st->whammy_raw; calib_compute(); ucal.step++; break;
	case CAL_DONE:
		calib_apply_from_ui();
		ucal.save_result = calib_save();
		ucal.active = false;
		break;
	}
}

static int battery_pct(int chan)
{
	int lvl = WPAD_BatteryLevel(chan);   /* bruto: ~200 = pilhas novas */
	int pct = lvl * 100 / 200;
	return pct > 100 ? 100 : pct;
}

/* ------------------------------------------------- atualizacao pela rede */
static ui_update upd;                 /* protegido por lock */
static upd_offer offer;
static struct in_addr offer_from;
static bool declined = false;
static u32 declined_crc = 0;
static volatile u64 upd_done_at = 0;
static lwp_t upd_th;
static bool upd_started = false;

static int upd_state(void)
{
	LWP_MutexLock(lock);
	int st = upd.state;
	LWP_MutexUnlock(lock);
	return st;
}

static void upd_set(int state, int progress, const char *msg)
{
	LWP_MutexLock(lock);
	upd.state = state;
	upd.progress = progress;
	if (msg) {
		strncpy(upd.msg, msg, sizeof(upd.msg) - 1);
		upd.msg[sizeof(upd.msg) - 1] = 0;
	}
	LWP_MutexUnlock(lock);
}

/* avisa o PC (porta 4243) do resultado */
static void upd_notify(const char *what, const char *msg)
{
	u8 b[52];
	int n = 4;
	memcpy(b, what, 4);
	if (msg) {
		int l = strlen(msg);
		if (l > 47) l = 47;
		memcpy(b + 4, msg, l);
		n += l;
	}
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_len = 8;
	a.sin_family = AF_INET;
	a.sin_port = htons(PC_PORT);
	a.sin_addr = offer_from;
	net_sendto(sock, b, n, 0, (struct sockaddr *)&a, 8);
}

/* caminho de um arquivo na pasta do app (a mesma do calib.txt) */
static void app_file(char *out, int len, const char *name)
{
	strncpy(out, calib_path, len - 1);
	out[len - 1] = 0;
	char *slash = strrchr(out, '/');
	if (slash && (int)(slash - out) + 1 + (int)strlen(name) < len) strcpy(slash + 1, name);
}

static void *upd_fail(const char *msg, u8 *buf, s32 s)
{
	if (s >= 0) net_close(s);
	free(buf);
	upd_set(UPD_ERROR, 0, msg);
	upd_notify("WGUE", msg);
	return NULL;
}

static bool file_crc_ok(const char *path, u32 size, u32 crc)
{
	FILE *f = fopen(path, "rb");
	if (!f) return false;
	static u8 chunk[16384];
	u32 c = 0, total = 0;
	size_t n;
	while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) {
		c = crc32_calc(c, chunk, n);
		total += n;
	}
	fclose(f);
	return total == size && c == crc;
}

static void *update_thread(void *arg)
{
	u32 size = offer.size;
	if (!sd_ok) return upd_fail("Cartao SD nao encontrado", NULL, -1);
	u8 *buf = malloc(size);
	if (!buf) return upd_fail("Sem memoria para a atualizacao", NULL, -1);

	s32 s = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
	if (s < 0) return upd_fail("Erro ao abrir a conexao", buf, -1);
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_len = 8;
	a.sin_family = AF_INET;
	a.sin_port = htons(UPD_PORT);
	a.sin_addr = offer_from;
	if (net_connect(s, (struct sockaddr *)&a, 8) < 0)
		return upd_fail("Nao conectou no PC (porta 4244)", buf, s);
	if (net_send(s, "WGUG", 4, 0) != 4)
		return upd_fail("Erro ao pedir o arquivo", buf, s);

	s32 fl = net_fcntl(s, F_GETFL, 0);
	net_fcntl(s, F_SETFL, (fl < 0 ? 0 : fl) | IOS_O_NONBLOCK);
	u32 got = 0;
	u64 last = now_ms();
	while (got < size && running) {
		u32 want = size - got > 16384 ? 16384 : size - got;
		s32 n = net_recv(s, buf + got, want, 0);
		if (n > 0) {
			got += n;
			last = now_ms();
			upd_set(UPD_DOWNLOADING, (int)((u64)got * 100 / size), NULL);
		} else if (n == 0) {
			break;                                  /* PC fechou */
		} else {
			if (now_ms() - last > 10000) break;     /* 10 s sem dados */
			usleep(2000);
		}
	}
	net_close(s);
	if (got != size) return upd_fail("A conexao caiu no meio", buf, -1);
	if (crc32_calc(0, buf, size) != offer.crc) return upd_fail("Arquivo corrompido (CRC nao bate)", buf, -1);
	if (!dol_looks_valid(buf, size)) return upd_fail("Isso nao parece um boot.dol", buf, -1);

	char p_new[176], p_dol[176], p_bak[176];
	app_file(p_new, sizeof(p_new), "boot.new");
	app_file(p_dol, sizeof(p_dol), "boot.dol");
	app_file(p_bak, sizeof(p_bak), "boot.bak");

	FILE *f = fopen(p_new, "wb");
	if (!f) return upd_fail("Nao consegui gravar no SD", buf, -1);
	size_t w = fwrite(buf, 1, size, f);
	int cerr = fclose(f);
	free(buf);
	if (w != size || cerr != 0) {
		remove(p_new);
		return upd_fail("Erro ao gravar no SD (cartao cheio?)", NULL, -1);
	}
	if (!file_crc_ok(p_new, size, offer.crc)) {
		remove(p_new);
		return upd_fail("O SD gravou errado (cartao com defeito?)", NULL, -1);
	}
	remove(p_bak);
	bool had_old = rename(p_dol, p_bak) == 0;
	if (rename(p_new, p_dol) != 0) {
		if (had_old) rename(p_bak, p_dol);
		remove(p_new);
		return upd_fail("Erro ao trocar o boot.dol", NULL, -1);
	}
	upd_notify("WGUK", NULL);
	upd_set(UPD_DONE, 100, "");
	upd_done_at = now_ms();
	return NULL;
}

/* ------------------------------------------------- thread: entrada + rede */
static void *input_thread(void *arg)
{
	struct sockaddr_in pc;
	bool pc_ok = false;
	u64 last_hello = 0, last_battery = 0;
	char pc_ip[16] = "";
	s32 send_ret = 0, shown_ret = 0, last_err = 0;
	u64 last_send_ok = 0;
	bool outage = false;            /* PC sumiu (sem WGST) e ainda nao voltou */
	u64 outage_start = 0;
	u32 drops = 0, longest = 0;
	u32 packets = 0, seq[4] = { 0 };   /* sequencia por jogador: o PC mede perdas */

	pad_state st[4], last_sent[4];
	pad_filter filt[4];
	bool present[4] = { false };
	u64 last_send[4] = { 0 };
	u8 last_pkt[4][PACKET_SIZE];
	int rep_left[4] = { 0 };
	u64 next_rep[4] = { 0 };
	u8 sent_count[4] = { 0 };
	memset(last_sent, 0xFF, sizeof(last_sent));
	memset(st, 0, sizeof(st));
	memset(filt, 0, sizeof(filt));
	bool combo_prev[4] = { false };
	bool two_prev[4] = { false }, two_spoiled[4] = { false };   /* botao 2 sozinho troca o tema */
	bool pc_was_ok = false;
	u64 rumble_until = 0;

	while (running) {
		/* 1) PC mandou "WGHI"? (socket nao-bloqueante) */
		for (;;) {
			u8 buf[32];
			struct sockaddr_in from;
			socklen_t fl = sizeof(from);
			s32 n = net_recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
			if (n <= 0) break;
			if ((n == 16 || n == 20) && memcmp(buf, "WGST", 4) == 0) {
				net_stats_packet(buf, n, now_ms());
				if (pc_ok && from.sin_addr.s_addr == pc.sin_addr.s_addr) last_hello = now_ms();
				continue;
			}
			if (n == 8 && memcmp(buf, "WGPI", 4) == 0) {   /* ping do PC: responde na hora */
				struct sockaddr_in to;
				memset(&to, 0, sizeof(to));
				to.sin_len = 8;
				to.sin_family = AF_INET;
				to.sin_port = htons(PC_PORT);
				to.sin_addr = from.sin_addr;
				u8 pong[8];
				memcpy(pong, "WGPO", 4);
				memcpy(pong + 4, buf + 4, 4);
				net_sendto(sock, pong, 8, 0, (struct sockaddr *)&to, 8);
				continue;
			}
			upd_offer o;
			bool is_offer = parse_offer(buf, n, &o);
			if ((n >= 4 && memcmp(buf, "WGHI", 4) == 0) || is_offer) {
				memset(&pc, 0, sizeof(pc));
				pc.sin_len = 8;   /* o IOS so aceita enderecos de 8 bytes */
				pc.sin_family = AF_INET;
				pc.sin_port = htons(PC_PORT);
				pc.sin_addr = from.sin_addr;
				pc_ok = true;
				last_hello = now_ms();
				strncpy(pc_ip, inet_ntoa(from.sin_addr), sizeof(pc_ip) - 1);
			}
			if (is_offer && upd_state() == UPD_NONE && !(declined && declined_crc == o.crc)) {
				offer = o;
				offer_from = from.sin_addr;
				LWP_MutexLock(lock);
				memset(&upd, 0, sizeof(upd));
				upd.state = UPD_OFFER;
				strcpy(upd.version, o.version);
				upd.size = o.size;
				LWP_MutexUnlock(lock);
			}
		}
		u64 t = now_ms();
		if (pc_ok && t - last_hello > PC_TIMEOUT_MS) pc_ok = false;

		/* PC acabou de conectar: vibra os Wiimotes rapidinho */
		if (pc_ok && !pc_was_ok) {
			rumble_until = t + RUMBLE_MS;
			for (int c = 0; c < 4; c++) if (present[c]) WPAD_Rumble(c, 1);
		}
		pc_was_ok = pc_ok;
		if (rumble_until && t >= rumble_until) {
			rumble_until = 0;
			for (int c = 0; c < 4; c++) WPAD_Rumble(c, 0);
		}

		/* 2) controles + envio */
		WPAD_ScanPads();

		/* tela de atualizacao: A/verde aceita, B/vermelho recusa ou fecha o erro */
		int ust = upd_state();
		if (ust == UPD_OFFER || ust == UPD_ERROR) {
			u32 down_all = 0;
			for (int c = 0; c < 4; c++) if (present[c]) down_all |= WPAD_ButtonsDown(c);
			bool yes = down_all & (WPAD_BUTTON_A | WPAD_GUITAR_HERO_3_BUTTON_GREEN);
			bool no = down_all & (WPAD_BUTTON_B | WPAD_GUITAR_HERO_3_BUTTON_RED);
			if (ust == UPD_OFFER && yes && !upd_started) {
				upd_set(UPD_DOWNLOADING, 0, NULL);
				upd_started = true;
				LWP_CreateThread(&upd_th, update_thread, NULL, NULL, 16 * 1024, 60);
			} else if (no) {
				if (ust == UPD_OFFER) {
					declined = true;
					declined_crc = offer.crc;
					upd_notify("WGUN", NULL);
				}
				if (upd_started) {            /* thread do erro ja terminou: libera para tentar de novo */
					LWP_JoinThread(upd_th, NULL);
					upd_started = false;
				}
				upd_set(UPD_NONE, 0, NULL);
			}
		}
		if (ust == UPD_DONE && t - upd_done_at > 3000) running = false;   /* volta ao Homebrew Channel */
		bool upd_busy = ust != UPD_NONE;
		bool ask_battery = t - last_battery >= BATTERY_MS;
		if (ask_battery) last_battery = t;

		for (int c = 0; c < 4; c++) {
			u32 type;
			present[c] = WPAD_Probe(c, &type) == WPAD_ERR_NONE;
			if (!present[c]) {
				memset(&filt[c], 0, sizeof(filt[c]));
				filt[c].strum_count = sent_count[c];   /* sem pular o contador quando voltar */
				rep_left[c] = 0;
				continue;
			}
			if (WPAD_ButtonsDown(c) & WPAD_BUTTON_HOME) running = false;
			if (ask_battery) WPAD_PadStatus(c);

			read_pad(c, &st[c]);
			u8 count_before = filt[c].strum_count;
			filter_apply(&filt[c], &st[c], (u32)t);
			if ((ucal.active && c == cal_chan) || upd_busy)
				filt[c].strum_count = count_before;   /* palhetadas na calibragem/atualizacao nao vao para o jogo */
			apply_calib(&cal, &st[c]);

			/* 1 + 2 juntos: abre/fecha a calibragem */
			u32 held = WPAD_ButtonsHeld(c);
			bool combo = (held & (WPAD_BUTTON_1 | WPAD_BUTTON_2)) == (WPAD_BUTTON_1 | WPAD_BUTTON_2);
			if (combo && !combo_prev[c] && !upd_busy) {
				if (ucal.active) ucal.active = false;
				else { ucal.active = true; ucal.step = CAL_REST; cal_chan = c; }
			} else if (ucal.active && c == cal_chan) {
				calib_input(c, &st[c]);
			}
			combo_prev[c] = combo;

			/* botao 2 sozinho (soltou sem ter apertado o 1 junto): proximo tema */
			bool two = held & WPAD_BUTTON_2;
			if (two && (held & WPAD_BUTTON_1)) two_spoiled[c] = true;
			if (!two && two_prev[c]) {
				if (!two_spoiled[c] && !ucal.active && !upd_busy) {
					theme = (theme + 1) % THEME_COUNT;
					theme_changed_ms = (u32)t;
				}
				two_spoiled[c] = false;
			}
			two_prev[c] = two;

			/* durante a calibragem esse jogador manda estado neutro (nao dispara nada no jogo) */
			pad_state out = st[c];
			if ((ucal.active && c == cal_chan) || upd_busy) { out.buttons = 0; out.whammy = 0; out.flags &= 1; }

			bool changed = memcmp(&out, &last_sent[c], sizeof(pad_state)) != 0
			            || filt[c].strum_count != sent_count[c];
			if (pc_ok && (changed || t - last_send[c] >= HEARTBEAT_MS)) {
				build_packet(last_pkt[c], c, &out, &filt[c], seq[c]);
				send_ret = net_sendto(sock, last_pkt[c], PACKET_SIZE, 0, (struct sockaddr *)&pc, 8);
				if (send_ret > 0) {
					last_send_ok = t;
					shown_ret = send_ret;
					packets++;
					seq[c]++;
					/* so considera enviado se deu certo: senao tenta de novo na proxima volta */
					last_sent[c] = out;
					sent_count[c] = filt[c].strum_count;
					last_send[c] = t;
					rep_left[c] = changed ? REPEATS : 0;
					next_rep[c] = t + REPEAT_MS;
				}
			} else if (pc_ok && rep_left[c] > 0 && t >= next_rep[c]) {
				/* copia da ultima mudanca (mesma sequencia: o PC ignora se ja recebeu) */
				if (net_sendto(sock, last_pkt[c], PACKET_SIZE, 0, (struct sockaddr *)&pc, 8) > 0) packets++;
				rep_left[c]--;
				next_rep[c] = t + REPEAT_MS;
			}
		}

		/* 3) publica para a tela: destaque = 1o jogador com guitarra */
		int sel = -1;
		for (int c = 0; c < 4 && sel < 0; c++) if (present[c] && (st[c].flags & 1)) sel = c;
		for (int c = 0; c < 4 && sel < 0; c++) if (present[c]) sel = c;
		if (sel < 0) sel = 0;

		LWP_MutexLock(lock);
		shared.pc_ok = pc_ok;
		strcpy(shared.pc_ip, pc_ip);
		if (pc_ok && send_ret <= 0 && t - last_send_ok > 1000) shown_ret = send_ret;
		if (send_ret < 0) last_err = send_ret;
		/* queda do Wi-Fi: o PC manda WGST a cada 0,5 s; 2 s sem nada e depois volta = uma queda */
		if (!outage && net_last_ms && t - net_last_ms > 2000) {
			outage = true;
			outage_start = net_last_ms;
		} else if (outage && t - net_last_ms < 1000) {
			outage = false;
			u32 dur = (u32)(net_last_ms - outage_start);
			if (dur < 120000) {            /* mais que isso: receptor fechado e aberto de novo */
				drops++;
				if (dur > longest) longest = dur;
			}
		}
		shared.net_drops = drops;
		shared.net_longest_ms = longest;
		shared.net_last_err = last_err;
		shared.send_ret = shown_ret;
		shared.packets = packets;
		for (int c = 0; c < 4; c++) {
			shared.players[c].present = present[c];
			shared.players[c].guitar = present[c] && (st[c].flags & 1);
			shared.players[c].battery = present[c] ? battery_pct(c) : -1;
		}
		shared.sel = sel;
		shared.buttons = present[sel] ? st[sel].buttons : 0;
		shared.whammy = present[sel] ? st[sel].whammy : 0;
		shared.pitch = present[sel] ? st[sel].pitch : 0;
		shared.roll = present[sel] ? st[sel].roll : 0;
		shared.tilt_on = present[sel] && (st[sel].flags & 2);
		shared.calib = ucal;
		shared.update = upd;
		shared.theme = theme;
		shared.theme_changed_ms = theme_changed_ms;
		if (shared.net_ok && t - net_last_ms > 3000) {   /* receptor fechou */
			shared.net_ok = false;
			shared.net_hist_n = 0;
			net_have_prev = false;
		}
		if (ucal.active && cal_chan >= 0) {   /* mostra os valores de quem esta calibrando */
			shared.pitch = st[cal_chan].pitch;
			shared.roll = st[cal_chan].roll;
		}
		if (!ucal.active) latched |= shared.buttons;
		else shared.buttons = 0;
		LWP_MutexUnlock(lock);

		usleep(1000);
	}
	return NULL;
}

/* ------------------------------------------------------------------- main */
static u32 rgb[UI_W * UI_H_PX] ATTRIBUTE_ALIGN(32);

static void wait_home(void)
{
	printf("  Aperte HOME para sair.\n");
	while (running) {
		WPAD_ScanPads();
		if (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) break;
		VIDEO_WaitVSync();
	}
}

int main(int argc, char **argv)
{
	video_init();
	WPAD_Init();
	WPAD_SetDataFormat(WPAD_CHAN_ALL, WPAD_FMT_BTNS_ACC);
	SYS_SetResetCallback(on_reset);
	SYS_SetPowerCallback(on_power);
	WPAD_SetPowerButtonCallback(on_wpad_power);

	/* SD: calibragem fica ao lado do boot.dol */
	sd_ok = fatInitDefault();
	if (argc > 0 && argv[0] && strncmp(argv[0], "sd:/", 4) == 0) {
		strncpy(calib_path, argv[0], sizeof(calib_path) - 16);
		char *slash = strrchr(calib_path, '/');
		if (slash) strcpy(slash + 1, "calib.txt");
	}
	memset(&ucal, 0, sizeof(ucal));
	calib_load();
	settings_load();

	printf("\x1b[2J\x1b[2;0H  WiiGuitar Link\n\n  Conectando na rede...\n");

	if (if_config(wii_ip, NULL, NULL, true, 20) < 0) {
		printf("\n  Falha ao conectar na internet.\n");
		printf("  Configure a conexao em Configuracoes do Wii > Internet.\n");
		wait_home();
		return 0;
	}

	sock = net_socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
	struct sockaddr_in local;
	memset(&local, 0, sizeof(local));
	local.sin_len = sizeof(local);
	local.sin_family = AF_INET;
	local.sin_port = htons(PORT);
	local.sin_addr.s_addr = htonl(INADDR_ANY);
	if (sock < 0 || net_bind(sock, (struct sockaddr *)&local, sizeof(local)) < 0) {
		printf("\n  Erro ao abrir a porta %d.\n", PORT);
		wait_home();
		return 0;
	}
	s32 fl = net_fcntl(sock, F_GETFL, 0);
	net_fcntl(sock, F_SETFL, (fl < 0 ? 0 : fl) | IOS_O_NONBLOCK);

	memset(&shared, 0, sizeof(shared));
	strcpy(shared.wii_ip, wii_ip);
	LWP_MutexInit(&lock, false);

	lwp_t th;
	LWP_CreateThread(&th, input_thread, NULL, NULL, 32 * 1024, 80);

	ui_state view;
	int cur = 1;
	while (running) {
		LWP_MutexLock(lock);
		view = shared;
		view.buttons |= latched;   /* palhetada que durou menos de 1 quadro ainda aparece */
		latched = 0;
		LWP_MutexUnlock(lock);

		view.now_ms = (uint32_t)now_ms();
		ui_feed(&view);
		ui_draw(rgb, &view);
		blit(rgb, xfb[cur]);
		VIDEO_SetNextFramebuffer(xfb[cur]);
		VIDEO_Flush();
		VIDEO_WaitVSync();
		cur ^= 1;
	}

	LWP_JoinThread(th, NULL);
	if (upd_started) LWP_JoinThread(upd_th, NULL);
	if (upd_state() != UPD_DONE) settings_save();
	net_close(sock);
	return 0;
}
