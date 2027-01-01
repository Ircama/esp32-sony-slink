#pragma once
#include <stdbool.h>

/* Persistent settings (NVS namespace "slink"). Everything here survives reboots. */
typedef struct {
    bool ble;               /* UART over BLE GATT (Nordic UART Service) */
    bool web;               /* web portal (HTTP + WebSocket) */
    bool app;               /* WiFi application interface: raw TCP console + MQTT bridge (Home Assistant discovery) */
    uint8_t sleep_mode;     /* switching the board off (power.h SLEEP_*): 0 disabled (default), 1 deep sleep, 2 light sleep */
    uint8_t proto;          /* amplifier link: PROTO_SLINK (default) or PROTO_RS232 */
    int8_t wake_gpio;       /* RS-232C: GPIO pulled low to end the sleep (12 V trigger via optocoupler, button), -1 = none (SLEEP WAKE) */
    int8_t rs_tx, rs_rx;    /* RS-232C: UART pins towards the level converter (RS232 PINS) */
    int8_t rs_dbmin, rs_dbmax; /* RS-232C: the dB values that 0 % and 100 % of the volume stand for (RS232 RANGE) */
    bool rs_bcast;          /* RS-232C: broadcast mode (A0 62), the amplifier reports by itself and is not polled; default off */
    uint8_t rs_poll;        /* RS-232C: seconds between the status queries (the amplifier never speaks first), 0 = off */
    bool eco;               /* low-power profile (default ON): WiFi max modem sleep, CPU 40-80 MHz, reduced TX power */
    char ssid[33];
    char pass[65];
    char host[32];          /* hostname / mDNS name */
    char mqtt_uri[96];      /* mqtt://host[:port] or mqtts://... */
    char mqtt_user[32];
    char mqtt_pass[64];
    unsigned char pad;      /* S-Link pin electrical mode (SLINK_PAD_*) */
    unsigned short vol_up;  /* motorised volume knob: UP steps from minimum to maximum (default 420) */
    unsigned short vol_down;/* DOWN steps from maximum to minimum (default 445) */
    unsigned short vol_margin; /* extra steps when going to an end (default 10) */
    unsigned char txp;      /* WiFi TX power in dBm (2-20), 0 = automatic (11 dBm in eco, 20 otherwise) */
    unsigned char wps;      /* WiFi power save: 0 auto (eco: max modem, else min modem), 1 none, 2 min modem, 3 max modem */
    unsigned char lis;      /* WiFi listen interval in beacons (1-10), 0 = automatic (3 in eco, DTIM otherwise) */
    char title_app[33];     /* web interface: header title (empty = amplifier name) */
    char ble_pass[33];      /* Bluetooth password (BLEPASS): empty = none. The client proves it with sha256("<nonce>:<password>"), the password never travels */
    char ble_name[21];      /* Bluetooth LE name (empty = "S-Link-" + the last two bytes of the BT MAC); BLENAME */
    char title_pwa[33];     /* name of the installed app (PWA manifest), free text (UITITLE NAME "text") */
    uint8_t pwa_src;        /* what names the installed app: 0 header title, 1 page title, 2 the free text above (UITITLE PWA APP|PAGE|NAME) */
    char title_page[33];    /* web interface: page title (tabs, bookmarks) */
    char ota_url[128];      /* firmware update: custom URL of the .bin (empty = latest GitHub release) */
    char ota_token[64];     /* firmware update: optional Bearer token sent to the download server (empty = none) */
    bool ota_push;          /* firmware update: accept images sent from outside (POST /api/ota). OFF by default: nothing is installed unattended */
    bool ota_pull;          /* firmware update: allow the device to download an image, only when the user asks (OTA UPDATE / portal button). ON by default */
    char ota_pass[33];      /* firmware update: optional password for the push upload (POST /api/ota); empty = no password */
    bool slinke;            /* Slink-e serial protocol on TCP port 2325 (programs written for the Nirvis Slink-e). OFF by default */
    bool https;             /* HTTPS web portal on port 443 with a certificate from the device's own CA (tls.c). OFF by default */
    bool hue;               /* Philips Hue "bridge" (hue.c): the amplifier as a dimmable light for Alexa / Hue apps: on-off = power, brightness = volume. OFF by default */
    uint8_t hue_max;        /* ... volume at 100 % brightness, percent of the knob travel (default 30): the cap */
    char hue_name[33];      /* ... name of the light (empty = "Amplificatore") */
    bool matter;            /* Matter (matter.cpp, only in the esp32s3-matter build): the amplifier as a dimmable light for Google Home / Apple Home ... OFF by default */
    uint8_t matter_max;     /* ... volume at 100 % level, percent of the knob travel (default 30): the cap */
    char matter_name[33];   /* ... name shown by the ecosystem app (empty = "Amplificatore") */
    uint32_t matter_pass;   /* ... setup passcode: random, made at the first start (never the well-known test code) */
    uint16_t matter_disc;   /* ... 12-bit discriminator, random */
    uint16_t oplog_depth;   /* functional log (oplog.c): events kept, 0 = off (default 2000 with PSRAM, 100 without) */
    uint8_t oplog_mask;     /* ... what is recorded (OPC_* bits of oplog.h; default all) */
    bool slinke_tx;         /* ... and they may send to the bus (otherwise the connection is a read-only monitor). OFF by default */
} settings_t;

enum { PROTO_SLINK = 0, PROTO_RS232 = 1 };

extern settings_t g_set;
#define NET_WANTED (g_set.web || g_set.app || g_set.slinke || g_set.hue)   /* something that needs the WiFi is on */

void settings_load(void);                 /* fills g_set from NVS (defaults if absent); NVS must be initialised */
void settings_save(void);                 /* writes g_set to NVS */
