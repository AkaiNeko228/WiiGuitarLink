/* Temas extras da tela (incluido no fim do ui.c; usa as primitivas de la).
 *   PALCO   pista em perspectiva
 *   PAINEL  conexao, jogadores e qualidade do Wi-Fi
 *   SOFA    alto contraste, para ler de longe
 *   RETRO   fliperama neon com pista horizontal
 */

#define C_CYAN   0x4FD1E8
#define C_PINK   0xFF4FB4
#define C_YELLOW 0xFFE45C

/* ------------------------------------------------------------ comuns */
static void fill(uint32_t c)
{
	for (int i = 0; i < UI_W * UI_H_PX; i++) FB[i] = c;
}

static bool has_guitar(const ui_state *st)
{
	const ui_player *p = &st->players[st->sel];
	return p->present && p->guitar;
}

static const char *no_guitar_text(const ui_state *st)
{
	return !st->players[st->sel].present ? "Conecte um Wiimote" : "Encaixe a guitarra no Wiimote";
}

/* quanto falta para a inclinacao ligar: 0 = parada, 256 = no limite */
static int tilt_level(const ui_state *st)
{
	const ui_calib *c = &st->calib;
	bool roll = c->has && c->axis_roll;
	int v = roll ? st->roll : st->pitch;
	int rest = 0, th = 45;
	if (c->has) { rest = roll ? c->rest_roll : c->rest_pitch; th = c->threshold; }
	int span = th - rest;
	if (span == 0) return st->tilt_on ? 256 : 0;
	int lvl = (v - rest) * 256 / span;
	if (st->tilt_on) lvl = 256;
	return lvl < 0 ? 0 : (lvl > 256 ? 256 : lvl);
}

/* perda media dos ultimos segundos, em milesimos */
static int net_loss_permille(const ui_state *st)
{
	if (!st->net_hist_n) return -1;
	int sum = 0;
	for (int i = 0; i < st->net_hist_n; i++) sum += st->net_hist[i];
	return sum / st->net_hist_n;
}

static void net_summary(const ui_state *st, char *buf, int len)
{
	int pm = net_loss_permille(st);
	if (!st->net_ok || pm < 0)
		snprintf(buf, len, "pacotes %lu", (unsigned long)st->packets);
	else if (st->net_rtt_ms >= 0)
		snprintf(buf, len, "perda %d,%d%%  %d ms  %lu recup.", pm / 10, pm % 10,
		         st->net_rtt_ms, (unsigned long)st->net_recovered);
	else
		snprintf(buf, len, "perda %d,%d%%  %lu recuperadas", pm / 10, pm % 10,
		         (unsigned long)st->net_recovered);
}

/* bateria em blocos: "\xDB\xDB\xDB\xB0" */
static void battery_blocks(char *out, int pct)
{
	int n = pct < 0 ? 0 : (pct + 12) / 25;
	if (n > 4) n = 4;
	for (int i = 0; i < 4; i++) out[i] = i < n ? '\xDB' : '\xB0';
	out[4] = 0;
}

/* texto com brilho (neon): copias escuras em volta */
static void glow_text(int x, int y, const char *s, int scale, uint32_t c, uint32_t bg)
{
	uint32_t g = mix(bg, c, 70);
	for (int dy = -2; dy <= 2; dy += 2)
		for (int dx = -2; dx <= 2; dx += 2)
			if (dx || dy) text(x + dx, y + dy, s, scale, g);
	text(x, y, s, scale, c);
}

/* ================================================================ PALCO */
#define PL_NEAR_Y   387          /* linha de batida (centro dos trastes) */
#define PL_FAR_Y    70           /* fim da pista */
#define PL_VIEW     (-300)       /* ponto de fuga (acima da tela) */
#define PL_NEAR_W   400
#define PL_K        0.89f        /* quanto a pista afina com a distancia */
#define PL_LIFE     1100.0f      /* ms para uma nota ir da batida ate o fundo */

/* profundidade 0 (perto) .. 1 (longe) -> escala e y na tela */
static float pl_scale(float depth) { return 1.0f / (1.0f + PL_K * depth); }
static int pl_y(float depth) { return PL_VIEW + (int)((PL_NEAR_Y - PL_VIEW) * pl_scale(depth)); }
static float pl_scale_at_y(int y) { return (float)(y - PL_VIEW) / (float)(PL_NEAR_Y - PL_VIEW); }
static int pl_lane_x(int lane, float s) { return 320 + (int)((-PL_NEAR_W / 2 + PL_NEAR_W / 10 + lane * PL_NEAR_W / 5) * s); }

