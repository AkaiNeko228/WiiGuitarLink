#include "ui.h"
#include <stdio.h>
#include <string.h>
#include <math.h>

extern const unsigned char font8x16[4096];

/* ---------------------------------------------------------------- cores */
#define C_BG_TOP   0x17142A
#define C_BG_BOT   0x09080F
#define C_PANEL    0x1D1A2C
#define C_PANEL_HI 0x2A2640
#define C_TEXT     0xF2F0FF
#define C_DIM      0x8C88A6
#define C_FAINT    0x4A4662
#define C_OK       0x2FBF71
#define C_WAIT     0xE0A526
#define C_BAD      0xE5484D
#define C_ACCENT   0x9B6BFF

static const uint32_t LANE[5]     = { 0x2ECC55, 0xE8413C, 0xF5D02E, 0x2F8BF0, 0xF58A23 };
static const uint32_t LANE_DIM[5] = { 0x123D1F, 0x451716, 0x4A3F10, 0x12304F, 0x4A2B0C };
static const char *LANE_NAME[5]   = { "VERDE", "VERM.", "AMAR.", "AZUL", "LARAN." };

/* ------------------------------------------------------------ primitivas */
static uint32_t *FB;

static inline void px(int x, int y, uint32_t c)
{
	if ((unsigned)x < UI_W && (unsigned)y < UI_H_PX) FB[y * UI_W + x] = c;
}

static inline uint32_t mix(uint32_t a, uint32_t b, int t /*0-256*/)
{
	int r = ((a >> 16) & 255) + ((((int)(b >> 16) & 255) - (int)((a >> 16) & 255)) * t >> 8);
	int g = ((a >> 8) & 255) + ((((int)(b >> 8) & 255) - (int)((a >> 8) & 255)) * t >> 8);
	int bl = (a & 255) + ((((int)b & 255) - (int)(a & 255)) * t >> 8);
	return (uint32_t)(r << 16 | g << 8 | bl);
}

static inline void bpx(int x, int y, uint32_t c, int a)
{
	if ((unsigned)x < UI_W && (unsigned)y < UI_H_PX)
		FB[y * UI_W + x] = mix(FB[y * UI_W + x], c, a);
}

static void rect(int x, int y, int w, int h, uint32_t c)
{
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++) px(i, j, c);
}

static void rrect(int x, int y, int w, int h, int r, uint32_t c)
{
	for (int j = 0; j < h; j++) {
		int inset = 0;
		int dy = j < r ? r - j - 1 : (j >= h - r ? j - (h - r) : -1);
		if (dy >= 0) {
			float dx = sqrtf((float)(r * r - dy * dy));
			inset = r - (int)(dx + 0.5f);
		}
		for (int i = x + inset; i < x + w - inset; i++) px(i, y + j, c);
	}
}

static void rrect_border(int x, int y, int w, int h, int r, int t, uint32_t c, uint32_t fill)
{
	rrect(x, y, w, h, r, c);
	rrect(x + t, y + t, w - 2 * t, h - 2 * t, r > t ? r - t : 0, fill);
}

static void circle(int cx, int cy, int r, uint32_t c)
{
	for (int j = -r; j <= r; j++)
		for (int i = -r; i <= r; i++)
			if (i * i + j * j <= r * r) px(cx + i, cy + j, c);
}

static void ring_a(int cx, int cy, int r0, int r1, uint32_t c, int a, bool upper)
{
	for (int j = -r1; j <= (upper ? 0 : r1); j++)
		for (int i = -r1; i <= r1; i++) {
			int d = i * i + j * j;
			if (d <= r1 * r1 && d >= r0 * r0) bpx(cx + i, cy + j, c, a);
		}
}

static void thick_line(float x0, float y0, float x1, float y1, int r, uint32_t c)
{
	float dx = x1 - x0, dy = y1 - y0;
	int n = (int)(sqrtf(dx * dx + dy * dy)) + 1;
	for (int k = 0; k <= n; k++)
		circle((int)(x0 + dx * k / n), (int)(y0 + dy * k / n), r, c);
}

