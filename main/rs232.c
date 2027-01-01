/* RS-232C link to a Sony amplifier / receiver: see rs232.h, sony232.h and docs/RS232.md.
 * The command names are the same as with S-Link, so the web portal, MQTT, Hue and Matter work with both. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "rs232.h"
#include "sony232.h"
#include "settings.h"
#include "state.h"
#include "slink.h"
#include "cli.h"
#include "net.h"
#include "mem.h"


#define PORT        UART_NUM_1
#define REPLY_MS    600              /* the specification: the amplifier answers within 500 ms */
#define CRLF        "\r\n"

enum { R_ACK, R_NAK, R_DATA, R_NOEXEC, R_NOFUNC, R_TIMEOUT, R_BADSUM, R_OFF };

static SemaphoreHandle_t s_mtx;      /* one request at a time (command worker and poll task) */
static TaskHandle_t s_task;
static bool s_open;
static uint8_t s_zone;               /* 0 main, 1 second, 2 third room */
static uint8_t s_sf_last = 1;        /* the field "SF ON" goes back to */
static int s_dead;                   /* queries in a row without an answer */
static bool s_bc_ok;                 /* the amplifier has accepted the broadcast mode: it is listened to, not polled */
static sony232_rx_t s_idle;          /* frame arriving between two requests (broadcast mode); under s_mtx */
static struct { uint32_t sent, data, ack, nak, refused, timeout, bad, bcast; } s_cnt;

bool rs232_active(void) { return g_set.proto == PROTO_RS232; }

static const char *why(int r)
{
    static const char *const t[] = { "acknowledged", "refused (NAK): the amplifier has no such command, or does not accept it now (in standby only power-on and status)", "answered",
        "not executable now", "the amplifier has no such function", "no answer (cable, level converter, pins, amplifier model?)", "corrupted answer", "the serial port is not open" };
    return t[r];
}

static void hexline(const char *dir, const uint8_t *f, int n, const uint8_t *body, size_t bn)
{
    char line[8 + 3 * SONY232_FRAME_MAX + 140];
    int k = snprintf(line, sizeof line, "%s", dir);
    for (int i = 0; i < n; i++) k += snprintf(line + k, sizeof line - k, " %02X", f[i]);
    char dec[120];
    if (cli_decode_on() && body && sony232_decode(body, bn, dec, sizeof dec)) snprintf(line + k, sizeof line - k, "   ; %s", dec);
    cli_out("%s" CRLF, line);
}

/* Status and volume replies carry the zone they are about. */
static bool other_zone(const uint8_t *b, size_t n, uint8_t zone)
{
    return n >= 3 && b[0] == 0xA8 && (b[1] == 0x82 || b[1] == 0x92) && b[2] != zone;
}

/* A frame the amplifier sent by itself (broadcast mode). Under s_mtx. */
static void unsolicited(const sony232_rx_t *r)
{
    s_cnt.bcast++;
    s_dead = 0;
    if (cli_decode_on()) {
        uint8_t f[SONY232_FRAME_MAX];
        const int n = sony232_build(f, sizeof f, r->body, r->len);
        hexline("RX", f, n, r->body, r->len);
    }
    if (!other_zone(r->body, r->len, s_zone)) state_rs232_feed(r->body, r->len);   /* the state is the one of the chosen zone */
}

/* Reads what has arrived on its own. Under s_mtx. */
static void listen(void)
{
    uint8_t c;
    while (uart_read_bytes(PORT, &c, 1, 0) == 1)
        if (sony232_push(&s_idle, c) == SONY232_GOT_FRAME) unsolicited(&s_idle);
}

/* Sends PDC CMD data... and waits for the answer. rx receives the reply body (R_DATA, R_NOEXEC, R_NOFUNC). The data of the
 * reply are applied to the state here. verbose = print TX / RX lines (commands; the periodic queries are silent). */