static void draw_palco(const ui_state *st)
{
	char buf[64];
	uint32_t now = st->now_ms;
	fill(0x0B0A12);

	/* cabecalho */
	rect(0, 0, UI_W, 44, 0x15121F);
	rect(0, 44, UI_W, 1, C_PANEL_HI);
	text(20, 6, "WIIGUITAR LINK", 2, C_TEXT);
	text(252, 18, "v" APP_VERSION, 1, C_DIM);
	const ui_player *p = &st->players[st->sel];
	if (p->present) battery_icon(580, 14, p->battery);
	snprintf(buf, sizeof(buf), "P%d", st->sel + 1);
	text_r(570, 14, buf, 1, C_DIM);
	if (st->pc_ok) {
		snprintf(buf, sizeof(buf), "PC %s", st->pc_ip);
		text_r(530, 14, buf, 1, C_OK);
		circle(530 - text_w(buf, 1) - 10, 22, 4, C_OK);
	} else {
		text_r(530, 14, "AGUARDANDO PC", 1, C_WAIT);
	}

	if (!has_guitar(st)) {
		text_c(320, 200, no_guitar_text(st), 2, C_DIM);
		text_c(320, 240, "2: trocar tema", 1, C_FAINT);
		return;
	}

	/* pista em perspectiva, linha por linha */
	for (int y = PL_FAR_Y; y <= PL_NEAR_Y + 20; y++) {
		float s = pl_scale_at_y(y);
		int half = (int)(PL_NEAR_W / 2 * s);
		int t = (y - PL_FAR_Y) * 256 / (PL_NEAR_Y - PL_FAR_Y);
		uint32_t bg = mix(0x0B0A12, 0x211C3A, t > 256 ? 256 : t);
		rect(320 - half, y, half * 2, 1, bg);
		px(320 - half - 1, y, 0x3A3460); px(320 - half - 2, y, 0x3A3460);
		px(320 + half, y, 0x3A3460); px(320 + half + 1, y, 0x3A3460);
		for (int l = 1; l < 5; l++) px(320 - half + l * half * 2 / 5, y, C_PANEL_HI);
	}
	/* linhas de ritmo indo para o fundo */
	for (int k = 0; k < 5; k++) {
		float depth = fmodf(now / PL_LIFE + k * 0.2f, 1.0f);
		int y = pl_y(depth);
		int half = (int)(PL_NEAR_W / 2 * pl_scale(depth));
		rect(320 - half, y, half * 2, 1, mix(0x211C3A, C_PANEL_HI, 160));
	}

	/* notas tocadas: saem da batida e vao para o fundo */
	for (int k = 0; k < nnotes; k++) {
		const note_t *n = &notes[k];
		float d_head = (now - n->start) / PL_LIFE;
		float d_tail = (now - (n->open ? now : n->end)) / PL_LIFE;
		if (d_tail >= 1.0f) continue;
		uint32_t col = LANE[n->lane];
		/* cauda: faixa estreita entre a cabeca e o fim */
		int y_head = pl_y(d_head > 1.0f ? 1.0f : d_head), y_tail = pl_y(d_tail);
		for (int y = y_head; y <= y_tail; y++) {
			float s = pl_scale_at_y(y);
			int cx = pl_lane_x(n->lane, s), hw = (int)(14 * s);
			rect(cx - hw, y, hw * 2, 1, mix(col, 0x0B0A12, 110));
		}
		if (d_head < 1.0f) {
			float s = pl_scale(d_head);
			int cx = pl_lane_x(n->lane, s), w = (int)(56 * s), h = (int)(18 * s) + 2;
			rrect(cx - w / 2, y_head - h / 2, w, h, h / 2, col);
			rect(cx - w / 3, y_head - h / 2 + 2, w * 2 / 3, 2, mix(col, 0xFFFFFF, 120));
		}
	}

	/* trastes */
	for (int l = 0; l < 5; l++) {
		int cx = pl_lane_x(l, 1.0f);
		bool on = st->buttons & (1 << l);
		uint32_t age = now - flash_at[l];
		if (on) ring_a(cx, PL_NEAR_Y, 27, 38, LANE[l], 70, false);
		circle(cx, PL_NEAR_Y, 27, LANE[l]);
		circle(cx, PL_NEAR_Y, 23, on ? LANE[l] : LANE_DIM[l]);
		if (on) circle(cx - 7, PL_NEAR_Y - 8, 6, mix(LANE[l], 0xFFFFFF, 150));
		if (flash_at[l] && age < 220) {
			int r = 30 + (int)(age * 0.12f);
			ring_a(cx, PL_NEAR_Y, r, r + 4, LANE[l], 256 - (int)(age * 256 / 220), false);
		}
	}

	/* esquerda: palheta e whammy */
	text(20, 70, "PALHETA", 1, C_DIM);
	bool up = st->buttons & (1 << UB_STRUM_UP), dn = st->buttons & (1 << UB_STRUM_DOWN);
	rrect(20, 92, 50, 26, 6, up ? C_ACCENT : C_PANEL_HI);
	tri(45, 105, 12, true, up ? C_TEXT : C_FAINT);
	rrect(76, 92, 50, 26, 6, dn ? C_ACCENT : C_PANEL_HI);
	tri(101, 105, 12, false, dn ? C_TEXT : C_FAINT);
	snprintf(buf, sizeof(buf), "WHAMMY %d%%", st->whammy * 100 / 255);
	text(20, 140, buf, 1, C_DIM);
	rrect(20, 162, 26, 110, 13, C_PANEL_HI);
	int wh = st->whammy * 110 / 255;
	if (wh > 26) rrect(20, 162 + 110 - wh, 26, wh, 13, C_ACCENT);

	/* direita: inclinacao (Overdrive) */
	int lvl = tilt_level(st);
	text_r(620, 70, "INCLINACAO", 1, C_DIM);
	uint32_t tc = st->tilt_on ? C_CYAN : mix(C_CYAN, 0x0B0A12, 140);
	rrect_border(594, 92, 26, 160, 13, 2, tc, C_PANEL_HI);
	int th = lvl * 152 / 256;
	if (th > 22) rrect(596, 94 + 156 - th, 22, th, 11, st->tilt_on ? C_CYAN : mix(C_CYAN, C_PANEL_HI, 120));
	text_r(620, 262, st->tilt_on ? "OVERDRIVE!" : "incline", 1, st->tilt_on ? C_CYAN : C_FAINT);

	/* rodape */
	rect(0, 454, UI_W, 26, 0x0F0D18);
	text(20, 459, "HOME sair  1+2 calibrar  2 tema", 1, 0x6E6A8A);
	net_summary(st, buf, sizeof(buf));
	text_r(620, 459, buf, 1, 0x6E6A8A);
}