static void tri(int cx, int cy, int s, bool up, uint32_t c)
{
	for (int j = 0; j < s; j++) {
		int half = up ? j : s - 1 - j;
		for (int i = -half; i <= half; i++) px(cx + i, cy - s / 2 + j, c);
	}
}

static int text(int x, int y, const char *s, int scale, uint32_t c)
{
	for (; *s; s++, x += 8 * scale) {
		const unsigned char *g = &font8x16[(unsigned char)*s * 16];
		for (int row = 0; row < 16; row++)
			for (int col = 0; col < 8; col++)
				if (g[row] & (0x80 >> col))
					for (int sy = 0; sy < scale; sy++)
						for (int sx = 0; sx < scale; sx++)
							px(x + col * scale + sx, y + row * scale + sy, c);
	}
	return x;
}

static int text_w(const char *s, int scale) { return (int)strlen(s) * 8 * scale; }

static void text_c(int cx, int y, const char *s, int scale, uint32_t c)
{
	text(cx - text_w(s, scale) / 2, y, s, scale, c);
}

static void text_r(int rx, int y, const char *s, int scale, uint32_t c)
{
	text(rx - text_w(s, scale), y, s, scale, c);
}

/* --------------------------------------------------- pista de notas */
#define HW_X      32
#define HW_Y      156
#define HW_W      360
#define HW_H      256
#define STRIKE_Y  (HW_Y + HW_H - 40)
#define SPEED     0.28f          /* px por ms */
#define MAXN      48

typedef struct { int lane; uint32_t start, end; bool open; } note_t;

static note_t notes[MAXN];
static int nnotes;
static uint16_t prev_buttons;
static uint32_t flash_at[5];
static bool feed_init;
#define NOTE_LIFE_MS 1500
#define STRUM_RING 128
static uint32_t strum_total;
static uint32_t strum_times[STRUM_RING];
static int strum_pos;

/* palhetadas por minuto (pelas dos ultimos 10 s) */
static int strums_per_min(uint32_t now)
{
	int n = 0;
	for (int i = 0; i < STRUM_RING; i++)
		if (strum_times[i] && now - strum_times[i] < 10000) n++;
	return n * 6;
}

static int lane_x(int l) { return HW_X + HW_W / 10 + l * (HW_W / 5); }

void ui_feed(const ui_state *st)
{
	uint32_t now = st->now_ms;
	uint16_t b = st->buttons;
	const uint16_t STRUM = (1 << UB_STRUM_UP) | (1 << UB_STRUM_DOWN);

	if (!feed_init) { feed_init = true; for (int l = 0; l < 5; l++) flash_at[l] = 0; }

	if ((b & STRUM) && !(prev_buttons & STRUM)) {
		strum_total++;
		strum_times[strum_pos] = now;
		strum_pos = (strum_pos + 1) % STRUM_RING;
		for (int l = 0; l < 5; l++) {
			if (!(b & (1 << l))) continue;
			for (int k = 0; k < nnotes; k++)
				if (notes[k].lane == l && notes[k].open) { notes[k].open = false; notes[k].end = now; }
			if (nnotes == MAXN) { memmove(notes, notes + 1, sizeof(note_t) * (MAXN - 1)); nnotes--; }
			notes[nnotes++] = (note_t){ l, now, now, true };
			flash_at[l] = now;
		}
	}
	for (int k = 0; k < nnotes; k++)
		if (notes[k].open && !(b & (1 << notes[k].lane))) { notes[k].open = false; notes[k].end = now; }

	/* remove notas que ja sairam da tela em todos os temas */
	int w = 0;
	for (int k = 0; k < nnotes; k++) {
		uint32_t tail = notes[k].open ? now : notes[k].end;
		if (now - tail < NOTE_LIFE_MS) notes[w++] = notes[k];
	}
	nnotes = w;
	prev_buttons = b;
}