static int xfer(const uint8_t *body, size_t n, sony232_rx_t *rx, bool verbose)
{
    uint8_t f[SONY232_FRAME_MAX];
    sony232_rx_t local;
    if (!rx) rx = &local;
    const int len = sony232_build(f, sizeof f, body, n);
    if (len < 0) return R_BADSUM;
    if (!s_mtx) return R_OFF;                        /* a command typed before rs232_start() */
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (!s_open) { xSemaphoreGive(s_mtx); return R_OFF; }
    memset(rx, 0, sizeof *rx);
    if (s_bc_ok) listen();                           /* what is already here is not lost */
    uart_flush_input(PORT);
    memset(&s_idle, 0, sizeof s_idle);
    uart_write_bytes(PORT, f, (size_t)len);          /* one write: no gap between the bytes (the limit is 10 ms) */
    uart_wait_tx_done(PORT, pdMS_TO_TICKS(100));
    s_cnt.sent++;
    if (verbose) hexline("TX", f, len, body, n);
    int res = R_TIMEOUT;
    const int64_t end = esp_timer_get_time() + REPLY_MS * 1000LL;
    while (res == R_TIMEOUT && esp_timer_get_time() < end) {
        uint8_t c;
        if (uart_read_bytes(PORT, &c, 1, pdMS_TO_TICKS(20) ? pdMS_TO_TICKS(20) : 1) != 1) continue;
        switch (sony232_push(rx, c)) {
        case SONY232_GOT_ACK: res = R_ACK; break;
        case SONY232_GOT_NAK: res = R_NAK; break;
        case SONY232_BAD: res = R_BADSUM; break;
        case SONY232_GOT_FRAME:
            /* the reply carries the request's product code + 8 and, except for the two error replies, its command */
            if (rx->len >= 2 && rx->body[0] == (body[0] | 0x08) && (rx->body[1] == body[1] || rx->body[1] == 0x0E || rx->body[1] == 0x0F)
                && !(n >= 3 && other_zone(rx->body, rx->len, body[2])))
                res = rx->body[1] == 0x0E ? R_NOEXEC : rx->body[1] == 0x0F ? R_NOFUNC : R_DATA;
            else if (s_bc_ok) unsolicited(rx);       /* something else it had to say meanwhile */
            break;
        default: break;
        }
    }
    switch (res) {
    case R_ACK: s_cnt.ack++; break;
    case R_NAK: s_cnt.nak++; break;
    case R_DATA: s_cnt.data++; break;
    case R_NOEXEC: case R_NOFUNC: s_cnt.refused++; break;
    case R_TIMEOUT: s_cnt.timeout++; break;
    default: s_cnt.bad++; break;
    }
    if (verbose) {
        if (res == R_ACK || res == R_NAK) { uint8_t a = res == R_ACK ? SONY232_ACK : SONY232_NAK; hexline("RX", &a, 1, NULL, 0); }
        else if (res == R_DATA || res == R_NOEXEC || res == R_NOFUNC) {
            uint8_t rf[SONY232_FRAME_MAX];
            int rl = sony232_build(rf, sizeof rf, rx->body, rx->len);
            hexline("RX", rf, rl, rx->body, rx->len);
        }
    }
    xSemaphoreGive(s_mtx);
    if (res == R_TIMEOUT) { if (++s_dead == 3) { state_reset(); cli_out("RS-232C: the amplifier does not answer" CRLF); } }
    else s_dead = 0;
    if (res == R_DATA) state_rs232_feed(rx->body, rx->len);
    return res;
}

/* ---- queries ---- */
static int q_status(bool v) { uint8_t b[3] = {0xA0, 0x82, s_zone}; return xfer(b, 3, NULL, v); }
static int q_volume(bool v) { uint8_t b[4] = {0xA0, 0x92, s_zone, 0x01}; return xfer(b, 4, NULL, v); }
static int q_sf(bool v)     { uint8_t b[2] = {0xA3, 0x82}; return xfer(b, 2, NULL, v); }
static int q_tuner(bool v)  { uint8_t b[2] = {0xA1, 0x82}; return xfer(b, 2, NULL, v); }
static int q_model(bool v)  { uint8_t b[3] = {0xA0, 0xA0, 0x00}; return xfer(b, 3, NULL, v); }   /* not in the specification */

static void refresh(bool verbose)
{
    const int r = q_status(verbose);
    if (r == R_TIMEOUT || r == R_OFF || state_power() != 1) return;
    q_volume(verbose);
    q_sf(verbose);
    if (state_sf() > 0 && state_sf() < 0x7F) s_sf_last = (uint8_t)state_sf();
    if (state_audio() == 0x00 || verbose) q_tuner(verbose);
}

/* The name of the preset the tuner is on: there is no query for the RDS name. Asked once per station. */
static void preset_name(void)
{
    static unsigned asked;
    char n[12]; unsigned f; bool am;
    if (state_power() != 1 || state_audio() != 0x00 || !state_tuner(&f, &am, n, sizeof n)) return;
    if (n[0] || (s_bc_ok && f == asked)) return;
    asked = f;
    sony232_rx_t r; uint8_t b[2] = {0xA1, 0x82};
    if (xfer(b, 2, &r, false) == R_DATA && r.len >= 7 && r.body[3] >= 1 && r.body[3] <= 10 && !(r.body[2] & 0x80)) {
        uint8_t q[4] = {0xA1, 0xA4, r.body[2], r.body[3]};
        xfer(q, 4, NULL, false);
    }
}

