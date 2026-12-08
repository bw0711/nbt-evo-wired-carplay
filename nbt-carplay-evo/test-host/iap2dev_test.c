/* Mac test: cp_iap2dev.c answers a fake mm-ipod (the accessory side of iAP2) as the iPhone would. GPL-3.0-only
 * From nbt-carplay-evo/: clang -std=gnu99 -g -fsanitize=address,undefined -Wall -Wextra -Wno-unused-function \
 *   -DIAP2DEV_TEST -Isrc test-host/iap2dev_test.c -o test-host/iap2dev_test -lpthread && ./test-host/iap2dev_test
 * The fake accessory checks every header and payload checksum and the acknowledgement numbers, and walks the whole
 * device-side sequence: detect, SYN -> SYN+ACK, ACK (link up), certificate asked -> sent, challenge -> signature,
 * AuthenticationSucceeded, StartIdentification -> IdentificationInformation -> accepted, DeviceInformationUpdate,
 * StartNowPlayingUpdates (must reach the "iPhone" queue unchanged), NowPlayingUpdate from the "iPhone" (must reach the
 * accessory unchanged, also when longer than one packet), an unknown message (dropped), StartCallStateUpdates.
 * Route guidance: the iPhone's route sent before mm-ipod is there is kept; nothing goes before mm-ipod's
 * StartRouteGuidanceUpdates; then (from the drain, as cp_iap2.c's loop calls it) the manoeuvres the last update lists,
 * in its order, and the update are replayed with parameter 0 set to the display mm-ipod asked for, never more packets
 * outstanding than mm-ipod's SYN allows (4 here); unlisted manoeuvres and the lanes mm-ipod does not take stay here;
 * live updates follow; a repeated 5200 within 2 s replays nothing; malformed messages stay here; a display on
 * mm-ipod's side smaller than ours gets nothing; 5203 ends it. */
#include <assert.h>
#include <stdarg.h>
#include <time.h>
#include "../src/cp_iap2dev.c"

struct cp_options g_opt;
volatile int g_stop;
void say(const char* fmt, ...) { va_list ap; va_start(ap, fmt); printf("  [dev] "); vprintf(fmt, ap); va_end(ap); putchar('\n'); fflush(stdout); }
long long ms_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
/* cp_clock.h on the host: macOS has no pthread_condattr_setclock, so these stay on the realtime clock, cv and deadline alike */
void cond_init_mono(pthread_cond_t* c) { pthread_cond_init(c, 0); }
void deadline_mono(struct timespec* t, unsigned ms)
{
    clock_gettime(CLOCK_REALTIME, t);
    t->tv_sec += ms / 1000;
    t->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (t->tv_nsec >= 1000000000L) { t->tv_nsec -= 1000000000L; ++t->tv_sec; }
}
void put16(unsigned char* p, unsigned v) { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }
void put32(unsigned char* p, unsigned v) { put16(p, v >> 16); put16(p + 2, v & 0xffff); }
unsigned get16(const unsigned char* p) { return (unsigned)p[0] << 8 | p[1]; }
unsigned get32(const unsigned char* p) { return get16(p) << 16 | get16(p + 2); }

/* --- the fake mm-ipod --- */
static int A;   /* its end of the "adapter" connection */
static unsigned a_seq = 0x10, a_rx, dev_seq_seen;
static unsigned char abuf[200000];
static unsigned an;

