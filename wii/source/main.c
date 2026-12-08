/*
 * WiiGuitar Link - lado do Wii
 *
 * Le a guitarra (Guitar Hero) conectada no Wiimote e envia o estado
 * por UDP para o PC. O PC "se apresenta" mandando "WGHI" para a porta
 * 4242 do Wii; o Wii responde para o IP do PC na porta 4243.
 *
 * Pacote (big-endian, 18 bytes):
 *   0  char[4] "WGTR"
 *   4  u8      versao (1)
 *   5  u8      jogador (0-3)
 *   6  u16     botoes (ver UB_* em ui.h)
 *   8  u8      whammy 0-255
 *   9  u8      flags (bit0 = guitarra conectada)
 *  10  s16     pitch (graus)
 *  12  s16     roll  (graus)
 *  14  u32     sequencia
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
#include "ui.h"

#define IOS_O_NONBLOCK 0x04   /* "nao bloquear" no IOS (o O_NONBLOCK do newlib e outro valor) */

#define PORT          4242   /* Wii escuta aqui */
#define PC_PORT       4243   /* PC escuta aqui */
#define HEARTBEAT_MS  50     /* reenvia o estado mesmo sem mudancas */
#define PC_TIMEOUT_MS 5000   /* sem "WGHI" por esse tempo = PC desconectado */
#define BATTERY_MS    10000  /* pede o status (bateria) do Wiimote */

typedef struct {
	u16 buttons;
	u8 whammy;
	u8 flags;
	s16 pitch, roll;
} pad_state;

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
	st->whammy = (u8)(w * 255.0f);

	/* analogico: angulo 0 = cima, 90 = direita, 180 = baixo, 270 = esquerda */
	const struct joystick_t *js = &wd->exp.gh3.js;
	if (js->mag > 0.5f) {
		float a = js->ang;
		if (a >= 315 || a < 45)       st->buttons |= 1 << UB_JOY_UP;
		else if (a < 135)             st->buttons |= 1 << UB_JOY_RIGHT;
		else if (a < 225)             st->buttons |= 1 << UB_JOY_DOWN;
		else                          st->buttons |= 1 << UB_JOY_LEFT;
	}
}

static int build_packet(u8 *p, int player, const pad_state *st, u32 seq)
{
	memcpy(p, "WGTR", 4);
	p[4] = 1;
	p[5] = (u8)player;
	p[6] = st->buttons >> 8;  p[7] = st->buttons & 0xFF;
	p[8] = st->whammy;
	p[9] = st->flags;
	p[10] = (u16)st->pitch >> 8; p[11] = (u16)st->pitch & 0xFF;
	p[12] = (u16)st->roll >> 8;  p[13] = (u16)st->roll & 0xFF;
	p[14] = seq >> 24; p[15] = seq >> 16; p[16] = seq >> 8; p[17] = seq;
	return 18;
}

static int battery_pct(int chan)
{
	int lvl = WPAD_BatteryLevel(chan);   /* bruto: ~200 = pilhas novas */
	int pct = lvl * 100 / 200;
	return pct > 100 ? 100 : pct;
}

/* ------------------------------------------------- thread: entrada + rede */
static void *input_thread(void *arg)
{
	struct sockaddr_in pc;
	bool pc_ok = false;
	u64 last_hello = 0, last_battery = 0;
	char pc_ip[16] = "";
	s32 send_ret = 0;
	u32 packets = 0, seq = 0;

	pad_state st[4], last_sent[4];
	bool present[4] = { false };
	u64 last_send[4] = { 0 };
	memset(last_sent, 0xFF, sizeof(last_sent));
	memset(st, 0, sizeof(st));

	while (running) {
		/* 1) PC mandou "WGHI"? (socket nao-bloqueante) */
		for (;;) {
			u8 buf[32];
			struct sockaddr_in from;
			socklen_t fl = sizeof(from);
			s32 n = net_recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
			if (n <= 0) break;
			if (n >= 4 && memcmp(buf, "WGHI", 4) == 0) {
				memset(&pc, 0, sizeof(pc));
				pc.sin_len = 8;   /* o IOS so aceita enderecos de 8 bytes */
				pc.sin_family = AF_INET;
				pc.sin_port = htons(PC_PORT);
				pc.sin_addr = from.sin_addr;
				pc_ok = true;
				last_hello = now_ms();
				strncpy(pc_ip, inet_ntoa(from.sin_addr), sizeof(pc_ip) - 1);
			}
		}
		u64 t = now_ms();
		if (pc_ok && t - last_hello > PC_TIMEOUT_MS) pc_ok = false;

		/* 2) controles + envio */
		WPAD_ScanPads();
		bool ask_battery = t - last_battery >= BATTERY_MS;
		if (ask_battery) last_battery = t;

		for (int c = 0; c < 4; c++) {
			u32 type;
			present[c] = WPAD_Probe(c, &type) == WPAD_ERR_NONE;
			if (!present[c]) continue;
			if (WPAD_ButtonsDown(c) & WPAD_BUTTON_HOME) running = false;
			if (ask_battery) WPAD_PadStatus(c);

			read_pad(c, &st[c]);
			bool changed = memcmp(&st[c], &last_sent[c], sizeof(pad_state)) != 0;
			if (pc_ok && (changed || t - last_send[c] >= HEARTBEAT_MS)) {
				u8 pkt[18];
				int len = build_packet(pkt, c, &st[c], seq++);
				send_ret = net_sendto(sock, pkt, len, 0, (struct sockaddr *)&pc, 8);
				if (send_ret > 0) packets++;
				last_sent[c] = st[c];
				last_send[c] = t;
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
		shared.send_ret = send_ret;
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
		latched |= shared.buttons;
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
	net_close(sock);
	return 0;
}