static void draw_highway(const ui_state *st)
{
	uint32_t now = st->now_ms;
	rrect(HW_X, HW_Y, HW_W, HW_H, 14, 0x100E1A);

	/* divisorias e linhas de batida que sobem */
	for (int l = 1; l < 5; l++) rect(HW_X + l * HW_W / 5 - 1, HW_Y + 10, 2, HW_H - 20, 0x1C1930);
	for (int k = 0; k < 6; k++) {
		int y = STRIKE_Y - (int)(fmodf(now * SPEED + k * 48.0f, 288.0f));
		if (y > HW_Y + 8 && y < STRIKE_Y) rect(HW_X + 10, y, HW_W - 20, 1, 0x1F1C33);
	}

	/* notas tocadas (sobem a partir da linha de batida) */
	for (int k = 0; k < nnotes; k++) {
		const note_t *n = &notes[k];
		int cx = lane_x(n->lane);
		float head_y = STRIKE_Y - (now - n->start) * SPEED;
		float tail_y = STRIKE_Y - (now - (n->open ? now : n->end)) * SPEED;
		int top = (int)head_y, bot = (int)tail_y;
		if (bot - top > 4 && bot > HW_Y + 16) {
			int t0 = top < HW_Y + 6 ? HW_Y + 6 : top;
			rect(cx - 7, t0, 14, bot - t0, mix(LANE[n->lane], 0x000000, 70));
		}
		if (head_y > HW_Y + 14) {
			rrect(cx - 24, (int)head_y - 10, 48, 20, 10, LANE[n->lane]);
			rrect(cx - 18, (int)head_y - 6, 36, 6, 3, mix(LANE[n->lane], 0xFFFFFF, 120));
		}
	}

	/* trastes na linha de batida */
	rect(HW_X + 8, STRIKE_Y - 1, HW_W - 16, 2, 0x3A3556);
	for (int l = 0; l < 5; l++) {
		int cx = lane_x(l);
		bool on = st->buttons & (1 << l);
		circle(cx, STRIKE_Y, 27, on ? mix(LANE[l], 0xFFFFFF, 60) : LANE[l]);
		circle(cx, STRIKE_Y, 22, on ? LANE[l] : 0x0E0C16);
		if (on) circle(cx - 6, STRIKE_Y - 7, 6, mix(LANE[l], 0xFFFFFF, 150));
		else circle(cx, STRIKE_Y, 10, LANE_DIM[l]);

		uint32_t age = now - flash_at[l];
		if (flash_at[l] && age < 220) {
			int r = 28 + (int)(age * 0.12f);
			ring_a(cx, STRIKE_Y, r, r + 4, LANE[l], 256 - (int)(age * 256 / 220), false);
		}
		text_c(cx, STRIKE_Y + 32, LANE_NAME[l], 1, on ? C_TEXT : C_FAINT);
	}
}

/* ------------------------------------------------------ painel lateral */
#define RP_X 412
#define RP_W 196

static void label(int x, int y, const char *s) { text(x, y, s, 1, C_DIM); }

static void draw_strum(const ui_state *st)
{
	label(RP_X, HW_Y, "PALHETA");
	bool up = st->buttons & (1 << UB_STRUM_UP), dn = st->buttons & (1 << UB_STRUM_DOWN);
	int w = (RP_W - 10) / 2;
	rrect(RP_X, HW_Y + 20, w, 40, 10, up ? C_ACCENT : C_PANEL);
	tri(RP_X + w / 2, HW_Y + 40, 18, true, up ? C_TEXT : C_FAINT);
	rrect(RP_X + w + 10, HW_Y + 20, w, 40, 10, dn ? C_ACCENT : C_PANEL);
	tri(RP_X + w + 10 + w / 2, HW_Y + 40, 18, false, dn ? C_TEXT : C_FAINT);
}

static void draw_whammy(const ui_state *st)
{
	char buf[16];
	label(RP_X, HW_Y + 74, "WHAMMY");
	snprintf(buf, sizeof(buf), "%d%%", st->whammy * 100 / 255);
	text_r(RP_X + RP_W, HW_Y + 74, buf, 1, C_TEXT);
	rrect(RP_X, HW_Y + 94, RP_W, 16, 8, C_PANEL);
	int fw = st->whammy * RP_W / 255;
	if (fw > 16) rrect(RP_X, HW_Y + 94, fw, 16, 8, C_ACCENT);
}