static void a_frame(const unsigned char* p, unsigned n)
{
    unsigned char h[3] = {1, (unsigned char)(n >> 8), (unsigned char)n};
    assert(write(A, h, 3) == 3 && write(A, p, n) == (ssize_t)n);
}
static void a_packet(unsigned control, unsigned session, const unsigned char* p, unsigned n)
{
    unsigned char f[2000];
    const unsigned len = 9 + (n ? n + 1 : 0);
    f[0] = 0xff; f[1] = 0x5a; put16(f + 2, len); f[4] = (unsigned char)control;
    if (control != 0x40 || n)
        a_seq = (a_seq + 1) & 0xff;
    f[5] = (unsigned char)a_seq; f[6] = (unsigned char)a_rx; f[7] = (unsigned char)session; f[8] = csum8(f, 8);
    if (n) { memcpy(f + 9, p, n); f[9 + n] = csum8(p, n); }
    a_frame(f, len);
}
static void a_msg(unsigned id, const unsigned char* params, unsigned n)
{
    unsigned char m[1000];
    m[0] = 0x40; m[1] = 0x40; put16(m + 2, n + 6); put16(m + 4, id); memcpy(m + 6, params, n);
    a_packet(0x40, 10, m, n + 6);
}
/* reads frames until a whole link packet (or the detect) is there; returns its control byte, fills the payload */
static int a_next(unsigned char* pl, unsigned* pn, unsigned* session)
{
    for (;;) {
        if (an >= 6 && abuf[0] == 0xff && abuf[1] == 0x55) {
            memmove(abuf, abuf + 6, an -= 6);
            return 0x100;   /* the detect */
        }
        if (an >= 9 && abuf[0] == 0xff && abuf[1] == 0x5a) {
            const unsigned len = get16(abuf + 2);
            assert(csum8(abuf, 8) == abuf[8]);
            if (an >= len) {
                const int c = abuf[4];
                *pn = len > 9 ? len - 10 : 0;
                if (*pn) { assert(csum8(abuf + 9, *pn) == abuf[9 + *pn]); memcpy(pl, abuf + 9, *pn); }
                *session = abuf[7];
                assert(((a_seq - abuf[6]) & 0xff) <= 3);   /* the device acknowledges what we sent (it may lag) */
                if (*pn) {   /* data: never more outstanding than our SYN's window (4) */
                    assert(c != 0x40 || ((abuf[5] - a_rx) & 0xff) <= 4);
                    dev_seq_seen = abuf[5];
                }
                memmove(abuf, abuf + len, an -= len);
                return c;
            }
        }
        {
            unsigned char h[3];
            unsigned n;
            fd_set r; struct timeval tv = {2, 0};
            FD_ZERO(&r); FD_SET(A, &r);
            assert(select(A + 1, &r, 0, 0, &tv) == 1);
            assert(read_full(A, h, 3) == 0 && h[0] == 1);
            n = (unsigned)h[1] << 8 | h[2];
            assert(read_full(A, abuf + an, n) == 0);
            an += n;
        }
    }
}
/* the next control message from the device (its data packet acked by us) */
static unsigned a_expect(unsigned char* params, unsigned* n)
{
    unsigned char pl[70000];
    unsigned pn, session;
    for (;;) {
        const int c = a_next(pl, &pn, &session);
        if (c == 0x40 && pn) {
            assert(session == 10 && pl[0] == 0x40 && pl[1] == 0x40);
            a_rx = dev_seq_seen;
            a_packet(0x40, 0, 0, 0);   /* our ack */
            *n = get16(pl + 2) - 6;
            memcpy(params, pl + 6, *n);
            return get16(pl + 4);
        }
    }
}

/* no message from the device within 300 ms (its acknowledgements of ours are read and dropped) */
static void a_quiet(void)
{
    for (;;) {
        fd_set r;
        struct timeval tv = {0, 300000};
        unsigned char h[3];
        unsigned n;
        while (an >= 9 && abuf[0] == 0xff && abuf[1] == 0x5a && an >= get16(abuf + 2)) {
            assert(get16(abuf + 2) == 9);   /* an acknowledgement, not a message */
            memmove(abuf, abuf + 9, an -= 9);
        }
        FD_ZERO(&r); FD_SET(A, &r);
        if (select(A + 1, &r, 0, 0, &tv) == 0) {
            assert(an == 0);
            return;
        }
        assert(read_full(A, h, 3) == 0 && h[0] == 1);
        n = (unsigned)h[1] << 8 | h[2];
        assert(read_full(A, abuf + an, n) == 0);
        an += n;
    }
}

/* a route guidance message as the iPhone sends it: display 1, index, one more parameter */
static unsigned rg_msg(unsigned char* b, unsigned index_param, unsigned index, unsigned extra_id, const void* extra,
                       unsigned extra_n)
{
    unsigned char u[2];
    unsigned at;
    put16(u, 1);
    at = dprm(b, 0, 0, u, 2);
    put16(u, index);
    at = dprm(b, at, index_param, u, 2);
    return dprm(b, at, extra_id, extra, extra_n);
}
/* the next message must be `id` with the bytes of `m`, but display 7 in parameter 0 (its value at offset 4) */
static void a_expect_rg(unsigned id, const unsigned char* m, unsigned mn)
{
    unsigned char params[4096];
    unsigned n;
    assert(a_expect(params, &n) == id && n == mn);
    assert(get16(params + 4) == 7 && !memcmp(params, m, 4) && !memcmp(params + 6, m + 6, mn - 6));
}

