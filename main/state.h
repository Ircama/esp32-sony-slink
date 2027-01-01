#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* Structured picture of the amplifier, built from the frames seen on the bus (replies C8/C9/CB).
 * Feeds the web portal (WebSocket) and the MQTT bridge. */
void state_init(void);
void state_feed(const uint8_t *d, size_t n);                 /* call for every received frame */
int  state_audio(void);                                      /* audio / video input codes, -1 unknown */
int  state_video(void);
int  state_mute(void);                                       /* 1 muted, 0 not, -1 unknown */
int  state_power(void);                                      /* 1 on, 0 off/standby, -1 unknown */
void state_set_power(int on);                                /* optimistic update after our own PWRON/PWROFF */
void state_set_listener(void (*cb)(void));                   /* called (from the rx task) after a change */
/* RS-232C (rs232.c): the replies of the amplifier, body = PDC CMD data */
void state_rs232_feed(const uint8_t *body, size_t n);
void state_set_mute(int on);                                 /* after an acknowledged command */
void state_set_db256(int db256);                             /* volume in 1/256 dB */
int  state_db256(void);                                      /* STATE_DB_UNKNOWN when not read yet (always with S-Link) */
#define STATE_DB_UNKNOWN (-1000000)
int  state_sf(void);                                         /* sound field code, -1 unknown */
bool state_preset(int bank, int n, unsigned *f, bool *am, char *name, size_t sz); /* amplifier preset read earlier */
void state_reset(void);                                      /* everything unknown (protocol changed, or the link is gone) */
int  state_input_canon(int code);                            /* input code in the S-Link numbering (RS-232C swaps TV and DSS/SAT) */
size_t state_json(char *buf, size_t sz, int vol_pct, int vol_x10); /* {"t":"state",...} ; volume -1 = unknown; vol_x10 = tenths of a percent */
size_t state_presets_json(char *buf, size_t sz);             /* {"t":"presets","presets":[{"b":1,"n":1,"f":8750,..}]} */
const char *state_input_name(int code);                      /* "TUNER", "MD", ... or NULL */
bool state_tuner(unsigned *f, bool *am, char *name, size_t n); /* tuner now: f (FM 10 kHz units / AM kHz), band, RDS name; false if unknown */