static void draw_tilt(const ui_state *st)
{
	char buf[24];
	int cx = RP_X + RP_W / 2, cy = HW_Y + 202, r = 50;
	rrect(RP_X, HW_Y + 120, RP_W, 92, 12, C_PANEL);
	const ui_calib *cb = &st->calib;
	bool use_roll = cb->has && cb->axis_roll;
	int v = use_roll ? st->roll : st->pitch;
	label(RP_X + 10, HW_Y + 128, use_roll ? "INCLINACAO (roll)" : "INCLINACAO");
	snprintf(buf, sizeof(buf), "%d\xF8", v);
	text_r(RP_X + RP_W - 10, HW_Y + 128, buf, 1, C_TEXT);

	ring_a(cx, cy, r - 6, r, C_PANEL_HI, 256, true);
	/* faixa "levantada": a partir do limite calibrado */
	int a0 = 45, a1 = 90;
	if (cb->has) {
		int up = use_roll ? cb->up_roll : cb->up_pitch, rest = use_roll ? cb->rest_roll : cb->rest_pitch;
		if (up >= rest) { a0 = cb->threshold; a1 = 90; } else { a0 = -90; a1 = cb->threshold; }
	}
	for (int a = a0 < -90 ? -90 : a0; a <= (a1 > 90 ? 90 : a1); a++) {
		float rad = (90 - a) * 3.14159f / 180.0f;
		for (int rr = r - 6; rr <= r; rr++)
			px(cx + (int)(cosf(rad) * rr), cy - (int)(sinf(rad) * rr), mix(C_ACCENT, C_PANEL, 90));
	}
	int p = v < -90 ? -90 : (v > 90 ? 90 : v);
	float rad = (90 - p) * 3.14159f / 180.0f;  /* -90 = esquerda, 0 = cima, 90 = direita */
	uint32_t nc = st->tilt_on ? C_ACCENT : C_TEXT;
	thick_line((float)cx, (float)cy, cx + cosf(rad) * (r - 12), cy - sinf(rad) * (r - 12), 2, nc);
	circle(cx, cy, 6, nc);
}

static void draw_pills(const ui_state *st)
{
	int y = HW_Y + 222, w = (RP_W - 10) / 2;
	bool mi = st->buttons & (1 << UB_MINUS), pl = st->buttons & (1 << UB_PLUS);
	rrect(RP_X, y, w, 30, 15, mi ? C_ACCENT : C_PANEL);
	text_c(RP_X + w / 2, y + 7, "- SELECT", 1, mi ? C_TEXT : C_DIM);
	rrect(RP_X + w + 10, y, w, 30, 15, pl ? C_ACCENT : C_PANEL);
	text_c(RP_X + w + 10 + w / 2, y + 7, "+ START", 1, pl ? C_TEXT : C_DIM);
}

/* ---------------------------------------------------------- cabecalho */
static void battery_icon(int x, int y, int pct)
{
	rrect_border(x, y, 26, 16, 3, 2, C_DIM, C_PANEL);
	rect(x + 26, y + 5, 3, 6, C_DIM);
	if (pct < 0) { text(x + 9, y, "?", 1, C_DIM); return; }
	uint32_t c = pct > 50 ? C_OK : (pct > 20 ? C_WAIT : C_BAD);
	int w = pct * 18 / 100;
	if (w < 2) w = 2;
	rect(x + 4, y + 4, w, 8, c);
}