/* reads what the device has sent so far (nothing acknowledged meanwhile) and counts its data packets */
static unsigned a_unacked(void)
{
    unsigned at = 0, count = 0;
    for (;;) {
        fd_set r;
        struct timeval tv = {0, 0};
        unsigned char h[3];
        unsigned n;
        FD_ZERO(&r); FD_SET(A, &r);
        if (select(A + 1, &r, 0, 0, &tv) != 1)
            break;
        assert(read_full(A, h, 3) == 0 && h[0] == 1);
        n = (unsigned)h[1] << 8 | h[2];
        assert(read_full(A, abuf + an, n) == 0);
        an += n;
    }
    while (at + 9 <= an && abuf[at] == 0xff && abuf[at + 1] == 0x5a) {
        const unsigned len = get16(abuf + at + 2);
        if (len > 9 && abuf[at + 4] == 0x40)
            ++count;
        at += len;
    }
    return count;
}

static volatile int drain_on;
static int fake_phone_send(unsigned id, const unsigned char* p, unsigned n);
static void* drainer(void* arg)   /* cp_iap2.c's loop: drains (and replays) every 20 ms */
{
    (void)arg;
    while (drain_on) {
        iap2dev_drain(fake_phone_send);
        usleep(20000);
    }
    return 0;
}

/* a route guidance display component (identification parameter 30): id, name, limits 2..6 (and 7, 8 if lanes) */
static unsigned rg_display(unsigned char* b, unsigned at, unsigned id, unsigned names, unsigned manoeuvres)
{
    unsigned char g[64], u[2];
    unsigned gn, i;
    put16(u, id);
    gn = dprm(g, 0, 0, u, 2);
    gn = dprm(g, gn, 1, "Head-Up Display", 16);
    for (i = 2; i <= 6; ++i) {
        put16(u, i < 6 ? names : manoeuvres);
        gn = dprm(g, gn, i, u, 2);
    }
    return dprm(b, at, 30, g, gn);
}

static unsigned char sent[4][2000];
static unsigned sentn[4], sentid[4], nsent;
static int fake_phone_send(unsigned id, const unsigned char* p, unsigned n)
{
    sentid[nsent] = id; sentn[nsent] = n; memcpy(sent[nsent], p, n); nsent++;
    return 0;
}

