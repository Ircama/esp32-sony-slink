#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* Codec of the "Sony Amplifier/Receiver RS-232C Control Protocol" (docs/RS232.md). No ESP-IDF here: tools/test_sony232.c checks it on a PC.
 * Frame: 02 BC PDC CMD data... CS ; BC = bytes from PDC to the last data byte ; the bytes from BC to CS sum to 0 (mod 256).
 * "body" below means PDC CMD data... */
#define SONY232_STX       0x02
#define SONY232_ACK       0xFD
#define SONY232_NAK       0xFE
#define SONY232_BODY_MAX  40            /* the longest one of the specification is a preset name: 4 + 20 */
#define SONY232_FRAME_MAX (SONY232_BODY_MAX + 3)

enum { SONY232_NONE, SONY232_GOT_FRAME, SONY232_GOT_ACK, SONY232_GOT_NAK, SONY232_BAD };

typedef struct {
    uint8_t st, want, len, sum;
    uint8_t body[SONY232_BODY_MAX];
} sony232_rx_t;

int  sony232_build(uint8_t *out, size_t cap, const uint8_t *body, size_t n);   /* frame length, or -1 */
int  sony232_push(sony232_rx_t *r, uint8_t c);                                 /* SONY232_*: on GOT_FRAME the body is r->body[0..r->len) */
int  sony232_db256(uint8_t hi, uint8_t lo);                                    /* volume word: signed, in 1/256 dB */

const char *sony232_input_name(int code);                                      /* "TUNER", "CD" ... or NULL */
int         sony232_input_code(const char *name);                              /* upper-case name (or alias), -1 unknown */
const char *sony232_sf_name(unsigned code);                                    /* "" when the code has no name */
#define SONY232_SF_MAX 0x2D                                                    /* highest surround code with a name */
size_t sony232_decode(const uint8_t *body, size_t n, char *out, size_t sz);    /* readable comment of a request or reply; 0 = nothing to say */