static void draw_header(const ui_state *st)
{
	char buf[48];
	text(32, 24, "WIIGUITAR LINK", 2, C_TEXT);
	text(34, 60, "guitarra do Wii -> PC   v" APP_VERSION, 1, C_DIM);

	uint32_t pc = st->pc_ok ? (st->send_ret > 0 ? C_OK : C_BAD) : C_WAIT;
	const char *ps = st->pc_ok ? (st->send_ret > 0 ? "PC CONECTADO" : "ERRO NO ENVIO") : "AGUARDANDO PC";
	int pw = text_w(ps, 1) + 40;
	rrect(608 - pw, 24, pw, 28, 14, mix(pc, C_BG_TOP, 150));
	circle(608 - pw + 16, 38, 5, pc);
	text(608 - pw + 28, 30, ps, 1, C_TEXT);

	snprintf(buf, sizeof(buf), "Wii %s : 4242", st->wii_ip);
	text_r(608, 60, buf, 1, C_DIM);
	if (st->pc_ok) {
		snprintf(buf, sizeof(buf), "PC %s", st->pc_ip);
		text_r(608, 78, buf, 1, C_DIM);
	}

	/* cartoes dos jogadores */
	int cw = (576 - 3 * 8) / 4;
	for (int i = 0; i < 4; i++) {
		const ui_player *p = &st->players[i];
		int x = 32 + i * (cw + 8), y = 100;
		if (i == st->sel && p->present)
			rrect_border(x, y, cw, 40, 10, 2, C_ACCENT, C_PANEL_HI);
		else
			rrect(x, y, cw, 40, 10, C_PANEL);
		snprintf(buf, sizeof(buf), "P%d", i + 1);
		text(x + 10, y + 12, buf, 1, p->present ? C_TEXT : C_FAINT);
		const char *s = !p->present ? "--" : (p->guitar ? "guitarra" : "wiimote");
		text(x + 32, y + 12, s, 1, !p->present ? C_FAINT : (p->guitar ? C_TEXT : C_DIM));
		if (p->present) battery_icon(x + cw - 37, y + 12, p->battery);
	}
}

static void draw_footer(const ui_state *st)
{
	char buf[96];
	snprintf(buf, sizeof(buf), "HOME sair  1+2 calibrar  2 tema  pacotes %lu  envio %d  %s",
	         (unsigned long)st->packets, st->send_ret,
	         !st->calib.has ? "sem calib." : (st->calib.save_result < 0 ? "calib. nao salva" : "calib. ok"));
	text(32, 440, buf, 1, C_FAINT);
}

/* ---------------------------------------------------------- calibragem */
static void value_box(int x, int y, int w, const char *name, int v)
{
	char buf[16];
	rrect(x, y, w, 62, 12, C_PANEL);
	text(x + 12, y + 8, name, 1, C_DIM);
	snprintf(buf, sizeof(buf), "%d\xF8", v);
	text(x + 12, y + 26, buf, 2, C_TEXT);
}

