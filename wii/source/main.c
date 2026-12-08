/*
 * WiiGuitar Link - lado do Wii
 *
 * Le a guitarra (Guitar Hero) conectada no Wiimote e envia o estado
 * por UDP para o PC. O PC "se apresenta" mandando um pacote "WGHI"
 * para a porta 4242 do Wii; a partir dai o Wii envia o estado para
 * o endereco de onde veio esse pacote.
 *
 * Pacote (big-endian, 18 bytes):
 *   0  char[4] "WGTR"
 *   4  u8      versao (1)
 *   5  u8      jogador (0-3)
 *   6  u16     botoes (ver BIT_*)
 *   8  u8      whammy 0-255
 *   9  u8      flags (bit0 = guitarra conectada)
 *  10  s16     pitch (graus)
 *  12  s16     roll  (graus)
 *  14  u32     sequencia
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

#define IOS_O_NONBLOCK 0x04

#define PORT          4242   /* Wii escuta aqui */
#define PC_PORT       4243   /* PC escuta aqui */
#define HEARTBEAT_MS  50     /* reenvia o estado mesmo sem mudancas */
#define PC_TIMEOUT_MS 5000   /* sem "WGHI" por esse tempo = PC desconectado */

enum {
	BIT_GREEN = 0, BIT_RED, BIT_YELLOW, BIT_BLUE, BIT_ORANGE,
	BIT_STRUM_UP, BIT_STRUM_DOWN, BIT_PLUS, BIT_MINUS,
	BIT_JOY_UP, BIT_JOY_DOWN, BIT_JOY_LEFT, BIT_JOY_RIGHT,
	BIT_WM_A, BIT_WM_B, BIT_WM_1
};

typedef struct {
	u16 buttons;
	u8 whammy;
	u8 flags;
	s16 pitch, roll;
} pad_state;

static void *xfb = NULL;
static GXRModeObj *rmode = NULL;
static volatile bool running = true;
static s32 last_send_ret = 0;

static void on_reset(u32 irq, void *ctx) { running = false; }
static void on_power(void) { running = false; }
static void on_wpad_power(s32 chan) { running = false; }

static u64 now_ms(void) { return ticks_to_millisecs(gettime()); }

