/*
 * Interface grafica do WiiGuitar Link.
 * Desenha numa imagem RGB 640x480 (0xRRGGBB). Nao depende do libogc,
 * entao o mesmo codigo roda no Wii e na previa do PC (tools/preview.c).
 */
#ifndef UI_H
#define UI_H

#include <stdbool.h>
#include <stdint.h>

#define UI_W 640
#define UI_H_PX 480

/* bits dos botoes (iguais ao pacote de rede) */
enum {
	UB_GREEN = 0, UB_RED, UB_YELLOW, UB_BLUE, UB_ORANGE,
	UB_STRUM_UP, UB_STRUM_DOWN, UB_PLUS, UB_MINUS,
	UB_JOY_UP, UB_JOY_DOWN, UB_JOY_LEFT, UB_JOY_RIGHT,
	UB_WM_A, UB_WM_B, UB_WM_1
};

typedef struct {
	bool present;      /* Wiimote conectado */
	bool guitar;       /* guitarra encaixada */
	int battery;       /* 0-100, ou -1 se desconhecido */
} ui_player;

/* tela de calibragem (1 + 2 no Wiimote) */
enum { CAL_REST = 0, CAL_UP, CAL_WMIN, CAL_WMAX, CAL_DONE };

typedef struct {
	bool active;
	int step;                    /* CAL_* */
	int whammy_raw;              /* 0-255 sem calibragem */
	int rest_pitch, rest_roll;   /* gravados nos passos */
	int up_pitch, up_roll;
	int wmin, wmax;
	/* resultado (calculado no passo CAL_DONE) */
	bool axis_roll;
	int threshold;
	bool small_tilt;             /* diferenca pequena demais: aviso */
	/* calibragem atual em uso */
	bool has;
	int save_result;             /* 0 = nao salvo, 1 = salvo, -1 = erro */
} ui_calib;

/* atualizacao pela rede (o PC oferece um boot.dol novo) */
enum { UPD_NONE = 0, UPD_OFFER, UPD_DOWNLOADING, UPD_DONE, UPD_ERROR };

typedef struct {
	int state;          /* UPD_* */
	char version[16];   /* versao oferecida */
	uint32_t size;      /* bytes */
	int progress;       /* 0-100 */
	char msg[48];       /* erro, ou aviso de sucesso */
} ui_update;

#define APP_VERSION "1.2.1"

/* temas da tela (botao 2 do Wiimote troca) */
enum { THEME_CLASSIC = 0, THEME_PALCO, THEME_PAINEL, THEME_SOFA, THEME_RETRO, THEME_CANAL, THEME_COUNT };
const char *ui_theme_name(int theme);

#define NET_HIST 12   /* segundos de historico da qualidade do Wi-Fi */

typedef struct {
	char wii_ip[16];
	char pc_ip[16];
	bool pc_ok;
	int send_ret;
	uint32_t packets;

	ui_player players[4];
	int sel;           /* jogador mostrado em destaque */

	uint16_t buttons;  /* do jogador em destaque */
	int whammy;        /* 0-255 */
	int pitch, roll;   /* graus */
	bool tilt_on;      /* inclinacao ativa (Star Power) */

	ui_calib calib;
	ui_update update;

	int theme;                 /* THEME_* */
	uint32_t theme_changed_ms; /* mostra o nome do tema por um instante */

	/* estatisticas que o PC manda (receptor 1.2+) */
	bool net_ok;
	uint32_t net_received, net_lost, net_recovered;
	uint16_t net_hist[NET_HIST];   /* perda por segundo, em milesimos (0-1000), mais antigo primeiro */
	int net_hist_n;
	int net_rtt_ms;                  /* ida e volta Wii<->PC (-1 = sem medida) */
	uint32_t net_drops;              /* quedas do Wi-Fi (PC mudo por 2 s e depois voltou) */
	uint32_t net_longest_ms;         /* maior queda */
	int net_last_err;                /* ultimo erro do envio (0 = nenhum) */

	uint32_t now_ms;
} ui_state;

/* Atualiza a "pista" de notas (chamar uma vez por quadro). */
void ui_feed(const ui_state *st);

/* Desenha tudo em fb (UI_W x UI_H_PX pixels 0xRRGGBB). */
void ui_draw(uint32_t *fb, const ui_state *st);

#endif