static void draw_calib(const ui_state *st)
{
	const ui_calib *c = &st->calib;
	char buf[96];
	int x0 = HW_X, w = 576, y0 = HW_Y;
	rrect(x0, y0, w, HW_H, 14, 0x100E1A);

	text(x0 + 20, y0 + 16, "CALIBRAGEM", 2, C_TEXT);
	for (int i = 0; i < 4; i++) {
		uint32_t col = i < c->step ? C_OK : (i == c->step ? C_ACCENT : C_PANEL_HI);
		circle(x0 + w - 104 + i * 26, y0 + 32, 8, col);
	}

	static const char *head[] = { "Guitarra na posicao normal", "Levante o braco da guitarra",
	                              "Solte o whammy", "Whammy ate o fundo", "Calibragem pronta!" };
	static const char *sub[]  = { "segure como voce toca e confirme",
	                              "como para ativar o Star Power, e confirme",
	                              "deixe a alavanca parada e confirme",
	                              "segure a alavanca no fundo e confirme",
	                              "confira os valores e salve" };
	text(x0 + 20, y0 + 64, head[c->step], 2, c->step == CAL_DONE ? C_OK : C_TEXT);
	text(x0 + 20, y0 + 100, sub[c->step], 1, C_DIM);

	int y = y0 + 128;
	if (c->step <= CAL_UP) {
		value_box(x0 + 20, y, 170, "PITCH (agora)", st->pitch);
		value_box(x0 + 200, y, 170, "ROLL (agora)", st->roll);
		if (c->step == CAL_UP) {
			text(x0 + 392, y + 8, "PARADO (gravado)", 1, C_DIM);
			snprintf(buf, sizeof(buf), "pitch %d  roll %d", c->rest_pitch, c->rest_roll);
			text(x0 + 392, y + 32, buf, 1, C_TEXT);
		}
	} else if (c->step <= CAL_WMAX) {
		snprintf(buf, sizeof(buf), "WHAMMY (agora): %d", c->whammy_raw);
		text(x0 + 20, y, buf, 1, C_DIM);
		rrect(x0 + 20, y + 22, w - 40, 22, 11, C_PANEL);
		int fw = c->whammy_raw * (w - 40) / 255;
		if (fw > 22) rrect(x0 + 20, y + 22, fw, 22, 11, C_ACCENT);
		if (c->step == CAL_WMAX) {
			int mx = x0 + 20 + c->wmin * (w - 40) / 255;
			rect(mx - 1, y + 16, 3, 34, C_WAIT);
			snprintf(buf, sizeof(buf), "solto = %d", c->wmin);
			text(mx + 6, y + 52, buf, 1, C_WAIT);
		}
	} else {
		int up = c->axis_roll ? c->up_roll : c->up_pitch;
		int rest = c->axis_roll ? c->rest_roll : c->rest_pitch;
		snprintf(buf, sizeof(buf), "Inclinacao: eixo %s, parado %d\xF8, levantado %d\xF8",
		         c->axis_roll ? "roll" : "pitch", rest, up);
		text(x0 + 20, y, buf, 1, C_TEXT);
		snprintf(buf, sizeof(buf), "Star Power quando passar de %d\xF8", c->threshold);
		text(x0 + 20, y + 20, buf, 1, C_ACCENT);
		snprintf(buf, sizeof(buf), "Whammy: solto %d, no fundo %d", c->wmin, c->wmax);
		text(x0 + 20, y + 48, buf, 1, C_TEXT);
		if (c->small_tilt)
			text(x0 + 20, y + 76, "Aviso: a inclinacao mudou pouco. Volte e levante mais.", 1, C_WAIT);
		if (c->wmax - c->wmin < 30)
			text(x0 + 20, y + 94, "Aviso: o whammy mudou pouco. Volte e aperte ate o fundo.", 1, C_WAIT);
	}

	int hy = y0 + HW_H - 32;
	rrect(x0 + 20, hy, 14, 14, 3, LANE[0]);
	text(x0 + 40, hy - 1, c->step == CAL_DONE ? "VERDE/A: salvar" : "VERDE/A: confirmar", 1, C_TEXT);
	rrect(x0 + 230, hy, 14, 14, 3, LANE[1]);
	text(x0 + 250, hy - 1, "VERMELHO/B: voltar", 1, C_TEXT);
	text(x0 + 440, hy - 1, "1+2: sair", 1, C_DIM);
}

#include "ui_themes.inc"