static bool broadcast_set(bool on, bool verbose)
{
    const uint8_t b[3] = {0xA0, 0x62, on};
    return xfer(b, 3, NULL, verbose) == R_ACK;
}

/* Normally the amplifier sends nothing by itself: what is changed with its knobs or its remote is only seen by asking.
 * With RS232 BROADCAST ON, once the amplifier has accepted the mode and while it is on, the port is only listened to.
 * In standby it is polled again (it accepts little there), and the mode is set again when it comes back on. */
static void poll_task(void *arg)
{
    (void)arg;
    unsigned round = 0;
    for (;;) {
        const unsigned s = g_set.rs_poll;
        if (s_bc_ok && g_set.rs_bcast && rs232_active() && state_power() == 1) {
            const bool k = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100)) != 0;
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            if (s_open) listen();
            xSemaphoreGive(s_mtx);
            if (k) { vTaskDelay(pdMS_TO_TICKS(250)); refresh(false); }    /* after a command: read its effect once */
            preset_name();
            continue;
        }
        s_bc_ok = false;
        const bool kicked = ulTaskNotifyTake(pdTRUE, s && rs232_active() ? pdMS_TO_TICKS(s * 1000) : portMAX_DELAY) != 0;
        if (kicked) vTaskDelay(pdMS_TO_TICKS(250));      /* a command has just been accepted: let it take effect */
        if (!rs232_active()) continue;
        if (s_dead >= 3 && !kicked && (round++ & 3)) continue;       /* nobody answers: ask less often */
        refresh(false);
        preset_name();
        if (g_set.rs_bcast && state_power() == 1) s_bc_ok = broadcast_set(true, false);
    }
}

static void kick(void) { if (s_task) xTaskNotifyGive(s_task); }

/* ---- port ---- */
static bool pins_ok(int tx, int rx)
{
    return tx >= 0 && rx >= 0 && tx != rx && GPIO_IS_VALID_OUTPUT_GPIO(tx) && GPIO_IS_VALID_GPIO(rx) && tx != slink_get_gpio() && rx != slink_get_gpio();
}

static void port_close(void)
{
    if (!s_open) return;
    uart_driver_delete(PORT);
    gpio_reset_pin(g_set.rs_tx >= 0 ? g_set.rs_tx : 0);
    s_open = false;
}

