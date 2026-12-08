#include <stdlib.h>
#include <string.h>
#include "logic.h"

#define BIT_STRUM_UP   (1 << 5)
#define BIT_STRUM_DOWN (1 << 6)

void apply_calib(const calib_t *cal, pad_state *st)
{
	st->flags &= FLAG_GUITAR;
	if (!cal->has || !(st->flags & FLAG_GUITAR)) { st->whammy = st->whammy_raw; return; }
	int range = cal->wmax - cal->wmin;
	int w = range > 0 ? (st->whammy_raw - cal->wmin) * 255 / range : st->whammy_raw;
	if (w < 8) w = 0;              /* zona morta: alavanca solta = 0 */
	if (w > 255) w = 255;
	st->whammy = (uint8_t)w;
	int v = cal->axis_roll ? st->roll : st->pitch;
	if ((v - cal->threshold) * cal->sign >= 0) st->flags |= FLAG_TILTED;
	st->flags |= FLAG_CALIBRATED;
}

tilt_result calib_tilt(int rest_pitch, int rest_roll, int up_pitch, int up_roll)
{
	tilt_result r;
	int dp = up_pitch - rest_pitch, dr = up_roll - rest_roll;
	r.axis_roll = abs(dr) > abs(dp);
	int d = r.axis_roll ? dr : dp;
	int rest = r.axis_roll ? rest_roll : rest_pitch;
	r.threshold = rest + d / 2;
	r.sign = d >= 0 ? 1 : -1;
	r.small_tilt = abs(d) < 15;
	return r;
}

static void filter_guitar(pad_filter *f, pad_state *st, uint32_t now)
{
	if (st->flags & FLAG_GUITAR) {
		f->had_guitar = true;
		f->lost = false;
		f->last_guitar = *st;
		return;
	}
	if (!f->had_guitar) return;
	if (!f->lost) { f->lost = true; f->lost_ms = now; }
	if (now - f->lost_ms < GUITAR_HOLD_MS) {
		/* mau contato no conector: repete a guitarra, mas com Wiimote/inclinacao atuais */
		pad_state keep = f->last_guitar;
		keep.buttons = (uint16_t)((keep.buttons & ~WM_BITS) | (st->buttons & WM_BITS));
		keep.pitch = st->pitch;
		keep.roll = st->roll;
		*st = keep;
	} else {
		f->had_guitar = false;
		f->lost = false;
	}
}

static void filter_frets(pad_filter *f, pad_state *st, uint32_t now)
{
	uint8_t raw = st->buttons & FRET_BITS;
	for (int i = 0; i < 5; i++) {
		uint8_t bit = (uint8_t)(1 << i);
		if (raw & bit) {
			f->frets |= bit;
			f->fret_releasing &= (uint8_t)~bit;
		} else if (f->frets & bit) {
			if (!(f->fret_releasing & bit)) {
				f->fret_releasing |= bit;
				f->fret_release_ms[i] = now;
			}
			if (now - f->fret_release_ms[i] >= FRET_RELEASE_MS) {
				f->frets &= (uint8_t)~bit;
				f->fret_releasing &= (uint8_t)~bit;
			}
		}
	}
	st->buttons = (uint16_t)((st->buttons & ~FRET_BITS) | f->frets);
}

static void filter_strum(pad_filter *f, pad_state *st, uint32_t now)
{
	uint16_t raw = st->buttons & STRUM_BITS;
	uint8_t frets = st->buttons & FRET_BITS;
	if (!f->strum_on) {
		if (raw) {
			f->strum_on = true;
			f->strum_dir = (raw & BIT_STRUM_UP) ? BIT_STRUM_UP : BIT_STRUM_DOWN;
			f->strum_press_ms = now;
			f->strum_releasing = false;
			f->strum_count++;
			f->strum_info = (uint8_t)(frets | (f->strum_dir == BIT_STRUM_UP ? 0x80 : 0));
		}
	} else {
		if (now - f->strum_press_ms <= STRUM_CHORD_MS)
			f->strum_info |= frets;     /* acorde apertado um pouco depois da palhetada */
		if (raw) {
			f->strum_releasing = false;
		} else {
			if (!f->strum_releasing) { f->strum_releasing = true; f->strum_release_ms = now; }
			if (now - f->strum_release_ms >= STRUM_RELEASE_MS && now - f->strum_press_ms >= STRUM_MIN_MS)
				f->strum_on = false;
		}
	}
	st->buttons = (uint16_t)((st->buttons & ~STRUM_BITS) | (f->strum_on ? f->strum_dir : 0));
}

void filter_apply(pad_filter *f, pad_state *st, uint32_t now)
{
	filter_guitar(f, st, now);
	filter_frets(f, st, now);
	filter_strum(f, st, now);
}

int build_packet(uint8_t *p, int player, const pad_state *st, const pad_filter *f, uint32_t seq)
{
	memcpy(p, "WGTR", 4);
	p[4] = PROTO_VERSION;
	p[5] = (uint8_t)player;
	p[6] = (uint8_t)(st->buttons >> 8);  p[7] = (uint8_t)(st->buttons & 0xFF);
	p[8] = st->whammy;
	p[9] = st->flags;
	p[10] = (uint8_t)((uint16_t)st->pitch >> 8); p[11] = (uint8_t)((uint16_t)st->pitch & 0xFF);
	p[12] = (uint8_t)((uint16_t)st->roll >> 8);  p[13] = (uint8_t)((uint16_t)st->roll & 0xFF);
	p[14] = (uint8_t)(seq >> 24); p[15] = (uint8_t)(seq >> 16); p[16] = (uint8_t)(seq >> 8); p[17] = (uint8_t)seq;
	p[18] = f->strum_count;
	p[19] = f->strum_info;
	return PACKET_SIZE;
}

/* ---------------------------------------------- atualizacao pela rede */
uint32_t crc32_calc(uint32_t crc, const uint8_t *p, uint32_t n)
{
	crc = ~crc;
	while (n--) {
		crc ^= *p++;
		for (int k = 0; k < 8; k++)
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
	}
	return ~crc;
}

static uint32_t be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

bool parse_offer(const uint8_t *p, int n, upd_offer *o)
{
	if (n != UPD_OFFER_SIZE || memcmp(p, "WGUO", 4) != 0) return false;
	memcpy(o->version, p + 4, 15);
	o->version[15] = 0;
	for (int i = 0; o->version[i]; i++)       /* so caracteres que a fonte desenha */
		if (o->version[i] < 32 || o->version[i] > 126) o->version[i] = '?';
	o->size = be32(p + 20);
	o->crc = be32(p + 24);
	return o->size >= 0x100 && o->size <= UPD_MAX_SIZE;
}

/* cabecalho DOL: 7 secoes de texto + 11 de dados (offset, endereco, tamanho), BSS e entrada */
bool dol_looks_valid(const uint8_t *p, uint32_t n)
{
	if (n < 0x100) return false;
	uint32_t entry = be32(p + 0xE0);
	if (entry < 0x80000000u || entry >= 0x81800000u) return false;
	bool has_text = false;
	for (int i = 0; i < 18; i++) {
		uint32_t off = be32(p + i * 4), addr = be32(p + 0x48 + i * 4), size = be32(p + 0x90 + i * 4);
		if (!size) continue;
		if (off < 0x100 || off > n || size > n - off) return false;
		if (addr < 0x80000000u || addr >= 0x81800000u) return false;
		if (i < 7) has_text = true;
	}
	return has_text;
}