int main(void)
{
    int sv[2];
    unsigned char pl[70000], params[70000];
    unsigned pn, session, n, id, at;
    static const unsigned char detect[6] = {0xff, 0x55, 0x02, 0x00, 0xee, 0x10};
    /* SYN: version 1, 4 outstanding, max packet 0x0400 (forces the device to split long messages), sessions 10 control,
     * 11 external, 12 files */
    static const unsigned char syn[19] = {1, 4, 0x04, 0x00, 0x07, 0xd0, 0, 22, 30, 5, 10, 0, 2, 11, 2, 1, 12, 1, 2};
    /* the iPhone's route, before mm-ipod is connected: manoeuvres 0, 1 and 5, an update listing 1 then 0 and lane
     * picture 3, the lane picture */
    static unsigned char m0[64], m1[64], m2[64], m3[64], m4[64], m5[64], up[64], up2[64], l3[64], bad[64];
    unsigned m0n, m1n, m2n, m3n, m4n, m5n, upn, up2n, l3n, badn;
    pthread_t dth;
    m0n = rg_msg(m0, 1, 0, 4, "Main St", 8);
    m1n = rg_msg(m1, 1, 1, 4, "Ring Rd", 8);
    m2n = rg_msg(m2, 1, 2, 4, "Bridge", 7);
    m3n = rg_msg(m3, 1, 3, 4, "Exit 3", 7);
    m4n = rg_msg(m4, 1, 4, 4, "Arrival", 8);
    m5n = rg_msg(m5, 1, 5, 4, "Old one", 8);
    {   /* the update lists 1, 0, 2, 3, 4: six messages to replay, more than mm-ipod's window of 4 */
        unsigned char list[10];
        put16(list, 1); put16(list + 2, 0); put16(list + 4, 2); put16(list + 6, 3); put16(list + 8, 4);
        upn = rg_msg(up, 16, 3, 13, list, 10);
        up2n = rg_msg(up2, 16, 3, 13, list, 10);   /* the same route later: 300 m to go */
        up2n = dprm(up2, up2n, 10, "\0\0\x01\x2c", 4);
    }
    l3n = rg_msg(l3, 1, 3, 2, "lane", 4);
    badn = rg_msg(bad, 1, 0, 4, "x", 1);
    put16(bad + badn - 5, 200);   /* the last parameter claims more bytes than there are */
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    A = sv[0];
    iap2dev_test_attach(sv[1]);
    iap2dev_start(1, "Test iPhone");
    iap2dev_from_phone(0x5202, m0, m0n);
    iap2dev_from_phone(0x5202, m1, m1n);
    iap2dev_from_phone(0x5202, m2, m2n);
    iap2dev_from_phone(0x5202, m3, m3n);
    iap2dev_from_phone(0x5202, m4, m4n);
    iap2dev_from_phone(0x5202, m5, m5n);
    iap2dev_from_phone(0x5201, up, upn);
    iap2dev_from_phone(0x5204, l3, l3n);
    a_frame(detect, 6);
    assert(a_next(pl, &pn, &session) == 0x100);   /* the detect answered */
    a_packet(0x80, 0, syn, sizeof(syn));
    assert(a_next(pl, &pn, &session) == 0xc0 && pn == sizeof(syn) && !memcmp(pl, syn, sizeof(syn)));
    a_rx = dev_seq_seen;              /* the SYN+ACK carries the device's first sequence number */
    a_packet(0x40, 0, 0, 0);          /* ACK: link up */
    id = a_expect(params, &n);
    assert(id == 0xaa00);
    { unsigned char cert[700]; memset(cert, 0x30, sizeof(cert)); at = dprm(params, 0, 0, cert, sizeof(cert)); a_msg(0xaa01, params, at); }
    id = a_expect(params, &n);
    { unsigned l; assert(id == 0xaa02 && dprm_find(params, n, 0, &l) && l == 20); }
    { unsigned char sig[64]; memset(sig, 0x51, sizeof(sig)); at = dprm(params, 0, 0, sig, sizeof(sig)); a_msg(0xaa03, params, at); }
    assert(a_expect(params, &n) == 0xaa05);
    assert(a_expect(params, &n) == 0x1d00);
    {   /* IdentificationInformation: name, model, maker, sends 5000 4154 5200 5203, takes 5001 4155 4e09 5201 5202
         * (not 5204), a route guidance display (as a HUD proxy adds it) */
        static const unsigned short s[] = {0x5000, 0x4154, 0x5200, 0x5203}, t[] = {0x5001, 0x4155, 0x4e09, 0x5201, 0x5202};
        unsigned char l[16];
        unsigned i;
        at = dprm(params, 0, 0, "BMW RaHo", 9);
        at = dprm(params, at, 1, "F30-NBTEvo-0716", 16);
        at = dprm(params, at, 2, "BMW", 4);
        for (i = 0; i < 4; ++i) put16(l + 2 * i, s[i]);
        at = dprm(params, at, 6, l, 8);
        for (i = 0; i < 5; ++i) put16(l + 2 * i, t[i]);
        at = dprm(params, at, 7, l, 10);
        at = dprm(params, at, 22, "x", 1);
        at = rg_display(params, at, 7, 256, 6);  /* st1ng's librghook: names 256, manoeuvres 6 (ours: 64, 6) */
        a_msg(0x1d01, params, at);
    }
    assert(a_expect(params, &n) == 0x1d02);
    id = a_expect(params, &n);
    assert(id == 0x4e09 && !strcmp((const char*)params + 4, "Test iPhone"));
    /* StartNowPlayingUpdates: queued for the iPhone, unchanged */
    { static const unsigned char np[] = {0, 8, 0, 0, 0, 4, 0, 1}; a_msg(0x5000, np, sizeof(np));
      usleep(100000); iap2dev_drain(fake_phone_send);
      assert(nsent == 1 && sentid[0] == 0x5000 && sentn[0] == sizeof(np) && !memcmp(sent[0], np, sizeof(np))); }
    /* an unknown message: dropped (logged once) */
    a_msg(0xae00, 0, 0);
    usleep(100000);
    iap2dev_drain(fake_phone_send);
    assert(nsent == 1);
    /* NowPlayingUpdate from the iPhone, longer than one packet of 0x400: reaches mm-ipod unchanged */
    {
        static unsigned char big[3000];
        unsigned char got[70000];
        unsigned gn = 0, k;
        for (k = 0; k < sizeof(big); ++k) big[k] = (unsigned char)(k * 7);
        put16(big, sizeof(big)); put16(big + 2, 0);   /* one parameter group spanning the whole message */
        iap2dev_from_phone(0x5001, big, sizeof(big));
        for (;;) {   /* the device splits it into packets; collect the control session's bytes */
            const int c = a_next(pl, &pn, &session);
            if (c == 0x40 && pn) {
                memcpy(got + gn, pl, pn); gn += pn;
                a_rx = dev_seq_seen; a_packet(0x40, 0, 0, 0);
                if (gn >= 6 && gn >= get16(got + 2)) break;
            }
        }
        assert(get16(got + 4) == 0x5001 && gn == sizeof(big) + 6 && !memcmp(got + 6, big, sizeof(big)));
    }
    /* a call state update before mm-ipod subscribed: not passed */
    iap2dev_from_phone(0x4155, (const unsigned char*)"\0\x05\0\x00\x01", 5);
    usleep(100000);
    { fd_set r; struct timeval tv = {0, 200000}; FD_ZERO(&r); FD_SET(A, &r); assert(select(A + 1, &r, 0, 0, &tv) == 0); }
    /* after StartCallStateUpdates it is */
    a_msg(0x4154, 0, 0);
    usleep(100000);
    iap2dev_drain(fake_phone_send);
    assert(nsent == 2 && sentid[1] == 0x4154);
    iap2dev_from_phone(0x4155, (const unsigned char*)"\0\x05\0\x00\x01", 5);
    assert(a_expect(params, &n) == 0x4155 && n == 5);

    /* route guidance: nothing before mm-ipod's side asks, though identified */
    iap2dev_from_phone(0x5201, up2, up2n);
    a_quiet();
    drain_on = 1;
    assert(pthread_create(&dth, 0, drainer, 0) == 0);
    {   /* StartRouteGuidanceUpdates for display 7, with two flags (the car's is 24 bytes; its content was not logged) */
        unsigned char s[32], u[2];
        unsigned sn;
        put16(u, 7);
        sn = dprm(s, 0, 0, u, 2);
        sn = dprm(s, sn, 1, 0, 0);
        sn = dprm(s, sn, 2, 0, 0);
        a_msg(0x5200, s, sn);
        usleep(300000);   /* six messages due, nothing acknowledged: the device stops at mm-ipod's window */
        assert(a_unacked() == 4);
        a_expect_rg(0x5202, m1, m1n);   /* in the update's order */
        a_expect_rg(0x5202, m0, m0n);
        a_expect_rg(0x5202, m2, m2n);
        a_expect_rg(0x5202, m3, m3n);
        a_expect_rg(0x5202, m4, m4n);
        a_expect_rg(0x5201, up2, up2n); /* the last update; no 5204 (not taken), no manoeuvre 5 (not listed) */
        a_quiet();
        iap2dev_from_phone(0x5201, up, upn);   /* live */
        a_expect_rg(0x5201, up, upn);
        a_msg(0x5200, s, sn);                  /* the proxy asks again at once: no second replay */
        a_quiet();
        iap2dev_from_phone(0x5201, bad, badn); /* malformed: stays here */
        iap2dev_from_phone(0x5204, l3, l3n);   /* not taken: stays here */
        a_quiet();
        {   /* mm-ipod identifies again with a smaller display: nothing goes */
            static const unsigned short t[] = {0x5201, 0x5202};
            unsigned char id1[200], l[4];
            unsigned in;
            put16(l, t[0]); put16(l + 2, t[1]);
            in = dprm(id1, 0, 7, l, 4);
            in = rg_display(id1, in, 7, 32, 6);
            identification(id1, in);
            iap2dev_from_phone(0x5201, up, upn);
            a_quiet();
            in = dprm(id1, 0, 7, l, 4);             /* names large enough, but fewer manoeuvres than ours */
            in = rg_display(id1, in, 7, 256, CP_RG_MANOEUVRES - 1);
            identification(id1, in);
            iap2dev_from_phone(0x5201, up, upn);
            a_quiet();
        }
        a_msg(0x5203, 0, 0);
        usleep(100000);
        iap2dev_from_phone(0x5201, up, upn);
        a_quiet();
    }
    drain_on = 0;
    pthread_join(dth, 0);
    assert(nsent == 2);   /* 5200 / 5203 are not passed to the iPhone */
    iap2dev_stop();
    printf("iap2dev host test: all checks passed\n");
    return 0;
}