static bool port_open(void)
{
    if (!pins_ok(g_set.rs_tx, g_set.rs_rx)) return false;
    const uart_config_t c = { .baud_rate = 9600, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
                              .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT };
    if (uart_driver_install(PORT, 256, 0, 0, NULL, 0) != ESP_OK) return false;
    if (uart_param_config(PORT, &c) != ESP_OK || uart_set_pin(PORT, g_set.rs_tx, g_set.rs_rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        uart_driver_delete(PORT);
        return false;
    }
    gpio_pullup_en(g_set.rs_rx);                     /* nothing connected = idle line, not noise */
    s_open = true;
    return true;
}

void rs232_apply(void)
{
    if (!s_mtx) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    port_close();
    const bool ok = !rs232_active() || port_open();
    xSemaphoreGive(s_mtx);
    s_dead = 0;
    s_zone = 0;
    s_bc_ok = false;
    memset(&s_cnt, 0, sizeof s_cnt);
    state_reset();
    if (!ok) cli_out("ERR rs232: cannot open the port on TX=%d RX=%d (RS232 PINS <tx> <rx>)" CRLF, g_set.rs_tx, g_set.rs_rx);
    if (rs232_active() && !s_task) mem_task(poll_task, "slink_232", mem_stack(6144, 4096), NULL, 4, &s_task);
    kick();
}

void rs232_start(void)
{
    s_mtx = xSemaphoreCreateMutex();
    if (rs232_active()) rs232_apply();
}

/* ---- volume: the amplifier works in dB, the rest of the firmware in percent of a range the user chooses ---- */
int rs232_vol_x10(void)
{
    const int db = state_db256();
    if (db == STATE_DB_UNKNOWN) return -1;
    const int lo = g_set.rs_dbmin * 256, hi = g_set.rs_dbmax * 256;
    if (db <= lo) return 0;
    if (db >= hi) return 1000;
    return (int)(((long)(db - lo) * 1000 + (hi - lo) / 2) / (hi - lo));
}

/* set commands: returns true on ACK, else prints the ERR line */
static bool set_cmd(const uint8_t *b, size_t n)
{
    const int r = xfer(b, n, NULL, true);
    if (r == R_ACK) { kick(); return true; }
    cli_out("ERR %s" CRLF, why(r));
    return false;
}

static void done(const uint8_t *b, size_t n) { if (set_cmd(b, n)) cli_out("OK" CRLF); }

static void set_db(double db)
{
    if (db < -127.5) db = -127.5;
    if (db > 24.0) db = 24.0;
    const int v = (int)lround(db * 2.0) * 128;       /* half-dB steps */
    const uint8_t b[6] = {0xA0, 0x52, s_zone, 0x01, (uint8_t)((unsigned)v >> 8), (uint8_t)v};
    if (!set_cmd(b, 6)) return;
    state_set_db256(v);
    cli_out("OK volume %.1f dB" CRLF, v / 256.0);
}

static void volume(char **tok, int nt)
{
    const char *a = tok[1];
    if (!strcmp(a, "POS")) {
        if (q_volume(true) == R_DATA) cli_out("OK volume %.1f dB (%.1f %% of %d..%d dB)" CRLF, state_db256() / 256.0, rs232_vol_x10() / 10.0, g_set.rs_dbmin, g_set.rs_dbmax);
        else cli_out("ERR volume not readable (amplifier off?)" CRLF);
    } else if (!strcmp(a, "MIN") || !strcmp(a, "QMIN")) set_db(g_set.rs_dbmin);
    else if (!strcmp(a, "MAX")) set_db(g_set.rs_dbmax);
    else if (!strcmp(a, "SET") && nt > 2) {
        double p = atof(tok[2]);
        if (p < 0) p = 0;
        if (p > 100) p = 100;
        set_db(g_set.rs_dbmin + p * (g_set.rs_dbmax - g_set.rs_dbmin) / 100.0);
    } else if (!strcmp(a, "DB") && nt > 2) {
        char *e; double db = strtod(tok[2], &e);
        if (e == tok[2] || *e) cli_out("ERR usage: VOL DB <dB>" CRLF);
        else set_db(db);
    } else if (!strcmp(a, "UP") || !strcmp(a, "DOWN") || !strcmp(a, "DN")) {
        int n = nt > 2 ? atoi(tok[2]) : 1;
        if (n < 1) n = 1;
        if (n > 60) n = 60;                          /* 30 dB at most in one command */
        const bool up = a[0] == 'U';
        const uint8_t b[6] = {0xA0, 0x52, s_zone, 0x02, up ? 0x00 : 0xFF, up ? 0x01 : 0xFF};
        int i = 0, r = R_ACK;
        while (i < n && (r = xfer(b, 6, NULL, n == 1)) == R_ACK) i++;
        q_volume(false);
        if (r != R_ACK) cli_out("ERR %s (%d of %d steps done)" CRLF, why(r), i, n);
        else cli_out("OK %d x volume %s" CRLF, n, up ? "UP" : "DOWN");
    } else cli_out("ERR usage: VOL UP|DOWN [1-60] | SET <0-100> | DB <dB> | MIN | MAX | POS" CRLF);
}

/* ---- tuner ---- */
/* The tuner is on the frequency asked for? */
static bool tuned_to(bool am, unsigned f, unsigned *now, bool *nam)
{
    char nm[12];
    vTaskDelay(pdMS_TO_TICKS(1000));
    return q_tuner(true) == R_DATA && state_tuner(now, nam, nm, sizeof nm) && *now == f && *nam == am;
}

bool rs232_tune(bool am, unsigned f)
{
    unsigned now = 0; bool nam = false;
    /* DIRECT TUNING (A1 43 band frequency), of Sony's 2009/10 protocol sheet. */
    const uint8_t dt[5] = {0xA1, 0x43, am, (uint8_t)(f >> 8), (uint8_t)f};
    const int r = xfer(dt, 5, NULL, true);
    if (r == R_ACK && tuned_to(am, f, &now, &nam)) { cli_out("OK tuned" CRLF); return true; }
    if (r == R_TIMEOUT || r == R_OFF) { cli_out("ERR %s" CRLF, why(r)); return false; }
    /* Older models: the keys of the remote (band, DIRECT, digits). Not tried on hardware, hence the read-back. */
    const uint8_t band[2] = {0xA1, am ? 0x1F : 0x20}, direct[2] = {0xA1, 0x1D};
    char d[8];
    snprintf(d, sizeof d, "%u", f);
    if (!set_cmd(band, 2)) return false;
    vTaskDelay(pdMS_TO_TICKS(300));
    if (!set_cmd(direct, 2)) return false;
    for (const char *p = d; *p; p++) {
        const uint8_t k[2] = {0xA1, (uint8_t)(0x10 + (*p - '0'))};
        vTaskDelay(pdMS_TO_TICKS(150));
        if (!set_cmd(k, 2)) return false;
    }
    if (tuned_to(am, f, &now, &nam)) { cli_out("OK tuned" CRLF); return true; }
    cli_out("ERR the tuner is not on the requested frequency (it reports %u %s): direct tuning over RS-232C may need another key sequence on this model" CRLF, now, nam ? "kHz" : "x10 kHz");
    return false;
}

/* The tuner status itself, for the scan: the "tuning" bits (0x30) are set while it searches. */
static bool tuner_raw(unsigned *f, uint8_t *st)
{
    sony232_rx_t r;
    const uint8_t b[2] = {0xA1, 0x82};
    if (xfer(b, 2, &r, false) != R_DATA || r.len < 7) return false;
    *st = r.body[4];
    *f = (unsigned)(r.body[5] << 8 | r.body[6]);
    return true;
}

bool rs232_tuner_now(unsigned *f, bool *am, bool *tuned)
{
    uint8_t st;
    if (!tuner_raw(f, &st)) return false;
    *am = (st & 7) != 0;
    *tuned = (st & 0x40) != 0;
    return true;
}

bool rs232_scan_next(unsigned *f, bool *tuned)
{
    const uint8_t b[2] = {0xA1, 0x07};
    if (xfer(b, 2, NULL, false) != R_ACK) return false;
    uint8_t st = 0;
    const int64_t end = esp_timer_get_time() + 60LL * 1000000;
    do {
        vTaskDelay(pdMS_TO_TICKS(600));
        if (!tuner_raw(f, &st)) return false;
    } while ((st & 0x30) && esp_timer_get_time() < end);
    *tuned = (st & 0x40) != 0;
    return !(st & 0x30);
}

bool rs232_preset_read(int bank, int nn, bool *have, unsigned *f, bool *am, char *name, size_t n)
{
    uint8_t q[4] = {0xA1, 0xA3, (uint8_t)bank, (uint8_t)nn};
    const int r = xfer(q, 4, NULL, false);
    *have = false;
    if (r == R_TIMEOUT || r == R_NAK || r == R_OFF) return false;
    if (r != R_DATA) return true;
    q[1] = 0xA4;
    xfer(q, 4, NULL, false);
    *have = state_preset(bank, nn, f, am, name, n);
    return true;
}

static void presets(int only)
{
    int shown = 0;
    for (int bank = 1; bank <= 3; bank++) {
        if (only && bank != only) continue;
        for (int nn = 1; nn <= 10; nn++) {
            uint8_t q[4] = {0xA1, 0xA3, (uint8_t)bank, (uint8_t)nn};
            const int r = xfer(q, 4, NULL, false);
            if (r == R_TIMEOUT || r == R_NAK || r == R_OFF) { cli_out("ERR presets: %s" CRLF, why(r)); return; }
            if (r != R_DATA) { cli_out("%d/%-2d  (not available)" CRLF, bank, nn); continue; }
            q[1] = 0xA4;
            xfer(q, 4, NULL, false);
            unsigned f; bool am; char nm[12];
            if (!state_preset(bank, nn, &f, &am, nm, sizeof nm)) continue;
            if (am) cli_out("%d/%-2d  AM %4u kHz  %s" CRLF, bank, nn, f, nm[0] ? nm : "-");
            else cli_out("%d/%-2d  FM %3u.%02u MHz  %s" CRLF, bank, nn, f / 100, f % 100, nm[0] ? nm : "-");
            shown++;
        }
    }
    cli_out("OK %d presets read" CRLF, shown);
}

static void tuner(const char *a)
{
    static const struct { const char *n; uint8_t c; } k[] = {
        {"SCAN+", 0x07}, {"SCAN-", 0x08}, {"STOP", 0x09}, {"PRESET+", 0x0B}, {"PRESET-", 0x0C}, {"UP", 0x05}, {"DOWN", 0x06}, {"AM", 0x1F}, {"FM", 0x20} };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (!strcmp(a, k[i].n)) { const uint8_t b[2] = {0xA1, k[i].c}; done(b, 2); return; }
    cli_out("ERR TUNER FM|AM|SCAN+|SCAN-|STOP|UP|DOWN|PRESET+|PRESET- (no mono / stereo command in RS-232C)" CRLF);
}

static void soundfield(char **tok, int nt)
{
    static const struct { const char *n; uint8_t c; } k[] = {
        {"-", 0x08}, {"+", 0x09}, {"AFD", 0x10}, {"2CH", 0x11}, {"DIRECT", 0x12}, {"MULTI1", 0x13}, {"MULTI2", 0x14} };
    if (nt < 2) { cli_out("ERR usage: SF ON|OFF|<code 0-255>|+|-|AFD|2CH|DIRECT|MULTI1|MULTI2" CRLF); return; }
    const char *a = tok[1];
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (!strcmp(a, k[i].n)) { const uint8_t b[2] = {0xA3, k[i].c}; done(b, 2); return; }
    long n;
    if (!strcmp(a, "ON")) n = s_sf_last;
    else if (!strcmp(a, "OFF")) n = 0;
    else { char *e; n = strtol(a, &e, !strncmp(a, "0X", 2) ? 16 : 10); if (e == a || *e || n < 0 || n > 255) { cli_out("ERR sound field code 0-255 (decimal, or 0x..)" CRLF); return; } }
    if (n > 0 && n < 0x7F) s_sf_last = (uint8_t)n;
    const uint8_t b[3] = {0xA3, 0x42, (uint8_t)n};
    done(b, 3);
}

/* "A0 82 00": the body of a frame (02, length and checksum are added); a complete valid frame is accepted too. */
static bool raw(const char *line)
{
    uint8_t d[SONY232_FRAME_MAX];
    size_t n = 0;
    const char *p = line;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p) break;
        char *end;
        unsigned long v = strtoul(p, &end, 16);
        if (end == p || end - p > 2 || v > 0xFF || (*end && *end != ' ' && *end != ',')) return false;
        if (n >= sizeof d) { cli_out("ERR frame too long" CRLF); return true; }
        d[n++] = (uint8_t)v;
        p = end;
    }
    const uint8_t *body = d;
    if (n && d[0] == SONY232_STX) {
        uint8_t sum = 0;
        for (size_t i = 1; i < n; i++) sum = (uint8_t)(sum + d[i]);
        if (n < 5 || d[1] != n - 3 || sum) { cli_out("ERR wrong length or checksum (or send only the bytes after the length, without the checksum)" CRLF); return true; }
        body = d + 2;
        n -= 3;
    }
    if (n < 2 || n > SONY232_BODY_MAX) { cli_out("ERR a frame needs at least the product code and the command, e.g. A0 82 00" CRLF); return true; }
    const int r = xfer(body, n, NULL, true);
    if (r == R_ACK || r == R_DATA) { cli_out("OK" CRLF); kick(); }
    else cli_out("ERR %s" CRLF, why(r));
    return true;
}