/* =============================================================== PAINEL */
static void draw_painel(const ui_state *st)
{
	char buf[96];
	fill(0x0F0D18);
	text(28, 20, "WIIGUITAR LINK", 2, C_TEXT);
	text_r(612, 32, "v" APP_VERSION, 1, C_DIM);

	/* IP do Wii, grande, com o comando para o PC */
	rrect(28, 64, 400, 112, 14, C_PANEL);
	text(46, 76, "IP DO WII", 1, C_DIM);
	text(46, 96, st->wii_ip, 3, C_TEXT);
	snprintf(buf, sizeof(buf), "no PC: ...receiver.py %s", st->wii_ip);
	text(46, 150, buf, 1, C_DIM);

	/* PC */
	if (st->pc_ok) {
		rrect_border(442, 64, 170, 112, 14, 2, C_OK, 0x12301F);
		text(460, 76, "PC", 1, 0x7FE0A8);
		text(460, 100, st->send_ret > 0 ? "CONECTADO" : "ERRO", 2, st->send_ret > 0 ? C_OK : C_BAD);
		text(460, 150, st->pc_ip, 1, 0x7FE0A8);
	} else {
		rrect_border(442, 64, 170, 112, 14, 2, C_WAIT, 0x2E2410);
		text(460, 76, "PC", 1, 0xF0CC7A);
		text(460, 100, "ESPERANDO", 2, C_WAIT);
		text(460, 150, "abra o receptor", 1, 0xF0CC7A);
	}

	/* jogadores */
	int cw = (584 - 3 * 10) / 4;
	for (int i = 0; i < 4; i++) {
		const ui_player *p = &st->players[i];
		int x = 28 + i * (cw + 10), y = 188;
		bool sel = i == st->sel && p->present;
		if (sel) rrect_border(x, y, cw, 96, 12, 2, C_ACCENT, C_PANEL_HI);
		else rrect(x, y, cw, 96, 12, p->present ? C_PANEL : 0x15121F);
		snprintf(buf, sizeof(buf), "P%d", i + 1);
		text(x + 12, y + 10, buf, 2, p->present ? C_TEXT : C_FAINT);
		if (!p->present) {
			text(x + 12, y + 50, "aperte 1+2", 1, C_FAINT);
			continue;
		}
		text(x + 12, y + 44, p->guitar ? "guitarra" : "wiimote", 1, p->guitar ? 0xC4A8FF : C_DIM);
		int pct = p->battery < 0 ? 0 : p->battery;
		uint32_t bc = pct > 50 ? C_OK : (pct > 20 ? C_WAIT : C_BAD);
		rrect(x + 12, y + 66, cw - 24, 8, 4, 0x15121F);
		if (pct > 3) rrect(x + 12, y + 66, (cw - 24) * pct / 100, 8, 4, bc);
		if (p->battery < 0) snprintf(buf, sizeof(buf), "bateria ?");
		else snprintf(buf, sizeof(buf), "bateria %d%%", p->battery);
		text(x + 12, y + 76, buf, 1, pct > 20 ? C_DIM : 0xF08A8D);
	}

	/* qualidade do Wi-Fi */
	rrect(28, 296, 584, 116, 14, C_PANEL);
	text(46, 306, "QUALIDADE DO WI-FI", 1, C_DIM);
	int pm = net_loss_permille(st);
	const char *q; uint32_t qc;
	if (!st->net_ok || pm < 0) { q = "sem dados"; qc = C_FAINT; }
	else if (pm < 20) { q = "otima"; qc = C_OK; }
	else if (pm < 100) { q = "boa"; qc = C_WAIT; }
	else { q = "ruim"; qc = C_BAD; }
	text_r(594, 306, q, 1, qc);
	int bw = (548 - (NET_HIST - 1) * 4) / NET_HIST;
	for (int i = 0; i < NET_HIST; i++) {
		int x = 46 + i * (bw + 4);
		rect(x, 330, bw, 40, 0x15121F);
		if (i >= st->net_hist_n) continue;
		int l = st->net_hist[i];
		int h = 40 - l * 40 / 200;          /* 20% de perda = barra vazia */
		if (h < 3) h = 3;
		uint32_t c = l < 20 ? C_OK : (l < 100 ? C_WAIT : C_BAD);
		rect(x, 330 + 40 - h, bw, h, c);
	}
	if (st->net_ok && st->net_rtt_ms >= 0)
		snprintf(buf, sizeof(buf), "pacotes %lu   perdidos %d,%d%%   latencia %d ms   recuperadas %lu",
		         (unsigned long)st->packets, pm < 0 ? 0 : pm / 10, pm < 0 ? 0 : pm % 10,
		         st->net_rtt_ms, (unsigned long)st->net_recovered);
	else if (st->net_ok)
		snprintf(buf, sizeof(buf), "pacotes %lu   perdidos %d,%d%%   palhetadas recuperadas %lu",
		         (unsigned long)st->packets, pm < 0 ? 0 : pm / 10, pm < 0 ? 0 : pm % 10,
		         (unsigned long)st->net_recovered);
	else
		snprintf(buf, sizeof(buf), "o receptor 1.2 do PC manda esses numeros");
	text(46, 382, buf, 1, C_DIM);

	text(28, 440, "HOME sair  1+2 calibrar  2 tema", 1, 0x6E6A8A);
	text_r(612, 440, !st->calib.has ? "sem calibragem" : "calibragem ok", 1, 0x6E6A8A);
	if (st->net_drops) {
		if (st->net_last_err)
			snprintf(buf, sizeof(buf), "quedas %lu (maior %lus, erro %d)", (unsigned long)st->net_drops,
			         (unsigned long)(st->net_longest_ms / 1000), st->net_last_err);
		else
			snprintf(buf, sizeof(buf), "quedas %lu (maior %lus)", (unsigned long)st->net_drops,
			         (unsigned long)(st->net_longest_ms / 1000));
		text_c(320, 420, buf, 1, C_WAIT);
	}
}

