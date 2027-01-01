#pragma once
#include <stddef.h>
#include <stdbool.h>

/* RS-232C link to the amplifier (the alternative to S-Link, PROTO RS232): UART through a level converter, one request at a time,
 * periodic status queries because the amplifier never speaks first. docs/RS232.md */
void rs232_start(void);                       /* after the settings and the state are ready */
void rs232_apply(void);                       /* protocol or pins changed: opens or closes the UART, forgets the state */
bool rs232_active(void);                      /* the selected protocol is RS-232C */

/* A command line, already upper case. true = handled (or refused) here; false = not about the amplifier, the caller goes on. */
bool rs232_command(const char *line, char **tok, int nt);
bool rs232_tune(bool am, unsigned f);         /* FM: 10 kHz units, AM: kHz; prints OK / ERR, true = the tuner is there */
/* For FMSCAN (cli.c). f as above; tuned = the "tuned" bit of the status. */
bool rs232_tuner_now(unsigned *f, bool *am, bool *tuned);
bool rs232_scan_next(unsigned *f, bool *tuned);   /* AUTO TUNING+ and wait for the search to stop; false = no answer */
/* One of the 30 presets of the tuner; false = no answer. *have = false when the preset is not available. */
bool rs232_preset_read(int bank, int number, bool *have, unsigned *f, bool *am, char *name, size_t n);
int  rs232_vol_x10(void);                     /* volume as tenths of a percent of the RS232 RANGE, -1 unknown */