/* ---- PROTO and RS232: the settings, available with both protocols ---- */
static void changed(void)
{
    settings_save();
    rs232_apply();
    net_notify_state();
}

static void cmd_proto(char **tok, int nt)
{
    if (nt > 1) {
        int p = !strcmp(tok[1], "SLINK") || !strcmp(tok[1], "S-LINK") ? PROTO_SLINK : !strcmp(tok[1], "RS232") || !strcmp(tok[1], "RS-232") || !strcmp(tok[1], "RS232C") || !strcmp(tok[1], "RS-232C") ? PROTO_RS232 : -1;
        if (p < 0) { cli_out("ERR usage: PROTO [SLINK|RS232]" CRLF); return; }
        if (p != g_set.proto) { g_set.proto = (uint8_t)p; changed(); }
        cli_out("OK PROTO %s (saved, persistent)" CRLF, p == PROTO_RS232 ? "RS232" : "SLINK");
    } else cli_out("PROTO %s - link to the amplifier. Usage: PROTO SLINK|RS232" CRLF, rs232_active() ? "RS232" : "SLINK");
}

static void cmd_rs232(char **tok, int nt)
{
    const char *a = nt > 1 ? tok[1] : "";
    if (!strcmp(a, "PINS") && nt > 3) {
        const int tx = atoi(tok[2]), rx = atoi(tok[3]);
        if (!pins_ok(tx, rx)) { cli_out("ERR invalid pins (two different GPIOs, not the S-Link one)" CRLF); return; }
        if (s_open) { xSemaphoreTake(s_mtx, portMAX_DELAY); port_close(); xSemaphoreGive(s_mtx); }   /* close the old pins before forgetting them */
        g_set.rs_tx = (int8_t)tx; g_set.rs_rx = (int8_t)rx;
        changed();
        cli_out("OK RS232 PINS tx=%d rx=%d (saved)" CRLF, tx, rx);
    } else if (!strcmp(a, "RANGE") && nt > 3) {
        const int lo = atoi(tok[2]), hi = atoi(tok[3]);
        if (lo < -127 || hi > 24 || lo >= hi) { cli_out("ERR usage: RS232 RANGE <min dB -127..> <max dB ..24>" CRLF); return; }
        g_set.rs_dbmin = (int8_t)lo; g_set.rs_dbmax = (int8_t)hi;
        settings_save();
        net_notify_state();
        cli_out("OK RS232 RANGE %d..%d dB = volume 0..100 %% (saved)" CRLF, lo, hi);
    } else if (!strcmp(a, "POLL") && nt > 2) {
        const int s = atoi(tok[2]);
        if (s < 0 || s > 60) { cli_out("ERR usage: RS232 POLL <seconds 0-60>, 0 = off" CRLF); return; }
        g_set.rs_poll = (uint8_t)s;
        settings_save();
        kick();
        cli_out("OK RS232 POLL %d s (saved)" CRLF, s);
    } else if (!strcmp(a, "BROADCAST") && nt > 2 && (!strcmp(tok[2], "ON") || !strcmp(tok[2], "OFF"))) {
        const bool on = tok[2][1] == 'N';
        g_set.rs_bcast = on;
        settings_save();
        bool said = false;
        if (s_open) said = broadcast_set(on, true);
        s_bc_ok = on && said;
        kick();
        net_notify_state();
        cli_out("OK RS232 BROADCAST %s (saved)%s" CRLF, on ? "ON" : "OFF", on && !said ? " - not accepted yet: polling until it is" : "");
    } else if (!strcmp(a, "TEST")) {
        /* wiring check with the converter's RS-232 output wired back to its input (DB9 pins 2-3), amplifier unplugged */
        if (!s_open) { cli_out("ERR the port is not open (PROTO RS232 first)" CRLF); return; }
        static const uint8_t t[4] = {0x55, 0xAA, 0x00, 0x7E};
        uint8_t got[4] = {0};
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        uart_flush_input(PORT);
        uart_write_bytes(PORT, t, sizeof t);
        const int n = uart_read_bytes(PORT, got, sizeof got, pdMS_TO_TICKS(200));
        xSemaphoreGive(s_mtx);
        if (n == 4 && !memcmp(t, got, 4)) cli_out("OK RS232 loopback: what is sent comes back (pins and converter are fine)" CRLF);
        else cli_out("ERR RS232 loopback: %d of 4 bytes came back (jumper DB9 2-3 in place?)" CRLF, n < 0 ? 0 : n);
    } else if (!a[0]) {
        cli_out("RS232 tx=%d rx=%d 9600 8N1, port %s, volume range %d..%d dB, status query every %u s, zone %u" CRLF
                "RS232 sent=%lu data=%lu ack=%lu nak=%lu refused=%lu timeout=%lu corrupted=%lu broadcast=%lu" CRLF
                "RS232 broadcast mode %s" CRLF
                "OK usage: RS232 PINS <tx> <rx> | RANGE <min> <max> | POLL <s> | BROADCAST ON|OFF | TEST" CRLF,
                g_set.rs_tx, g_set.rs_rx, s_open ? "open" : "closed", g_set.rs_dbmin, g_set.rs_dbmax, (unsigned)g_set.rs_poll, s_zone + 1u,
                (unsigned long)s_cnt.sent, (unsigned long)s_cnt.data, (unsigned long)s_cnt.ack, (unsigned long)s_cnt.nak, (unsigned long)s_cnt.refused,
                (unsigned long)s_cnt.timeout, (unsigned long)s_cnt.bad, (unsigned long)s_cnt.bcast,
                !g_set.rs_bcast ? "off (polling)" : s_bc_ok ? "on (listening)" : "requested, not accepted yet (polling)");
    } else cli_out("ERR usage: RS232 | RS232 PINS <tx> <rx> | RANGE <min> <max> | POLL <s> | BROADCAST ON|OFF | TEST" CRLF);
}