/* ================================================================= SOFA */
static void draw_sofa(const ui_state *st)
{
	char buf[48];
	fill(0x000000);
	const ui_player *p = &st->players[st->sel];

	snprintf(buf, sizeof(buf), "P%d %s", st->sel + 1, p->guitar ? "GUITARRA" : (p->present ? "WIIMOTE" : "--"));
	text(30, 26, buf, 2, 0xFFFFFF);
	if (p->present && p->battery >= 0) {
		snprintf(buf, sizeof(buf), "%d%%", p->battery);
		text_r(610, 26, buf, 2, p->battery > 20 ? 0xFFFFFF : C_BAD);
	}
	const char *pc = st->pc_ok ? "PC OK" : "SEM PC";
	int pw = text_w(pc, 2) + 24;
	rrect(520 - pw, 22, pw, 40, 8, st->pc_ok ? 0xFFFFFF : C_WAIT);
	text(520 - pw + 12, 26, pc, 2, 0x000000);

	if (!has_guitar(st)) {
		text_c(320, 220, no_guitar_text(st), 2, 0xFFFFFF);
		return;
	}

	/* trastes grandes */
	for (int l = 0; l < 5; l++) {
		int cx = 30 + 58 + l * 116, cy = 140;
		bool on = st->buttons & (1 << l);
		if (on) {
			circle(cx, cy, 48, 0xFFFFFF);
			circle(cx, cy, 42, LANE[l]);
		} else {
			circle(cx, cy, 48, LANE[l]);
			circle(cx, cy, 42, 0x000000);
		}
		text_c(cx, cy + 58, LANE_NAME[l], 2, on ? 0xFFFFFF : 0x9A9A9A);
	}

	/* palheta */
	bool up = st->buttons & (1 << UB_STRUM_UP), dn = st->buttons & (1 << UB_STRUM_DOWN);
	text(30, 250, "PALHETA", 2, 0xFFFFFF);
	if (up) rrect(30, 290, 135, 54, 10, 0xFFFFFF); else rrect_border(30, 290, 135, 54, 10, 4, 0xFFFFFF, 0x000000);
	text_c(97, 301, "CIMA", 2, up ? 0x000000 : 0xFFFFFF);
	if (dn) rrect(175, 290, 135, 54, 10, 0xFFFFFF); else rrect_border(175, 290, 135, 54, 10, 4, 0xFFFFFF, 0x000000);
	text_c(242, 301, "BAIXO", 2, dn ? 0x000000 : 0xFFFFFF);

	/* whammy */
	snprintf(buf, sizeof(buf), "WHAMMY %d%%", st->whammy * 100 / 255);
	text(330, 250, buf, 2, 0xFFFFFF);
	rrect_border(330, 290, 280, 54, 10, 4, 0xFFFFFF, 0x000000);
	int ww = st->whammy * 260 / 255;
	if (ww > 4) rrect(340, 300, ww, 34, 4, 0xFFFFFF);

	/* inclinacao */
	bool tilt = st->tilt_on;
	uint32_t tc = tilt ? C_CYAN : 0x5A5A5A;
	rrect_border(30, 370, 580, 64, 12, 4, tc, 0x000000);
	text(50, 386, tilt ? "INCLINADA \x1A OVERDRIVE" : "INCLINE PARA OVERDRIVE", 2, tilt ? C_CYAN : 0x9A9A9A);
	const ui_calib *c = &st->calib;
	snprintf(buf, sizeof(buf), "%d\xF8", c->has && c->axis_roll ? st->roll : st->pitch);
	text_r(590, 386, buf, 2, tilt ? C_CYAN : 0x9A9A9A);
}

