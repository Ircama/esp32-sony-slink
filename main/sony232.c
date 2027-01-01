/* Sony amplifier RS-232C protocol: framing, code tables, readable decoding. See sony232.h and docs/RS232.md. */
#include <stdio.h>
#include <string.h>
#include "sony232.h"

int sony232_build(uint8_t *out, size_t cap, const uint8_t *body, size_t n)
{
    if (!n || n > SONY232_BODY_MAX || cap < n + 3) return -1;
    uint8_t sum = (uint8_t)n;
    out[0] = SONY232_STX;
    out[1] = (uint8_t)n;
    for (size_t i = 0; i < n; i++) { out[2 + i] = body[i]; sum = (uint8_t)(sum + body[i]); }
    out[2 + n] = (uint8_t)(0u - sum);
    return (int)(n + 3);
}

/* Length based: 02, FD and FE inside a frame are plain data. Outside a frame anything else than STX / ACK / NAK is noise. */
int sony232_push(sony232_rx_t *r, uint8_t c)
{
    switch (r->st) {
    case 0:
        if (c == SONY232_STX) { r->st = 1; return SONY232_NONE; }
        if (c == SONY232_ACK) return SONY232_GOT_ACK;
        if (c == SONY232_NAK) return SONY232_GOT_NAK;
        return SONY232_NONE;
    case 1:
        if (!c || c > SONY232_BODY_MAX) { r->st = 0; return SONY232_BAD; }
        r->want = c; r->len = 0; r->sum = c; r->st = 2;
        return SONY232_NONE;
    case 2:
        r->body[r->len++] = c; r->sum = (uint8_t)(r->sum + c);
        if (r->len == r->want) r->st = 3;
        return SONY232_NONE;
    default:
        r->st = 0;
        return (uint8_t)(r->sum + c) == 0 ? SONY232_GOT_FRAME : SONY232_BAD;
    }
}

int sony232_db256(uint8_t hi, uint8_t lo) { return (int16_t)(uint16_t)((hi << 8) | lo); }

/* "AUDIO FUNCTION" table of the specification (codes 00-20). 1B is not in it: it is BD/DVD on a captured STR-ZA1100ES. */
static const struct { uint8_t code; const char *name; } k_in[] = {
    {0x00, "TUNER"}, {0x01, "PHONO"}, {0x02, "CD"}, {0x03, "DAT"}, {0x04, "MD"}, {0x05, "TAPE"}, {0x06, "TAPE2"},
    {0x07, "DIGITAL1"}, {0x08, "DIGITAL2"}, {0x09, "DIGITAL3"}, {0x0A, "AUX1"}, {0x0B, "AUX2"}, {0x0C, "MDWM"}, {0x0D, "MD2"},
    {0x0E, "MS"}, {0x0F, "SOURCE"}, {0x10, "VIDEO1"}, {0x11, "VIDEO2"}, {0x12, "VIDEO3"}, {0x13, "VIDEO4"}, {0x14, "VIDEO5"},
    {0x15, "LD"}, {0x16, "TV"}, {0x17, "SAT"}, {0x18, "VCD"}, {0x19, "DVD"}, {0x1B, "BD"}, {0x20, "MULTI"},
};
static const struct { const char *name; uint8_t code; } k_alias[] = {
    {"DSS", 0x17}, {"DBS", 0x17}, {"MDDAT", 0x04}, {"DIGITAL", 0x07}, {"AUX", 0x0A}, {"5.1", 0x20},
};

const char *sony232_input_name(int code)
{
    for (size_t i = 0; i < sizeof k_in / sizeof k_in[0]; i++) if (k_in[i].code == code) return k_in[i].name;
    return NULL;
}

int sony232_input_code(const char *s)
{
    for (size_t i = 0; i < sizeof k_in / sizeof k_in[0]; i++) if (!strcmp(s, k_in[i].name)) return k_in[i].code;
    for (size_t i = 0; i < sizeof k_alias / sizeof k_alias[0]; i++) if (!strcmp(s, k_alias[i].name)) return k_alias[i].code;
    return -1;
}

/* 00-1F: the specification (models STR-DA7ES / DA4ES / VA333ES / VZ555ES); 20-2D: later models (bramnauta/sony-str-da-ha). */
static const char *const k_sf[SONY232_SF_MAX + 1] = {
    "2ch Stereo", "Auto Format Decode", "Analog Direct", "Normal Surround",
    "Cinema Studio EX A", "Cinema Studio EX B", "Cinema Studio EX C",
    "Semi-Cinema Studio EX A", "Semi-Cinema Studio EX B", "Semi-Cinema Studio EX C",
    "Night Theater", "Mono Movie", "Stereo Movie", "Headphone Theater",
    "Virtual Multi Dimension", "Virtual Multi Rear", "Virtual Semi Multi Dimension",
    "Virtual Enhanced Surround A", "Virtual Enhanced Surround B",
    "Small Hall", "Large Hall", "Opera House", "Jazz Club", "Disco/Club", "Church", "Live House", "Arena", "Stadium", "Game",
    "Virtual Matrix 6.1", "Concert Hall A", "Concert Hall B", "Sports",
    "AFD Auto", "AFD Pro Logic", "AFD PLII Movie", "AFD PLII Music", "AFD Neo:6 Cinema", "AFD Neo:6 Music", "AFD Multi Stereo",
    "Multi In 1 Direct", "Multi In 2 Direct", "AFD PLII Game", "AFD PLIIx Movie", "AFD PLIIx Music", "AFD PLIIx Game",
};

