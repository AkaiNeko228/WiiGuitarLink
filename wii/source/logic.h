/*
 * Logica pura do lado do Wii (sem libogc): calibragem, filtro da palheta,
 * guitarra que "pisca" no conector e montagem do pacote.
 * Compila tambem no PC para os testes (wii/tests/test_logic.c).
 */
#ifndef LOGIC_H
#define LOGIC_H

#include <stdbool.h>
#include <stdint.h>

#define PROTO_VERSION   2
#define PACKET_V1_SIZE  18
#define PACKET_SIZE     20

#define STRUM_MIN_MS      15   /* palhetada fica "apertada" pelo menos isso */
#define STRUM_RELEASE_MS   8   /* palheta precisa ficar solta isso para valer como solta (anti-repique) */
#define STRUM_CHORD_MS    40   /* trastes apertados ate isso depois da palhetada contam no acorde */
#define FRET_RELEASE_MS   10   /* traste precisa ficar solto isso para valer como solto (contato gasto) */
#define GUITAR_HOLD_MS   200   /* guitarra sumiu por menos que isso = mau contato, mantem o ultimo estado */

#define FLAG_GUITAR     1
#define FLAG_TILTED     2
#define FLAG_CALIBRATED 4

#define STRUM_BITS ((1 << 5) | (1 << 6))   /* UB_STRUM_UP | UB_STRUM_DOWN */
#define FRET_BITS  0x1F
#define WM_BITS    ((1 << 13) | (1 << 14) | (1 << 15))

typedef struct {
	uint16_t buttons;
	uint8_t whammy;       /* calibrado (o que vai para o PC) */
	uint8_t whammy_raw;   /* bruto, para a calibragem */
	uint8_t flags;
	int16_t pitch, roll;
} pad_state;

typedef struct {
	bool has, axis_roll;
	int threshold, sign;
	int wmin, wmax;
} calib_t;

/* estado do filtro de um Wiimote */
typedef struct {
	/* trastes */
	uint8_t frets;             /* trastes filtrados */
	uint8_t fret_releasing;    /* bits soltos aguardando FRET_RELEASE_MS */
	uint32_t fret_release_ms[5];
	/* palheta */
	bool strum_on;
	uint16_t strum_dir;        /* bit da direcao segurada (cima ou baixo) */
	uint32_t strum_press_ms;
	bool strum_releasing;
	uint32_t strum_release_ms;
	uint8_t strum_count;       /* conta palhetadas (o PC recupera as que se perderem na rede) */
	uint8_t strum_info;        /* trastes no momento da ultima palhetada; bit7 = palheta para cima */
	/* mau contato da guitarra */
	bool had_guitar, lost;
	uint32_t lost_ms;
	pad_state last_guitar;
} pad_filter;

void apply_calib(const calib_t *cal, pad_state *st);

/* calibragem: escolhe o eixo e o limite da inclinacao */
typedef struct { int axis_roll, threshold, sign, small_tilt; } tilt_result;
tilt_result calib_tilt(int rest_pitch, int rest_roll, int up_pitch, int up_roll);

/* aplica o filtro sobre a leitura crua (altera st) */
void filter_apply(pad_filter *f, pad_state *st, uint32_t now);

/* monta o pacote v2 (PACKET_SIZE bytes) */
int build_packet(uint8_t *p, int player, const pad_state *st, const pad_filter *f, uint32_t seq);

/* ---------------------------------------------- atualizacao pela rede
 * PC -> Wii (UDP 4242): "WGUO" + versao char[16] + tamanho u32 + crc32 u32 (28 bytes)
 * Wii -> PC (TCP 4244): conecta, manda "WGUG" e recebe exatamente `tamanho` bytes
 * Wii -> PC (UDP 4243): "WGUK" instalado, "WGUN" recusado, "WGUE" + mensagem erro */
#define UPD_PORT        4244
#define UPD_OFFER_SIZE  28
#define UPD_MAX_SIZE    (8 * 1024 * 1024)

typedef struct {
	char version[16];   /* sempre termina com byte zero */
	uint32_t size, crc;
} upd_offer;

uint32_t crc32_calc(uint32_t crc, const uint8_t *p, uint32_t n);   /* comece com crc = 0 */
bool parse_offer(const uint8_t *p, int n, upd_offer *o);
bool dol_looks_valid(const uint8_t *p, uint32_t n);

#endif