/* ================================================================ RETRO */
#define RT_X       26
#define RT_Y       118
#define RT_W       588
#define RT_H       230
#define RT_STRIKE  (RT_X + 56)
#define RT_SPEED   0.42f   /* px por ms */

static void draw_retro(const ui_state *st)
{
	char buf[48];
	uint32_t now = st->now_ms;
	const uint32_t bg = 0x08060F;
	fill(bg);

	glow_text(26, 22, "WII\xFAGUITAR", 2, C_PINK, bg);
	glow_text(26, 58, "LINK", 2, C_CYAN, bg);

	/* placar */
	text_r(470, 24, "PALHETADAS", 1, C_DIM);
	snprintf(buf, sizeof(buf), "%06lu", (unsigned long)strum_total);
	text_r(614, 24, buf, 1, C_YELLOW);
	text_r(470, 46, "POR MINUTO", 1, C_DIM);
	snprintf(buf, sizeof(buf), "%d", strums_per_min(now));
	text_r(614, 46, buf, 1, C_YELLOW);
	text_r(470, 68, "PC", 1, C_DIM);
	text_r(614, 68, st->pc_ok ? "ON-LINE" : "OFF-LINE", 1, st->pc_ok ? C_OK : C_BAD);

	/* moldura neon da pista */
	rect(RT_X, RT_Y, RT_W, RT_H, 0x0C0916);
	for (int g = 0; g < 8; g++) {     /* brilho para dentro */
		uint32_t c = mix(0x0C0916, C_CYAN, 60 - g * 7);
		rect(RT_X + g, RT_Y + g, RT_W - 2 * g, 1, c);
		rect(RT_X + g, RT_Y + RT_H - 1 - g, RT_W - 2 * g, 1, c);
		rect(RT_X + g, RT_Y + g, 1, RT_H - 2 * g, c);
		rect(RT_X + RT_W - 1 - g, RT_Y + g, 1, RT_H - 2 * g, c);
	}
	rect(RT_X, RT_Y, RT_W, 2, C_CYAN); rect(RT_X, RT_Y + RT_H - 2, RT_W, 2, C_CYAN);
	rect(RT_X, RT_Y, 2, RT_H, C_CYAN); rect(RT_X + RT_W - 2, RT_Y, 2, RT_H, C_CYAN);

	int lh = RT_H / 5;
	for (int l = 1; l < 5; l++)       /* divisorias tracejadas */
		for (int x = RT_X + 10; x < RT_X + RT_W - 10; x += 8)
			rect(x, RT_Y + l * lh, 4, 1, C_PANEL_HI);

	if (has_guitar(st)) {
		/* notas tocadas: saem da batida para a direita */
		for (int k = 0; k < nnotes; k++) {
			const note_t *n = &notes[k];
			int y = RT_Y + n->lane * lh + lh / 2 - 9;
			int head = RT_STRIKE + (int)((now - n->start) * RT_SPEED);
			int tail = RT_STRIKE + (int)((now - (n->open ? now : n->end)) * RT_SPEED);
			int right = RT_X + RT_W - 6;
			if (tail >= right) continue;
			if (head - tail > 4) {
				int a = tail < RT_STRIKE ? RT_STRIKE : tail, b = head > right ? right : head;
				if (b > a) rect(a, y + 4, b - a, 10, mix(LANE[n->lane], bg, 100));
			}
			if (head + 30 < right) rect(head, y, 30, 18, LANE[n->lane]);
		}
		/* linha de batida */
		for (int g = 3; g >= 1; g--) rect(RT_STRIKE - g * 2, RT_Y + 4, 4 + g * 4, RT_H - 8, mix(bg, C_PINK, 40 * (4 - g)));
		rect(RT_STRIKE, RT_Y + 4, 4, RT_H - 8, C_PINK);
		/* trastes */
		for (int l = 0; l < 5; l++) {
			int y = RT_Y + l * lh + lh / 2 - 15;
			bool on = st->buttons & (1 << l);
			if (on) { rect(RT_X + 12, y - 3, 36, 36, mix(bg, LANE[l], 90)); rect(RT_X + 15, y, 30, 30, LANE[l]); }
			else { rect(RT_X + 15, y, 30, 30, LANE[l]); rect(RT_X + 18, y + 3, 24, 24, 0x0C0916); }
		}
	} else {
		text_c(320, RT_Y + RT_H / 2 - 16, no_guitar_text(st), 2, C_DIM);
	}

	/* whammy em segmentos e Overdrive */
	text(26, 368, "WHAMMY", 1, C_DIM);
	int segs = (st->whammy * 8 + 127) / 255;
	for (int i = 0; i < 8; i++) rect(90 + i * 46, 368, 42, 16, i < segs ? C_PINK : C_PANEL_HI);
	text_r(614, 368, "OVERDRIVE \x1E", 1, st->tilt_on ? C_CYAN : C_FAINT);

	/* jogadores e dica */
	char b1[8], b2[8];
	buf[0] = 0;
	for (int i = 0; i < 4; i++) {
		const ui_player *p = &st->players[i];
		if (!p->present) continue;
		battery_blocks(b1, p->battery);
		snprintf(b2, sizeof(b2), "P%d ", i + 1);
		strncat(buf, b2, sizeof(buf) - strlen(buf) - 1);
		strncat(buf, b1, sizeof(buf) - strlen(buf) - 1);
		strncat(buf, "  ", sizeof(buf) - strlen(buf) - 1);
	}
	text(26, 410, buf, 1, 0x6E6A8A);
	text_r(614, 410, "2: TROCAR TEMA", 1, 0x6E6A8A);

	/* linhas de TV antiga */
	for (int y = 0; y < UI_H_PX; y += 3)
		for (int x = 0; x < UI_W; x++) FB[y * UI_W + x] = mix(FB[y * UI_W + x], 0x000000, 70);
}