static void video_init(void)
{
	VIDEO_Init();
	rmode = VIDEO_GetPreferredMode(NULL);
	xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
	console_init(xfb, 20, 20, rmode->fbWidth, rmode->xfbHeight,
	             rmode->fbWidth * VI_DISPLAY_PIX_SZ);
	VIDEO_Configure(rmode);
	VIDEO_SetNextFramebuffer(xfb);
	VIDEO_SetBlack(false);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	if (rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
}

static void read_pad(int chan, pad_state *st)
{
	memset(st, 0, sizeof(*st));
	u32 held = WPAD_ButtonsHeld(chan);
	WPADData *wd = WPAD_Data(chan);

	if (held & WPAD_BUTTON_A) st->buttons |= 1 << BIT_WM_A;
	if (held & WPAD_BUTTON_B) st->buttons |= 1 << BIT_WM_B;
	if (held & WPAD_BUTTON_1) st->buttons |= 1 << BIT_WM_1;

	st->pitch = (s16)wd->orient.pitch;
	st->roll  = (s16)wd->orient.roll;

	if (wd->exp.type != WPAD_EXP_GUITARHERO3) return;
	st->flags |= 1;

	if (held & WPAD_GUITAR_HERO_3_BUTTON_GREEN)      st->buttons |= 1 << BIT_GREEN;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_RED)        st->buttons |= 1 << BIT_RED;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_YELLOW)     st->buttons |= 1 << BIT_YELLOW;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_BLUE)       st->buttons |= 1 << BIT_BLUE;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_ORANGE)     st->buttons |= 1 << BIT_ORANGE;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_STRUM_UP)   st->buttons |= 1 << BIT_STRUM_UP;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_STRUM_DOWN) st->buttons |= 1 << BIT_STRUM_DOWN;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_PLUS)       st->buttons |= 1 << BIT_PLUS;
	if (held & WPAD_GUITAR_HERO_3_BUTTON_MINUS)      st->buttons |= 1 << BIT_MINUS;

	float w = wd->exp.gh3.whammy_bar;
	if (w < 0) w = 0;
	if (w > 1) w = 1;
	st->whammy = (u8)(w * 255.0f);

	/* analogico: angulo 0 = cima, 90 = direita, 180 = baixo, 270 = esquerda */
	const struct joystick_t *js = &wd->exp.gh3.js;
	if (js->mag > 0.5f) {
		float a = js->ang;
		if (a >= 315 || a < 45)       st->buttons |= 1 << BIT_JOY_UP;
		else if (a < 135)             st->buttons |= 1 << BIT_JOY_RIGHT;
		else if (a < 225)             st->buttons |= 1 << BIT_JOY_DOWN;
		else                          st->buttons |= 1 << BIT_JOY_LEFT;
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

static void draw_status(const char *ip, bool pc_ok, const char *pc_ip,
                        const bool *present, const pad_state *st)
{
	static const char *names[5] = { "VERDE", "VERM.", "AMAR.", "AZUL ", "LARAN" };
	printf("\x1b[2;0H");
	printf("  WiiGuitar Link\n\n");
	printf("  IP do Wii: %-15s  porta UDP %d\n\n", ip, PORT);
	if (pc_ok) printf("  PC conectado: %-15s  (envio: %d)        \n\n", pc_ip, (int)last_send_ret);
	else       printf("  Aguardando o PC... (digite o IP acima no app do PC)\n\n");

	for (int c = 0; c < 4; c++) {
		printf("  Jogador %d: ", c + 1);
		if (!present[c]) { printf("(sem Wiimote)                                        \n"); continue; }
		if (!(st[c].flags & 1)) { printf("Wiimote sem guitarra                                 \n"); continue; }
		for (int b = 0; b < 5; b++)
			printf("%s ", (st[c].buttons & (1 << b)) ? names[b] : "  .  ");
		printf("%s %s W%3d  \n",
		       (st[c].buttons & (1 << BIT_STRUM_UP)) ? "^" : " ",
		       (st[c].buttons & (1 << BIT_STRUM_DOWN)) ? "v" : " ",
		       st[c].whammy);
	}
	printf("\n  Aperte HOME para sair.\n");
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

	char ip[16] = {0};
	if (if_config(ip, NULL, NULL, true, 20) < 0) {
		printf("\n  Falha ao conectar na internet.\n");
		printf("  Configure a conexao em Configuracoes do Wii > Internet.\n");
		printf("  Aperte HOME para sair.\n");
		while (running) {
			WPAD_ScanPads();
			if (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) break;
			VIDEO_WaitVSync();
		}
		return 0;
	}

	s32 sock = net_socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
	struct sockaddr_in local;
	memset(&local, 0, sizeof(local));
	local.sin_len = sizeof(local);
	local.sin_family = AF_INET;
	local.sin_port = htons(PORT);
	local.sin_addr.s_addr = htonl(INADDR_ANY);
	if (sock < 0 || net_bind(sock, (struct sockaddr *)&local, sizeof(local)) < 0) {
		printf("\n  Erro ao abrir a porta %d.\n", PORT);
		sleep(5);
		return 0;
	}
	/* O IOS usa 0x04 para "nao bloquear" (o O_NONBLOCK do newlib e outro valor) */
	s32 fl = net_fcntl(sock, F_GETFL, 0);
	net_fcntl(sock, F_SETFL, (fl < 0 ? 0 : fl) | IOS_O_NONBLOCK);

	struct sockaddr_in pc;
	bool pc_ok = false;
	u64 last_hello = 0;
	char pc_ip[16] = "";

	pad_state st[4], last_sent[4];
	bool present[4] = { false };
	u64 last_send[4] = { 0 };
	u32 seq = 0;
	u64 last_draw = 0;
	memset(last_sent, 0xFF, sizeof(last_sent));

	printf("\x1b[2J");
	memset(st, 0, sizeof(st));
	draw_status(ip, pc_ok, pc_ip, present, st);

	while (running) {
		/* 1) PC mandou "WGHI"? (pode haver varios na fila) */
		for (;;) {
			/* socket nao-bloqueante: sem pacote, recvfrom retorna erro (EAGAIN) */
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

		/* 2) Le os controles e envia */
		WPAD_ScanPads();
		for (int c = 0; c < 4; c++) {
			u32 type;
			present[c] = WPAD_Probe(c, &type) == WPAD_ERR_NONE;
			if (!present[c]) continue;
			if (WPAD_ButtonsDown(c) & WPAD_BUTTON_HOME) running = false;

			read_pad(c, &st[c]);
			bool changed = memcmp(&st[c], &last_sent[c], sizeof(pad_state)) != 0;
			if (pc_ok && (changed || t - last_send[c] >= HEARTBEAT_MS)) {
				u8 pkt[18];
				int len = build_packet(pkt, c, &st[c], seq++);
				last_send_ret = net_sendto(sock, pkt, len, 0, (struct sockaddr *)&pc, 8);
				last_sent[c] = st[c];
				last_send[c] = t;
			}
		}

		/* 3) Tela (no maximo ~10x por segundo, imprimir e lento) */
		if (t - last_draw >= 100) {
			draw_status(ip, pc_ok, pc_ip, present, st);
			last_draw = t;
		}

		usleep(1000);
	}

	net_close(sock);
	return 0;
}
