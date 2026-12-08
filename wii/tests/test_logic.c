/* Testes da logica do Wii (logic.c), rodando no PC.
 * Compilar e rodar: build_tests.bat
 */
#include <stdio.h>
#include <string.h>
#include "logic.h"

static int fails = 0, checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { fails++; \
	printf("  FALHOU %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

enum { G = 1, R = 2, Y = 4, B = 8, O = 16, UP = 32, DOWN = 64, WM_A = 1 << 13 };

static pad_state guitar(uint16_t buttons)
{
	pad_state s;
	memset(&s, 0, sizeof(s));
	s.buttons = buttons;
	s.flags = FLAG_GUITAR;
	return s;
}

/* aplica o filtro de t0 ate t1 (ms, passo 1 ms) com os mesmos botoes; devolve o ultimo estado */
static pad_state hold(pad_filter *f, uint16_t buttons, uint32_t t0, uint32_t t1)
{
	pad_state s = guitar(buttons);
	for (uint32_t t = t0; t <= t1; t++) {
		s = guitar(buttons);
		filter_apply(f, &s, t);
	}
	return s;
}

static void test_strum_counts_once(void)
{
	pad_filter f; memset(&f, 0, sizeof(f));
	hold(&f, 0, 0, 10);
	pad_state s = hold(&f, DOWN, 11, 60);
	CHECK(f.strum_count == 1);
	CHECK(s.buttons & DOWN);
	s = hold(&f, 0, 61, 100);
	CHECK(!(s.buttons & DOWN));
	CHECK(f.strum_count == 1);
}

static void test_strum_press_bounce(void)
{
	pad_filter f; memset(&f, 0, sizeof(f));
	hold(&f, 0, 0, 10);
	hold(&f, DOWN, 11, 12);   /* repique: aperta, solta, aperta */
	hold(&f, 0, 13, 14);
	hold(&f, DOWN, 15, 50);
	hold(&f, 0, 51, 90);
	CHECK(f.strum_count == 1);
}

static void test_strum_release_bounce(void)
{
	pad_filter f; memset(&f, 0, sizeof(f));
	hold(&f, DOWN, 0, 40);
	hold(&f, 0, 41, 43);      /* solta... */
	hold(&f, DOWN, 44, 45);   /* ...repica... */
	hold(&f, 0, 46, 100);     /* ...e solta de vez */
	CHECK(f.strum_count == 1);
}

static void test_short_strum_is_stretched(void)
{
	pad_filter f; memset(&f, 0, sizeof(f));
	pad_state s = hold(&f, UP, 0, 1);  /* palhetada de 2 ms */
	CHECK(s.buttons & UP);
	s = hold(&f, 0, 2, 10);
	CHECK(s.buttons & UP);              /* ainda "apertada" (minimo 15 ms) */
	s = hold(&f, 0, 11, 30);
	CHECK(!(s.buttons & UP));
	CHECK(f.strum_count == 1);
}

static void test_fast_alternate_strumming(void)
{
	pad_filter f; memset(&f, 0, sizeof(f));
	uint32_t t = 0;
	for (int i = 0; i < 20; i++) {          /* 16 avos rapidos: 50 ms por palhetada */
		hold(&f, (i & 1) ? UP : DOWN, t, t + 20);
		hold(&f, 0, t + 21, t + 49);
		t += 50;
	}
	CHECK(f.strum_count == 20);
}

static void test_strum_info(void)
{
	pad_filter f; memset(&f, 0, sizeof(f));
	hold(&f, G | R, 0, 10);
	hold(&f, G | R | UP, 11, 20);
	CHECK((f.strum_info & 0x1F) == (G | R));
	CHECK(f.strum_info & 0x80);
	hold(&f, G | R | Y | UP, 21, 30);       /* amarelo 10 ms depois: entra no acorde */
	CHECK((f.strum_info & 0x1F) == (G | R | Y));
	hold(&f, 0, 31, 80);
	hold(&f, B | DOWN, 81, 140);
	CHECK(f.strum_info == B);               /* para baixo: bit7 apagado */
	hold(&f, B | O | DOWN, 141, 200);       /* laranja 60 ms depois: fora do acorde */
	CHECK(f.strum_info == B);
}

static void test_counter_wraps(void)
{
	pad_filter f; memset(&f, 0, sizeof(f));
	f.strum_count = 255;
	hold(&f, DOWN, 0, 30);
	CHECK(f.strum_count == 0);
}

static void test_fret_release_bounce(void)
{
	pad_filter f; memset(&f, 0, sizeof(f));
	pad_state s = hold(&f, G, 0, 100);
	CHECK(s.buttons & G);
	s = hold(&f, 0, 101, 104);   /* contato gasto: 4 ms solto no meio da nota longa */
	CHECK(s.buttons & G);
	s = hold(&f, G, 105, 200);
	CHECK(s.buttons & G);
	s = hold(&f, 0, 201, 209);
	CHECK(s.buttons & G);
	s = hold(&f, 0, 210, 212);   /* solto de verdade: some em ~10 ms */
	CHECK(!(s.buttons & G));
}

static void test_fret_press_is_immediate(void)
{
	pad_filter f; memset(&f, 0, sizeof(f));
	pad_state s = hold(&f, 0, 0, 10);
	s = guitar(O);
	filter_apply(&f, &s, 11);
	CHECK(s.buttons & O);
}

static void test_guitar_dropout_kept(void)
{
	pad_filter f; memset(&f, 0, sizeof(f));
	hold(&f, G | Y, 0, 50);
	pad_state s;
	memset(&s, 0, sizeof(s));   /* guitarra "sumiu" (mau contato) */
	s.buttons = WM_A;
	s.pitch = 33;
	filter_apply(&f, &s, 60);
	CHECK(s.flags & FLAG_GUITAR);
	CHECK((s.buttons & (G | Y)) == (G | Y));
	CHECK(s.buttons & WM_A);    /* botoes do Wiimote continuam atuais */
	CHECK(s.pitch == 33);

	memset(&s, 0, sizeof(s));
	filter_apply(&f, &s, 300);  /* sumiu por mais de 200 ms: desconectou de verdade */
	CHECK(!(s.flags & FLAG_GUITAR));
	memset(&s, 0, sizeof(s));
	filter_apply(&f, &s, 320);
	CHECK(!(s.buttons & FRET_BITS));
}

static void test_guitar_dropout_no_extra_strum(void)
{
	pad_filter f; memset(&f, 0, sizeof(f));
	hold(&f, G | DOWN, 0, 30);
	hold(&f, G, 31, 60);
	pad_state s;
	memset(&s, 0, sizeof(s));
	filter_apply(&f, &s, 70);
	s = guitar(G);
	filter_apply(&f, &s, 80);
	CHECK(f.strum_count == 1);
}

static void test_apply_calib(void)
{
	calib_t cal = { true, false, 30, 1, 40, 240 };
	pad_state s = guitar(0);
	s.whammy_raw = 40; s.pitch = 10;
	apply_calib(&cal, &s);
	CHECK(s.whammy == 0);
	CHECK(s.flags == (FLAG_GUITAR | FLAG_CALIBRATED));

	s = guitar(0); s.whammy_raw = 45;    /* zona morta */
	apply_calib(&cal, &s);
	CHECK(s.whammy == 0);

	s = guitar(0); s.whammy_raw = 140; s.pitch = 30;
	apply_calib(&cal, &s);
	CHECK(s.whammy == 127);
	CHECK(s.flags & FLAG_TILTED);

	s = guitar(0); s.whammy_raw = 255;
	apply_calib(&cal, &s);
	CHECK(s.whammy == 255);

	calib_t neg = { true, true, -20, -1, 0, 255 };   /* eixo roll, levantar = negativo */
	s = guitar(0); s.roll = -25;
	apply_calib(&neg, &s);
	CHECK(s.flags & FLAG_TILTED);
	s = guitar(0); s.roll = 0;
	apply_calib(&neg, &s);
	CHECK(!(s.flags & FLAG_TILTED));

	calib_t none = { false };
	s = guitar(0); s.whammy_raw = 77; s.flags |= FLAG_TILTED;
	apply_calib(&none, &s);
	CHECK(s.whammy == 77);
	CHECK(s.flags == FLAG_GUITAR);

	s = guitar(0); s.flags = 0; s.whammy_raw = 9;    /* sem guitarra: sem calibragem */
	apply_calib(&cal, &s);
	CHECK(s.flags == 0);
}

static void test_calib_tilt(void)
{
	tilt_result r = calib_tilt(-10, 30, 60, 28);
	CHECK(!r.axis_roll);
	CHECK(r.threshold == 25);
	CHECK(r.sign == 1);
	CHECK(!r.small_tilt);

	r = calib_tilt(0, 0, 5, -70);
	CHECK(r.axis_roll);
	CHECK(r.threshold == -35);
	CHECK(r.sign == -1);

	r = calib_tilt(0, 0, 8, 3);
	CHECK(r.small_tilt);
}

static void test_build_packet(void)
{
	pad_filter f; memset(&f, 0, sizeof(f));
	f.strum_count = 200; f.strum_info = 0x83;
	pad_state s = guitar(0xA5C3);
	s.whammy = 99; s.flags = 5; s.pitch = -2; s.roll = 300;
	uint8_t p[PACKET_SIZE];
	CHECK(build_packet(p, 3, &s, &f, 0x01020304) == 20);
	uint8_t want[20] = { 'W', 'G', 'T', 'R', 2, 3, 0xA5, 0xC3, 99, 5, 0xFF, 0xFE, 0x01, 0x2C,
	                     1, 2, 3, 4, 200, 0x83 };
	CHECK(memcmp(p, want, 20) == 0);
}

static void test_long_random_session(void)
{
	/* 10 mil ms de botoes aleatorios com repiques: o contador so sobe e nunca passa
	   do numero de palhetadas "limpas" */
	pad_filter f; memset(&f, 0, sizeof(f));
	unsigned seed = 12345;
	int clean = 0;
	uint32_t t = 0;
	while (t < 100000) {
		seed = seed * 1103515245u + 12345u;
		uint16_t frets = (seed >> 16) & FRET_BITS;
		uint32_t len = 20 + ((seed >> 8) % 60);
		hold(&f, frets | DOWN, t, t + len);
		if ((seed >> 4) & 1) { hold(&f, frets, t + len + 1, t + len + 2); hold(&f, frets | DOWN, t + len + 3, t + len + 4); }
		hold(&f, frets, t + len + 5, t + len + 40);
		clean++;
		t += len + 41;
	}
	CHECK(f.strum_count == (uint8_t)clean);
}

/* ---------------------------------------------- atualizacao */
static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }

static void test_crc32(void)
{
	CHECK(crc32_calc(0, (const uint8_t *)"123456789", 9) == 0xCBF43926u);   /* valor padrao do CRC-32 */
	uint32_t c = crc32_calc(0, (const uint8_t *)"1234", 4);
	CHECK(crc32_calc(c, (const uint8_t *)"56789", 5) == 0xCBF43926u);       /* em pedacos da o mesmo */
	CHECK(crc32_calc(0, (const uint8_t *)"", 0) == 0);
}

static void test_parse_offer(void)
{
	uint8_t p[28] = { 'W', 'G', 'U', 'O', '1', '.', '1', '.', '1' };
	put32(p + 20, 512064);
	put32(p + 24, 0xDEADBEEF);
	upd_offer o;
	CHECK(parse_offer(p, 28, &o));
	CHECK(strcmp(o.version, "1.1.1") == 0);
	CHECK(o.size == 512064 && o.crc == 0xDEADBEEF);

	CHECK(!parse_offer(p, 27, &o));               /* tamanho errado */
	p[0] = 'X';
	CHECK(!parse_offer(p, 28, &o));               /* outro pacote */
	p[0] = 'W';
	put32(p + 20, 10);
	CHECK(!parse_offer(p, 28, &o));               /* pequeno demais */
	put32(p + 20, UPD_MAX_SIZE + 1);
	CHECK(!parse_offer(p, 28, &o));               /* grande demais */

	memset(p + 4, 'A', 16);                       /* versao sem zero no fim + caractere estranho */
	p[5] = 0x07;
	put32(p + 20, 1000);
	CHECK(parse_offer(p, 28, &o));
	CHECK(strlen(o.version) == 15);
	CHECK(o.version[1] == '?');
}

static void make_dol(uint8_t *d, uint32_t n)
{
	memset(d, 0, n);
	put32(d + 0x00, 0x100);
	put32(d + 0x48, 0x80004000);
	put32(d + 0x90, n - 0x100);
	put32(d + 0xE0, 0x80004000);
}

static void test_dol_check(void)
{
	static uint8_t d[4096];
	make_dol(d, sizeof(d));
	CHECK(dol_looks_valid(d, sizeof(d)));
	CHECK(!dol_looks_valid(d, 0x80));                          /* curto */
	put32(d + 0xE0, 0x1234);
	CHECK(!dol_looks_valid(d, sizeof(d)));                     /* entrada fora da RAM */
	make_dol(d, sizeof(d));
	put32(d + 0x90, sizeof(d));
	CHECK(!dol_looks_valid(d, sizeof(d)));                     /* secao passa do fim */
	make_dol(d, sizeof(d));
	put32(d + 0x90, 0);
	put32(d + 7 * 4, 0x100); put32(d + 0x48 + 7 * 4, 0x80100000); put32(d + 0x90 + 7 * 4, 16);
	CHECK(!dol_looks_valid(d, sizeof(d)));                     /* so dados, sem texto */

	/* o boot.dol compilado de verdade */
	FILE *f = fopen("..\boot.dol", "rb");
	if (f) {
		static uint8_t big[4 * 1024 * 1024];
		uint32_t n = (uint32_t)fread(big, 1, sizeof(big), f);
		fclose(f);
		CHECK(dol_looks_valid(big, n));
	}
}

int main(void)
{
	test_crc32();
	test_parse_offer();
	test_dol_check();
	test_strum_counts_once();
	test_strum_press_bounce();
	test_strum_release_bounce();
	test_short_strum_is_stretched();
	test_fast_alternate_strumming();
	test_strum_info();
	test_counter_wraps();
	test_fret_release_bounce();
	test_fret_press_is_immediate();
	test_guitar_dropout_kept();
	test_guitar_dropout_no_extra_strum();
	test_apply_calib();
	test_calib_tilt();
	test_build_packet();
	test_long_random_session();
	printf("%d verificacoes, %d falhas\n", checks, fails);
	return fails ? 1 : 0;
}