/* ================================================================ CANAL
 * Visual claro, no estilo dos menus de console dos anos 2000: fundo branco
 * azulado com listras finas, cartoes brancos arredondados, botoes "de vidro"
 * e uma barra cinza embaixo com botoes redondos nas pontas. */
#define CN_BLUE    0x34BEED
#define CN_BLUE_DK 0x1C8FBF
#define CN_INK     0x3A4650
#define CN_INK2    0x7C8B96
#define CN_LINE    0xC9D6DE
#define CN_SHADOW  0xCBD7DF
#define CN_CARD_Y  72
#define CN_CARD_H  262
#define CN_FRET_Y  (CN_CARD_Y + CN_CARD_H - 44)
#define CN_SPEED   0.18f    /* px por ms subindo */

static int cn_lane_x(int l) { return 184 + l * 68; }

/* cartao branco com sombra suave */
static void cn_card(int x, int y, int w, int h, int r, int border, uint32_t bc)
{
	rrect(x + 2, y + 4, w, h, r, CN_SHADOW);
	if (border) rrect_border(x, y, w, h, r, border, bc, 0xFFFFFF);
	else rrect(x, y, w, h, r, 0xFFFFFF);
}

/* capsula vertical com nivel (0..256) */
static void cn_capsule(int x, int y, int w, int h, int lvl, uint32_t c)
{
	rrect_border(x, y, w, h, w / 2, 2, CN_LINE, 0xEEF3F6);
	int fh = (h - 6) * lvl / 256;
	if (fh > w - 6) {
		rrect(x + 3, y + h - 3 - fh, w - 6, fh, (w - 6) / 2, c);
		rect(x + 6, y + h - fh + 2, 3, fh > 20 ? fh - 14 : 2, mix(c, 0xFFFFFF, 140));
	}
}

