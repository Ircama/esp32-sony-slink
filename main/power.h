#pragma once

/* Switching the board off (SLEEP, the "Spegni" button): it sleeps until the S-Link line is pulled low. Disabled by default. */
enum { SLEEP_DISABLED = 0,
       SLEEP_DEEP = 1,      /* a few uA for the chip; the wake-up is a restart, so the frame that wakes it is lost */
       SLEEP_LIGHT = 2 };   /* the RAM is kept and the wake-up takes under a millisecond: the first frame may be decoded; more current */

int power_wake_gpio(void);                  /* the pin that ends the sleep: the S-Link one, with RS-232C the SLEEP WAKE one (-1 = none) */
const char *power_sleep_name(int mode);     /* "OFF" / "DEEP" / "LIGHT" */
/* Puts the board to sleep (the mode in the settings) about 1.5 s from now, so that the answer reaches who asked.
 * NULL = it will; else why it cannot. */
const char *power_sleep(void);