static bool one_of(const char *s, const char *const *list)
{
    for (; *list; list++) if (!strcmp(s, *list)) return true;
    return false;
}

bool rs232_command(const char *line, char **tok, int nt)
{
    const char *c = tok[0];
    if (!strcmp(c, "PROTO")) { cmd_proto(tok, nt); return true; }
    if (!strcmp(c, "RS232")) { cmd_rs232(tok, nt); return true; }
    if (!rs232_active()) return false;

    /* things only S-Link has (or whose RS-232C command is not known) */
    static const char *const no[] = { "EQ", "EQCURVE", "REAR", "SUB", "BAL", "DRC", "LFE", "INPUTS", "SETUP", "NAME",
        "SLINKE", "SLINKETX", NULL };
    if (one_of(c, no) && !(!strcmp(c, "SLINKE") && nt < 2) ) { cli_out("ERR %s is not available with RS-232C" CRLF, c); return true; }

    if (!strcmp(c, "FMSCAN")) return false;          /* cli.c: it keeps the station table */

    if (!strcmp(c, "STATUS")) {
        const int r = q_status(true);
        if (r == R_DATA) { if (state_power() == 1) { q_volume(true); q_sf(true); q_tuner(true); } cli_out("OK status requested" CRLF); }
        else cli_out("ERR %s" CRLF, why(r));
    } else if (!strcmp(c, "PWRON") || !strcmp(c, "PWROFF")) {
        const bool on = c[3] == 'O' && c[4] == 'N';
        const uint8_t b[4] = {0xA0, 0x60, s_zone, on};
        if (set_cmd(b, 4)) { state_set_power(on); cli_out("OK" CRLF); }
    } else if (!strcmp(c, "ALLOFF")) {
        bool ok = false;
        for (uint8_t z = 0; z < 3; z++) { const uint8_t b[4] = {0xA0, 0x60, z, 0}; if (xfer(b, 4, NULL, true) == R_ACK) ok = true; }
        if (ok) { state_set_power(0); kick(); cli_out("OK all off (the three zones)" CRLF); } else cli_out("ERR no zone acknowledged the power off" CRLF);
    } else if (!strcmp(c, "MUTE") || !strcmp(c, "UNMUTE")) {
        const bool on = c[0] == 'M';
        const uint8_t b[4] = {0xA0, 0x53, s_zone, on};
        if (set_cmd(b, 4)) { state_set_mute(on); cli_out("OK" CRLF); }
    } else if (!strcmp(c, "VOLUP") || !strcmp(c, "VOLDN")) {
        char u[] = "UP", d[] = "DOWN", v[] = "VOL";
        char *t[2] = {v, c[3] == 'U' ? u : d};
        volume(t, 2);
    } else if (!strcmp(c, "VOL") && nt > 1) volume(tok, nt);
    else if (!strcmp(c, "INPUT") && nt > 1) {
        const bool av = !strcmp(tok[1], "AV") && nt > 3;
        int code[2], n = av ? 2 : 1;
        for (int i = 0; i < n; i++) {
            const char *s = tok[av ? 2 + i : 1];
            code[i] = sony232_input_code(s);
            if (code[i] < 0) { char *e; unsigned long x = strtoul(s, &e, 16); if (*s && !*e && x <= 0xFF) code[i] = (int)x; }
            if (code[i] < 0) { cli_out("ERR unknown input %s" CRLF, s); return true; }
        }
        if (av) {                                    /* <audio> <video>: the video input first (it brings its audio), then the audio */
            const uint8_t v[4] = {0xA0, 0x42, s_zone, (uint8_t)code[1]};
            if (!set_cmd(v, 4)) return true;
            vTaskDelay(pdMS_TO_TICKS(700));
        }
        const uint8_t b[4] = {0xA0, 0x42, s_zone, (uint8_t)code[0]};
        done(b, 4);
    } else if (!strcmp(c, "SF")) soundfield(tok, nt);
    else if (!strcmp(c, "TUNER") && nt > 1) tuner(tok[1]);
    else if (!strcmp(c, "PRESET") && nt > 2) {
        const uint8_t b[4] = {0xA1, 0x42, (uint8_t)atoi(tok[1]), (uint8_t)atoi(tok[2])};
        done(b, 4);
    } else if (!strcmp(c, "PRESETS")) presets(nt > 1 ? atoi(tok[1]) : 0);
    else if (!strcmp(c, "AMPNAME") || !strcmp(c, "MODEL")) {
        const int r = q_model(true);
        int v = R_TIMEOUT;                           /* MODEL also asks the version: a TA-DA9100ES answers it, not the name (issue #1) */
        if (c[0] == 'M') { const uint8_t q[2] = {0xA0, 0x80}; v = xfer(q, 2, NULL, true); }
        if (r == R_DATA) cli_out("OK" CRLF);
        else if (v == R_DATA) cli_out("OK version only: this amplifier does not tell its model name" CRLF);
        else cli_out("ERR model name: %s" CRLF, why(r));
    } else if (!strcmp(c, "ZONE")) {
        const int z = nt > 1 ? (!strcmp(tok[1], "MAIN") ? 1 : atoi(tok[1])) : 0;
        if (z >= 1 && z <= 3) { s_zone = (uint8_t)(z - 1); state_reset(); kick(); cli_out("OK zone %d (power, input, mute and volume act on it; not saved)" CRLF, z); }
        else cli_out("ZONE %u - usage: ZONE MAIN|2|3" CRLF, s_zone + 1u);
    } else if (!strcmp(c, "TRIGGER")) {
        const int ch = nt > 2 ? atoi(tok[1]) : 0;
        if (ch < 1 || ch > 8 || (strcmp(tok[2], "ON") && strcmp(tok[2], "OFF"))) cli_out("ERR usage: TRIGGER <1-8> ON|OFF" CRLF);
        else { const uint8_t b[4] = {0xA0, 0x43, (uint8_t)(ch - 1), !strcmp(tok[2], "ON")}; done(b, 4); }
    } else return raw(line);                         /* hex bytes; anything else goes back to the common commands */
    return true;
}