/* botao redondo "de vidro" da barra de baixo */
static void cn_round_button(int cx, int cy, const char *s)
{
	circle(cx + 1, cy + 3, 31, CN_SHADOW);
	circle(cx, cy, 31, CN_LINE);
	circle(cx, cy, 28, 0xFFFFFF);
	ring_a(cx, cy, 22, 28, CN_BLUE, 60, true);
	text_c(cx, cy - 8, s, 1, CN_BLUE_DK);
}

static void draw_canal(const ui_state *st)
{
	char buf[64];
	uint32_t now = st->now_ms;

	/* fundo com listras finas */
	for (int y = 0; y < UI_H_PX; y++) {
		uint32_t c = mix(0xFAFCFD, 0xDDE8EF, y * 256 / UI_H_PX);
		if (y % 4 == 0) c = mix(c, 0xFFFFFF, 120);
		for (int x = 0; x < UI_W; x++) FB[y * UI_W + x] = c;
	}

	/* cabecalho */
	cn_card(20, 12, 600, 46, 23, 0, 0);
	text(44, 19, "WiiGuitar Link", 2, CN_INK);
	text(280, 31, "v" APP_VERSION, 1, CN_INK2);
	const char *pcs = st->pc_ok ? (st->send_ret > 0 ? "PC conectado" : "erro no envio") : "aguardando PC";
	uint32_t pcc = st->pc_ok ? (st->send_ret > 0 ? CN_BLUE : C_BAD) : 0xB3C0C9;
	int pw = text_w(pcs, 1) + 36;
	rrect(606 - pw, 21, pw, 28, 14, pcc);
	circle(606 - pw + 14, 35, 4, 0xFFFFFF);
	text(606 - pw + 24, 27, pcs, 1, 0xFFFFFF);

	/* cartao principal */
	cn_card(20, CN_CARD_Y, 600, CN_CARD_H, 18, 3, CN_BLUE);

	if (!has_guitar(st)) {
		text_c(320, CN_CARD_Y + 96, no_guitar_text(st), 2, CN_INK);
		snprintf(buf, sizeof(buf), "IP do Wii: %s", st->wii_ip);
		text_c(320, CN_CARD_Y + 140, buf, 1, CN_INK2);
	} else {
		/* trilhas */
		for (int l = 0; l < 5; l++)
			rrect(cn_lane_x(l) - 26, CN_CARD_Y + 14, 52, CN_FRET_Y - CN_CARD_Y - 14, 14, 0xF0F5F8);
		/* notas subindo */
		int top = CN_CARD_Y + 18;
		for (int k = 0; k < nnotes; k++) {
			const note_t *n = &notes[k];
			int cx = cn_lane_x(n->lane);
			int head = CN_FRET_Y - (int)((now - n->start) * CN_SPEED);
			int tail = CN_FRET_Y - (int)((now - (n->open ? now : n->end)) * CN_SPEED);
			if (tail < top) continue;
			int a = head < top ? top : head;
			if (tail - a > 4) rrect(cx - 6, a, 12, tail - a, 6, mix(LANE[n->lane], 0xFFFFFF, 150));
			if (head >= top) {
				rrect(cx - 22, head - 9, 44, 18, 9, mix(LANE[n->lane], 0x000000, 40));
				rrect(cx - 20, head - 8, 40, 15, 8, LANE[n->lane]);
				rect(cx - 12, head - 6, 24, 3, mix(LANE[n->lane], 0xFFFFFF, 150));
			}
		}
		/* trastes de vidro */
		for (int l = 0; l < 5; l++) {
			int cx = cn_lane_x(l);
			bool on = st->buttons & (1 << l);
			uint32_t age = now - flash_at[l];
			circle(cx + 1, CN_FRET_Y + 3, 27, CN_SHADOW);
			circle(cx, CN_FRET_Y, 27, mix(LANE[l], 0x000000, 50));
			circle(cx, CN_FRET_Y, 24, on ? LANE[l] : mix(LANE[l], 0xFFFFFF, 175));
			ring_a(cx, CN_FRET_Y, 15, 22, 0xFFFFFF, on ? 90 : 140, true);
			circle(cx - 8, CN_FRET_Y - 10, 5, 0xFFFFFF);
			if (flash_at[l] && age < 220) {
				int r = 29 + (int)(age * 0.10f);
				ring_a(cx, CN_FRET_Y, r, r + 3, LANE[l], 220 - (int)(age * 220 / 220), false);
			}
		}

		/* esquerda: palheta e whammy */
		text(40, CN_CARD_Y + 16, "palheta", 1, CN_INK2);
		bool up = st->buttons & (1 << UB_STRUM_UP), dn = st->buttons & (1 << UB_STRUM_DOWN);
		rrect_border(40, CN_CARD_Y + 38, 44, 30, 10, 2, up ? CN_BLUE_DK : CN_LINE, up ? CN_BLUE : 0xF4F8FA);
		tri(62, CN_CARD_Y + 53, 11, true, up ? 0xFFFFFF : CN_INK2);
		rrect_border(90, CN_CARD_Y + 38, 44, 30, 10, 2, dn ? CN_BLUE_DK : CN_LINE, dn ? CN_BLUE : 0xF4F8FA);
		tri(112, CN_CARD_Y + 53, 11, false, dn ? 0xFFFFFF : CN_INK2);
		snprintf(buf, sizeof(buf), "whammy %d%%", st->whammy * 100 / 255);
		text(40, CN_CARD_Y + 86, buf, 1, CN_INK2);
		cn_capsule(40, CN_CARD_Y + 108, 28, 128, st->whammy * 256 / 255, 0xA77BF3);

		/* direita: inclinacao */
		text_r(602, CN_CARD_Y + 16, "inclinacao", 1, CN_INK2);
		cn_capsule(574, CN_CARD_Y + 38, 28, 170, tilt_level(st), CN_BLUE);
		text_r(602, CN_CARD_Y + 220, st->tilt_on ? "OVERDRIVE!" : "incline", 1,
		       st->tilt_on ? CN_BLUE_DK : CN_INK2);
	}

	/* jogadores, como quadros de canal */
	for (int i = 0; i < 4; i++) {
		const ui_player *p = &st->players[i];
		int x = 20 + i * 153, y = 346;
		bool sel = i == st->sel && p->present;
		cn_card(x, y, 141, 62, 14, sel ? 3 : 2, sel ? CN_BLUE : CN_LINE);
		snprintf(buf, sizeof(buf), "P%d", i + 1);
		text(x + 14, y + 10, buf, 2, p->present ? CN_INK : 0xC3CDD4);
		if (!p->present) {
			text(x + 54, y + 22, "aperte 1+2", 1, 0xB3C0C9);
			continue;
		}
		text(x + 58, y + 12, p->guitar ? "guitarra" : "wiimote", 1, p->guitar ? CN_BLUE_DK : CN_INK2);
		int pct = p->battery < 0 ? 0 : p->battery;
		uint32_t bc = pct > 50 ? C_OK : (pct > 20 ? C_WAIT : C_BAD);
		rrect(x + 58, y + 36, 68, 8, 4, 0xE6EDF1);
		if (pct > 5) rrect(x + 58, y + 36, 68 * pct / 100, 8, 4, bc);
	}

	/* barra de baixo com botoes redondos */
	for (int y = 424; y < UI_H_PX; y++) {
		uint32_t c = y == 424 ? 0xFFFFFF : mix(0xD9E1E6, 0xBCC8D0, (y - 424) * 256 / (UI_H_PX - 424));
		for (int x = 0; x < UI_W; x++) FB[y * UI_W + x] = c;
	}
	cn_round_button(58, 452, "HOME");
	cn_round_button(582, 452, "2");
	text_c(582, 462, "tema", 1, CN_INK2);
	net_summary(st, buf, sizeof(buf));
	text_c(320, 436, "1+2 calibrar", 1, CN_INK);
	text_c(320, 456, buf, 1, CN_INK2);
}
