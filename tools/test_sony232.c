/* Host test of main/sony232.c against the communication examples of Sony's specification.
 *   gcc -Wall -Wextra -Werror -Imain tools/test_sony232.c main/sony232.c -o test_sony232 && ./test_sony232 */
#include <stdio.h>
#include <string.h>
#include "sony232.h"

static int fails, checks;
#define CHECK(x) do { checks++; if (!(x)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static int parse(const uint8_t *f, size_t n, sony232_rx_t *r)
{
    int last = SONY232_NONE;
    memset(r, 0, sizeof *r);
    for (size_t i = 0; i < n; i++) { int e = sony232_push(r, f[i]); if (e != SONY232_NONE) last = e; }
    return last;
}

#define BUILD(body_, frame_) do { const uint8_t b_[] = body_; const uint8_t f_[] = frame_; uint8_t o_[SONY232_FRAME_MAX]; \
    int l_ = sony232_build(o_, sizeof o_, b_, sizeof b_); CHECK(l_ == (int)sizeof f_ && !memcmp(o_, f_, sizeof f_)); } while (0)
#define L(...) { __VA_ARGS__ }

int main(void)
{
    /* requests printed in the specification */
    BUILD(L(0xA0, 0x21), L(0x02, 0x02, 0xA0, 0x21, 0x3D));                                                   /* power on */
    BUILD(L(0xA0, 0x82, 0x00), L(0x02, 0x03, 0xA0, 0x82, 0x00, 0xDB));                                       /* status, main room */
    BUILD(L(0xA0, 0x92, 0x01, 0x01), L(0x02, 0x04, 0xA0, 0x92, 0x01, 0x01, 0xC8));                           /* volume status, zone 2 */
    BUILD(L(0xA0, 0x42, 0x01, 0x10), L(0x02, 0x04, 0xA0, 0x42, 0x01, 0x10, 0x09));                           /* input VIDEO1, zone 2 */
    BUILD(L(0xA0, 0x53, 0x01, 0x01), L(0x02, 0x04, 0xA0, 0x53, 0x01, 0x01, 0x07));                           /* mute, zone 2 */
    BUILD(L(0xA0, 0x60, 0x00, 0x01), L(0x02, 0x04, 0xA0, 0x60, 0x00, 0x01, 0xFB));                           /* power set */
    BUILD(L(0xA0, 0x52, 0x00, 0x01, 0xA6, 0x00), L(0x02, 0x06, 0xA0, 0x52, 0x00, 0x01, 0xA6, 0x00, 0x61));   /* -90 dB */
    BUILD(L(0xA0, 0x52, 0x00, 0x02, 0x00, 0x01), L(0x02, 0x06, 0xA0, 0x52, 0x00, 0x02, 0x00, 0x01, 0x05));   /* +1 step */
    BUILD(L(0xA0, 0x43, 0x01, 0x01), L(0x02, 0x04, 0xA0, 0x43, 0x01, 0x01, 0x17));                           /* 12 V trigger */
    BUILD(L(0xA3, 0x82), L(0x02, 0x02, 0xA3, 0x82, 0xD9));
    BUILD(L(0xA3, 0x42, 0x03), L(0x02, 0x03, 0xA3, 0x42, 0x03, 0x15));
    BUILD(L(0xA3, 0x08), L(0x02, 0x02, 0xA3, 0x08, 0x53));
    BUILD(L(0xA1, 0x82), L(0x02, 0x02, 0xA1, 0x82, 0xDB));
    BUILD(L(0xA1, 0x1F), L(0x02, 0x02, 0xA1, 0x1F, 0x3E));
    BUILD(L(0xA1, 0x42, 0x01, 0x02), L(0x02, 0x04, 0xA1, 0x42, 0x01, 0x02, 0x16));
    BUILD(L(0xA1, 0xA3, 0x01, 0x02), L(0x02, 0x04, 0xA1, 0xA3, 0x01, 0x02, 0xB5));
    BUILD(L(0xA1, 0xA4, 0x01, 0x02), L(0x02, 0x04, 0xA1, 0xA4, 0x01, 0x02, 0xB4));

    sony232_rx_t r;
    char t[120];
    /* replies printed in the specification */
    const uint8_t vol[] = {0x02, 0x06, 0xA8, 0x92, 0x01, 0x01, 0xA6, 0x00, 0x18};
    CHECK(parse(vol, sizeof vol, &r) == SONY232_GOT_FRAME && r.len == 6);
    CHECK(sony232_db256(r.body[4], r.body[5]) == -90 * 256);
    CHECK(sony232_decode(r.body, r.len, t, sizeof t) && strstr(t, "-90.0 dB") && strstr(t, "zone 2"));
    const uint8_t sf[] = {0x02, 0x04, 0xAB, 0x82, 0x05, 0x01, 0xC9};
    CHECK(parse(sf, sizeof sf, &r) == SONY232_GOT_FRAME && r.body[2] == 5);
    CHECK(sony232_decode(r.body, r.len, t, sizeof t) && strstr(t, "Cinema Studio EX B") && strstr(t, "locked"));
    const uint8_t nox[] = {0x02, 0x02, 0xA8, 0x0E, 0x48}, nof[] = {0x02, 0x02, 0xA8, 0x0F, 0x47};
    CHECK(parse(nox, sizeof nox, &r) == SONY232_GOT_FRAME && r.body[1] == 0x0E);
    CHECK(parse(nof, sizeof nof, &r) == SONY232_GOT_FRAME && r.body[1] == 0x0F);
    const uint8_t name[] = {0x02, 0x0C, 0xA9, 0xA4, 0x01, 0x02, 0x4E, 0x45, 0x57, 0x59, 0x4F, 0x52, 0x4B, 0x00, 0x75};
    CHECK(parse(name, sizeof name, &r) == SONY232_GOT_FRAME && !memcmp(r.body + 4, "NEWYORK", 8));

    /* ACK / NAK, noise, bad checksum, bad length, control bytes inside a frame */
    const uint8_t ack[] = {SONY232_ACK}, nak[] = {0x55, SONY232_NAK};
    CHECK(parse(ack, 1, &r) == SONY232_GOT_ACK);
    CHECK(parse(nak, 2, &r) == SONY232_GOT_NAK);
    const uint8_t bad[] = {0x02, 0x02, 0xA8, 0x0F, 0x00}, huge[] = {0x02, 0xF0};
    CHECK(parse(bad, sizeof bad, &r) == SONY232_BAD);
    CHECK(parse(huge, sizeof huge, &r) == SONY232_BAD);
    const uint8_t body[] = {0xA8, 0x82, 0x02, 0xFD, 0xFE};
    uint8_t o[SONY232_FRAME_MAX];
    int l = sony232_build(o, sizeof o, body, sizeof body);
    CHECK(l == 8 && parse(o, (size_t)l, &r) == SONY232_GOT_FRAME && r.len == 5 && !memcmp(r.body, body, 5));
    uint8_t big[SONY232_BODY_MAX + 1] = {0};
    CHECK(sony232_build(o, sizeof o, big, sizeof big) == -1);
    CHECK(sony232_build(o, 4, body, sizeof body) == -1);

    CHECK(sony232_input_code("DVD") == 0x19 && sony232_input_code("TV") == 0x16 && sony232_input_code("SAT") == 0x17);
    CHECK(!strcmp(sony232_input_name(0x20), "MULTI") && sony232_input_name(0x1A) == NULL && sony232_input_code("NOPE") == -1);
    for (unsigned i = 0; i <= SONY232_SF_MAX; i++) {                 /* the names are used as Home Assistant options: all present and different */
        CHECK(sony232_sf_name(i)[0]);
        for (unsigned k = 0; k < i; k++) CHECK(strcmp(sony232_sf_name(i), sony232_sf_name(k)));
    }

    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