/* --------------------------------------------------------- atualizacao */
static void draw_update(const ui_state *st)
{
	const ui_update *u = &st->update;
	char buf[64];
	/* escurece o fundo */
	for (int i = 0; i < UI_W * UI_H_PX; i++) FB[i] = mix(FB[i], 0x000000, 170);

	int x = 100, y = 130, w = 440, h = 220;
	uint32_t edge = u->state == UPD_ERROR ? C_BAD : (u->state == UPD_DONE ? C_OK : C_ACCENT);
	rrect_border(x, y, w, h, 16, 2, edge, C_PANEL);
	text_c(320, y + 24, "ATUALIZACAO", 2, C_TEXT);

	snprintf(buf, sizeof(buf), "versao atual: %s", APP_VERSION);
	text_c(320, y + 70, buf, 1, C_DIM);
	snprintf(buf, sizeof(buf), "nova versao: %s  (%lu KB)", u->version, (unsigned long)(u->size + 1023) / 1024);
	text_c(320, y + 90, buf, 1, C_TEXT);

	switch (u->state) {
	case UPD_OFFER:
		text_c(320, y + 130, "O PC quer instalar essa versao no SD.", 1, C_DIM);
		rrect(x + 60, y + 160, 150, 34, 17, mix(C_OK, C_PANEL, 140));
		text_c(x + 135, y + 169, "A / verde: sim", 1, C_TEXT);
		rrect(x + w - 210, y + 160, 150, 34, 17, mix(C_BAD, C_PANEL, 140));
		text_c(x + w - 135, y + 169, "B / vermelho: nao", 1, C_TEXT);
		break;
	case UPD_DOWNLOADING:
		text_c(320, y + 130, "Recebendo... nao desligue o Wii", 1, C_WAIT);
		rrect(x + 40, y + 160, w - 80, 20, 10, C_PANEL_HI);
		if (u->progress > 0)
			rrect(x + 40, y + 160, (w - 80) * u->progress / 100, 20, 10, C_ACCENT);
		snprintf(buf, sizeof(buf), "%d%%", u->progress);
		text_c(320, y + 188, buf, 1, C_DIM);
		break;
	case UPD_DONE:
		text_c(320, y + 130, "Instalado! A versao anterior ficou em boot.bak.", 1, C_OK);
		text_c(320, y + 160, u->msg[0] ? u->msg : "Voltando ao Homebrew Channel...", 1, C_DIM);
		break;
	case UPD_ERROR:
		text_c(320, y + 130, u->msg, 1, C_BAD);
		text_c(320, y + 160, "Nada foi alterado no SD. Aperte B para fechar.", 1, C_DIM);
		break;
	}
}

static void draw_classic(const ui_state *st)
{
	for (int y = 0; y < UI_H_PX; y++) {
		uint32_t c = mix(C_BG_TOP, C_BG_BOT, y * 256 / UI_H_PX);
		for (int x = 0; x < UI_W; x++) FB[y * UI_W + x] = c;
	}
	draw_header(st);

	const ui_player *p = &st->players[st->sel];
	if (st->calib.active) {
		draw_calib(st);
	} else if (!p->present || !p->guitar) {
		rrect(HW_X, HW_Y, 576, HW_H, 14, 0x100E1A);
		text_c(320, HW_Y + 100, !p->present ? "Conecte um Wiimote" : "Encaixe a guitarra no Wiimote", 2, C_DIM);
		text_c(320, HW_Y + 140, "(qualquer jogador com guitarra aparece aqui)", 1, C_FAINT);
	} else {
		draw_highway(st);
		draw_strum(st);
		draw_whammy(st);
		draw_tilt(st);
		draw_pills(st);
	}
	draw_footer(st);
}

const char *ui_theme_name(int theme)
{
	static const char *names[THEME_COUNT] = { "CLASSICO", "PALCO", "PAINEL", "SOFA", "RETRO", "CANAL" };
	return theme >= 0 && theme < THEME_COUNT ? names[theme] : "?";
}

void ui_draw(uint32_t *fb, const ui_state *st)
{
	FB = fb;
	/* a calibragem usa sempre a tela classica */
	int theme = st->calib.active ? THEME_CLASSIC : st->theme;
	switch (theme) {
	case THEME_PALCO:  draw_palco(st); break;
	case THEME_PAINEL: draw_painel(st); break;
	case THEME_SOFA:   draw_sofa(st); break;
	case THEME_RETRO:  draw_retro(st); break;
	case THEME_CANAL:  draw_canal(st); break;
	default:           draw_classic(st); break;
	}
	/* nome do tema logo depois de trocar */
	uint32_t age = st->now_ms - st->theme_changed_ms;
	if (st->theme_changed_ms && age < 1500 && !st->calib.active) {
		char buf[32];
		snprintf(buf, sizeof(buf), "TEMA: %s", ui_theme_name(theme));
		int w = text_w(buf, 2) + 40;
		rrect(320 - w / 2, 200, w, 52, 26, 0x000000);
		rrect_border(320 - w / 2, 200, w, 52, 26, 2, C_ACCENT, 0x15121F);
		text_c(320, 210, buf, 2, C_TEXT);
	}
	if (st->update.state != UPD_NONE) draw_update(st);
}