const char *sony232_sf_name(unsigned c)
{
    if (c <= SONY232_SF_MAX) return k_sf[c];
    switch (c) {
    case 0x7F: return "PCM 96k";
    case 0x80: return "Headphone 2ch";
    case 0x82: return "Headphone Direct";
    case 0x83: return "Headphone Theater 1";
    case 0x84: return "Headphone Multi 1";
    case 0x85: return "Headphone Multi 2";
    case 0xFF: return "Headphone Special";
    default:   return "";
    }
}

size_t sony232_decode(const uint8_t *b, size_t n, char *out, size_t sz)
{
    if (n < 2 || !sz) return 0;
    const uint8_t pdc = b[0], c = b[1];
    const uint8_t *a = b + 2;
    const size_t na = n - 2;
    const char *unit = (pdc & ~0x08) == 0xA0 ? "AMP" : pdc == 0xA1 || pdc == 0xA9 ? "TUNER" : pdc == 0xA3 || pdc == 0xAB ? "SURROUND" : NULL;
    if (!unit) return 0;
    const bool reply = (pdc & 0x08) != 0;
    int w = 0;
#define SAY(...) do { w = snprintf(out, sz, __VA_ARGS__); } while (0)
    if (reply && c == 0x0E) SAY("%s reply: not executable now (or bad argument)", unit);
    else if (reply && c == 0x0F) SAY("%s reply: no such function", unit);
    else if (pdc == 0xA8 && c == 0x82 && na >= 4) {
        const char *au = sony232_input_name(a[1]), *vi = sony232_input_name(a[2]);
        SAY("AMP reply: status zone %u audio=%s video=%s power=%s mute=%s", a[0] + 1u, au ? au : "?", vi ? vi : "-",
            a[3] & 1 ? "ON" : "OFF", a[3] & 2 ? "on" : "off");
    } else if (pdc == 0xA8 && c == 0x92 && na >= 4)
        SAY("AMP reply: volume zone %u %.1f dB", a[0] + 1u, sony232_db256(a[2], a[3]) / 256.0);
    else if (pdc == 0xAB && c == 0x82 && na >= 1)
        SAY("SURROUND reply: sound field %u %s%s", (unsigned)a[0], sony232_sf_name(a[0]), na >= 2 && (a[1] & 1) ? " (locked)" : "");
    else if (pdc == 0xA9 && (c == 0x82 || c == 0xA3) && na >= 5) {
        const unsigned f = (unsigned)(a[3] << 8 | a[4]);
        if ((a[2] & 7) == 0) SAY("TUNER reply: %s %u.%02u MHz, preset %u/%u", c == 0x82 ? "status FM" : "preset FM", f / 100, f % 100, a[0] & 15u, (unsigned)a[1]);
        else SAY("TUNER reply: %s %u kHz, preset %u/%u", c == 0x82 ? "status AM" : "preset AM", f, a[0] & 15u, (unsigned)a[1]);
    } else if (pdc == 0xA0) {
        if (c == 0x82) SAY("AMP: status?");
        else if (c == 0x92) SAY("AMP: volume?");
        else if (c == 0x60 && na >= 2) SAY("AMP: power %s zone %u", a[1] ? "ON" : "OFF", a[0] + 1u);
        else if (c == 0x53 && na >= 2) SAY("AMP: mute %s zone %u", a[1] ? "ON" : "OFF", a[0] + 1u);
        else if (c == 0x42 && na >= 2) { const char *in = sony232_input_name(a[1]); SAY("AMP: input %s zone %u", in ? in : "?", a[0] + 1u); }
        else if (c == 0x52 && na >= 4 && a[1] == 1) SAY("AMP: set volume %.1f dB zone %u", sony232_db256(a[2], a[3]) / 256.0, a[0] + 1u);
        else if (c == 0x52 && na >= 4) SAY("AMP: volume step %+d zone %u", sony232_db256(a[2], a[3]), a[0] + 1u);
        else if (c == 0x43 && na >= 2) SAY("AMP: 12 V trigger %u %s", a[0] + 1u, a[1] ? "ON" : "OFF");
        else if (c == 0x20) SAY("AMP: power OFF");
        else if (c == 0x21) SAY("AMP: power ON");
    } else if (pdc == 0xA3) {
        if (c == 0x82) SAY("SURROUND: sound field?");
        else if (c == 0x42 && na >= 1) SAY("SURROUND: sound field %u %s", (unsigned)a[0], sony232_sf_name(a[0]));
    } else if (pdc == 0xA1 && c == 0x82) SAY("TUNER: status?");
#undef SAY
    if (w <= 0) return 0;
    return (size_t)w < sz ? (size_t)w : sz - 1;
}
