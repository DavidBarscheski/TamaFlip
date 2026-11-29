// Host-side tests for tcp_proto.
// Build: cc -O1 -Wall -Wextra -pthread -o test_host test_host.c tcp_proto.c && ./test_host
#define _POSIX_C_SOURCE 200809L
#include "tcp_proto.h"
#include "ref_vectors.h"

#include <assert.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(c, msg) \
    do { \
        if(!(c)) { \
            printf("FAIL: %s\n", msg); \
            failures++; \
        } else { \
            printf("ok:   %s\n", msg); \
        } \
    } while(0)

// ---- socketpair transport ----
typedef struct {
    int fd;
    uint32_t seed;
} Ep;

static bool ep_write(void* ctx, const uint8_t* b, size_t n) {
    Ep* e = ctx;
    while(n) {
        ssize_t w = write(e->fd, b, n);
        if(w <= 0) return false;
        b += w;
        n -= (size_t)w;
    }
    return true;
}
static size_t ep_read(void* ctx, uint8_t* b, size_t n, uint32_t timeout_ms) {
    Ep* e = ctx;
    struct pollfd p = {.fd = e->fd, .events = POLLIN};
    if(poll(&p, 1, (int)timeout_ms) <= 0) return 0;
    ssize_t r = read(e->fd, b, n);
    return r > 0 ? (size_t)r : 0;
}
static uint32_t ep_rand(void* ctx) {
    Ep* e = ctx;
    e->seed = e->seed * 1664525u + 1013904223u;
    return e->seed;
}
static uint32_t ep_now(void* ctx) {
    (void)ctx;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}
static void ep_delay(void* ctx, uint32_t ms) {
    (void)ctx;
    struct timespec ts = {.tv_sec = ms / 1000u, .tv_nsec = (long)(ms % 1000u) * 1000000L};
    nanosleep(&ts, NULL);
}

static const uint8_t SECRET[] = "test-secret-not-the-real-one";

static void make_link(TcpLink* l, Ep* e) {
    memset(l, 0, sizeof(*l));
    l->write = ep_write;
    l->read = ep_read;
    l->rand32 = ep_rand;
    l->now_ms = ep_now;
    l->delay_ms = ep_delay;
    l->ctx = e;
    l->secret = SECRET;
    l->secret_len = sizeof(SECRET) - 1;
    tcp_link_defaults(l);
    // keep tests quick
    l->cmd_timeout_ms = 600;
    l->data_timeout_ms = 1500;
    l->echo_timeout_ms = 600;
    l->gift_version_wait_ms = 500;
    l->gift_item_wait_ms = 3000;
    l->gift_linger_ms = 0; // no lingering in the host tests
}

// ---- generic send thread ----
typedef struct {
    TcpLink* link;
    uint8_t type;
    uint8_t* data;
    size_t len;
    TcpResult result;
} SendArgs;

static void* sender(void* p) {
    SendArgs* a = p;
    a->result = tcp_send_packet(a->link, a->type, a->data, a->len);
    return NULL;
}

static void roundtrip(size_t len) {
    int sv[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    Ep ea = {sv[0], 1}, eb = {sv[1], 99};
    TcpLink la, lb;
    make_link(&la, &ea);
    make_link(&lb, &eb);
    la.session_id = 0x12345678;
    la.session_set = true;

    uint8_t* tx = malloc(len ? len : 1);
    uint8_t* rx = malloc(len ? len : 1);
    for(size_t i = 0; i < len; i++) tx[i] = (uint8_t)(i * 31 + 7);

    SendArgs a = {&la, TCP_TYPE_PLAYDATE, tx, len, TcpErrIo};
    pthread_t t;
    pthread_create(&t, NULL, sender, &a);
    size_t got = 0;
    uint8_t type = 0xff;
    TcpResult r = tcp_recv_packet(&lb, TCP_TYPE_ANY, 2000, rx, len, &got, &type);
    pthread_join(t, NULL);

    char msg[96];
    snprintf(msg, sizeof(msg), "send/recv roundtrip, %zu bytes (session adopted)", len);
    CHECK(
        r == TcpOk && a.result == TcpOk && got == len && type == TCP_TYPE_PLAYDATE && memcmp(tx, rx, len) == 0 &&
            lb.session_set && lb.session_id == 0x12345678,
        msg);
    free(tx);
    free(rx);
    close(sv[0]);
    close(sv[1]);
}

// ---- simulated Tama doing the "Tama initiates" gift sequence ----
typedef struct {
    TcpLink* link;
    uint16_t tama_item;
    uint16_t seen_our_item;
    uint32_t seen_our_version;
    TcpResult result;
    bool skip_version; // behave like the "we initiate" case
} TamaArgs;

static void* tama_sim(void* p) {
    TamaArgs* a = p;
    TcpLink* l = a->link;
    uint8_t buf[16];
    size_t n;
    uint8_t t;
    TcpResult r;

    // packet 0: sets the session (flag), packet 1: some other 4 byte packet
    r = tcp_set_session(l, TCP_TYPE_GIFT);
    if(r != TcpOk) { a->result = r; return NULL; }
    uint8_t other[4] = {2, 0, 0, 0};
    r = tcp_send_packet(l, TCP_TYPE_GIFT, other, sizeof(other));
    if(r != TcpOk) { a->result = r; return NULL; }

    if(!a->skip_version) {
        uint8_t ver[4] = {7, 0, 0, 0};
        r = tcp_send_packet(l, TCP_TYPE_GIFT, ver, sizeof(ver)); // third packet: version
        if(r != TcpOk) { a->result = r; return NULL; }

        r = tcp_recv_packet(l, TCP_TYPE_GIFT, 3000, buf, sizeof(buf), &n, &t); // our version
        if(r != TcpOk || n != 4) { a->result = r ? r : TcpErrProtocol; return NULL; }
        a->seen_our_version = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8);

        uint8_t item[2] = {(uint8_t)a->tama_item, (uint8_t)(a->tama_item >> 8)};
        r = tcp_send_packet(l, TCP_TYPE_GIFT, item, sizeof(item));
        if(r != TcpOk) { a->result = r; return NULL; }

        r = tcp_echo_check(l, false); // Tama probes, app answers
        if(r != TcpOk) { a->result = r; return NULL; }

        r = tcp_recv_packet(l, TCP_TYPE_GIFT, 3000, buf, sizeof(buf), &n, &t); // our item
        if(r != TcpOk || n != 2) { a->result = r ? r : TcpErrProtocol; return NULL; }
        a->seen_our_item = (uint16_t)(buf[0] | (buf[1] << 8));
        a->result = TcpOk;
        return NULL;
    }

    // we-initiate variant: Tama sends nothing more, then receives version, item, answers echo, sends item
    r = tcp_recv_packet(l, TCP_TYPE_GIFT, 3000, buf, sizeof(buf), &n, &t); // our version
    if(r != TcpOk || n != 4) { a->result = r ? r : TcpErrProtocol; return NULL; }
    a->seen_our_version = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8);
    r = tcp_recv_packet(l, TCP_TYPE_GIFT, 3000, buf, sizeof(buf), &n, &t); // our item
    if(r != TcpOk || n != 2) { a->result = r ? r : TcpErrProtocol; return NULL; }
    a->seen_our_item = (uint16_t)(buf[0] | (buf[1] << 8));
    (void)tcp_echo_check(l, true);
    uint8_t item[2] = {(uint8_t)a->tama_item, (uint8_t)(a->tama_item >> 8)};
    a->result = tcp_send_packet(l, TCP_TYPE_GIFT, item, sizeof(item));
    return NULL;
}

static void gift_test(bool tama_initiates) {
    int sv[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    Ep ea = {sv[0], 11}, eb = {sv[1], 77};
    TcpLink app, tama;
    make_link(&app, &ea);
    make_link(&tama, &eb);
    TamaArgs ta = {&tama, 0x1234, 0, 0, TcpErrIo, !tama_initiates};
    pthread_t t;
    pthread_create(&t, NULL, tama_sim, &ta);

    uint16_t peer = 0;
    bool valid = false;
    TcpResult r = tcp_gift_exchange(&app, 5011 /* an item id */, &peer, &valid);
    pthread_join(t, NULL);

    CHECK(
        r == TcpOk && ta.result == TcpOk && valid && peer == 0x1234 && ta.seen_our_item == 5011 &&
            ta.seen_our_version == 1 && app.session_set && app.session_id == tama.session_id,
        tama_initiates ? "gift exchange, Tama initiates (version, items, echo, session adopted)"
                       : "gift exchange, we initiate (fallback path)");
    close(sv[0]);
    close(sv[1]);
}

static void* echo_responder(void* p) {
    TcpLink* l = p;
    tcp_echo_check(l, true);
    return NULL;
}

int main(void) {
    // ---- primitives ----
    CHECK(tcp_crc16((const uint8_t*)"123456789", 9) == 0xBB3D, "crc16 check value 0xBB3D (same as IL transcription)");

    uint8_t h[32];
    tcp_sha256((const uint8_t*)"abc", 3, h);
    static const uint8_t abc[32] = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40,
                                    0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17,
                                    0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
    CHECK(memcmp(h, abc, 32) == 0, "sha256(\"abc\") vector");
    tcp_sha256((const uint8_t*)"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, h);
    static const uint8_t two[32] = {0x24, 0x8d, 0x6a, 0x61, 0xd2, 0x06, 0x38, 0xb8, 0xe5, 0xc0, 0x26,
                                    0x93, 0x0c, 0x3e, 0x60, 0x39, 0xa3, 0x3c, 0xe4, 0x59, 0x64, 0xff,
                                    0x21, 0x67, 0xf6, 0xec, 0xed, 0xd4, 0x19, 0xdb, 0x06, 0xc1};
    CHECK(memcmp(h, two, 32) == 0, "sha256 56-byte (two block) vector");

    uint8_t d[100], o[100];
    for(int i = 0; i < 100; i++) d[i] = o[i] = (uint8_t)i;
    tcp_crypt(d, 100, 0xdeadbeef, SECRET, sizeof(SECRET) - 1);
    CHECK(memcmp(d, o, 100) != 0, "crypt changes data");
    tcp_crypt(d, 100, 0xdeadbeef, SECRET, sizeof(SECRET) - 1);
    CHECK(memcmp(d, o, 100) == 0, "crypt is symmetric");

    // ---- byte-exact match with the independent IL transcription ----
    uint8_t* buf = malloc(TCP_CHUNK_MAX);
    struct {
        uint32_t nonce, session;
        int setsess, type, index;
        const uint8_t *payload, *expect;
        size_t plen, elen;
    } vec[VEC_COUNT] = {
        {VEC0_NONCE, VEC0_SESSION, VEC0_SETSESSION, VEC0_TYPE, VEC0_INDEX, VEC0_PAYLOAD, VEC0_EXPECT, VEC0_PAYLOAD_LEN, sizeof(VEC0_EXPECT)},
        {VEC1_NONCE, VEC1_SESSION, VEC1_SETSESSION, VEC1_TYPE, VEC1_INDEX, VEC1_PAYLOAD, VEC1_EXPECT, VEC1_PAYLOAD_LEN, sizeof(VEC1_EXPECT)},
        {VEC2_NONCE, VEC2_SESSION, VEC2_SETSESSION, VEC2_TYPE, VEC2_INDEX, VEC2_PAYLOAD, VEC2_EXPECT, VEC2_PAYLOAD_LEN, sizeof(VEC2_EXPECT)},
    };
    for(int i = 0; i < VEC_COUNT; i++) {
        size_t n = tcp_chunk_encode(
            buf,
            vec[i].nonce,
            vec[i].session,
            (uint8_t)(vec[i].type | (vec[i].setsess ? TCP_FLAG_SET_SESSION : 0)),
            (uint8_t)vec[i].index,
            vec[i].payload,
            vec[i].plen,
            SECRET,
            sizeof(SECRET) - 1);
        char msg[80];
        snprintf(msg, sizeof(msg), "chunk bytes match IL reference vector %d (%zu bytes)", i, n);
        CHECK(n == vec[i].elen && memcmp(buf, vec[i].expect, n) == 0, msg);
    }

    // decode round trip + rejection cases
    uint8_t payload[5] = {1, 2, 3, 4, 5};
    size_t n = tcp_chunk_encode(buf, 0x11223344, 0xCAFEF00D, TCP_TYPE_GIFT, 3, payload, 5, SECRET, sizeof(SECRET) - 1);
    CHECK(buf[0] == 0x44 && buf[3] == 0x11, "nonce is little-endian and unencrypted");
    TcpChunk c;
    CHECK(
        tcp_chunk_decode(buf, n, SECRET, sizeof(SECRET) - 1, &c) && c.session_id == 0xCAFEF00D &&
            c.type == TCP_TYPE_GIFT && c.chunk_index == 3 && c.data_len == 5 && memcmp(c.data, payload, 5) == 0,
        "chunk decode round trip");
    n = tcp_chunk_encode(buf, 1, 2, 0, 0, payload, 5, SECRET, sizeof(SECRET) - 1);
    CHECK(!tcp_chunk_decode(buf, n, (const uint8_t*)"wrong", 5, &c), "wrong secret is rejected");
    n = tcp_chunk_encode(buf, 1, 2, 0, 0, payload, 5, SECRET, sizeof(SECRET) - 1);
    buf[n - 1] ^= 0x40;
    CHECK(!tcp_chunk_decode(buf, n, SECRET, sizeof(SECRET) - 1, &c), "corrupted payload fails CRC");
    free(buf);

    // ---- loopback transfers ----
    size_t sizes[] = {0, 2, 100, 0x1000, 0x1001, 10000, 0x3000 + 17};
    for(size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) roundtrip(sizes[i]);

    // ---- echo ----
    {
        int sv[2];
        assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        Ep ea = {sv[0], 5}, eb = {sv[1], 6};
        TcpLink la, lb;
        make_link(&la, &ea);
        make_link(&lb, &eb);
        pthread_t t;
        pthread_create(&t, NULL, echo_responder, &lb);
        CHECK(tcp_echo(&la) == TcpOk, "echo request/reply (requester + response-only peer)");
        pthread_join(t, NULL);
        close(sv[0]);
        close(sv[1]);
    }
    {
        int sv[2];
        assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        Ep ea = {sv[0], 5};
        TcpLink la;
        make_link(&la, &ea);
        la.retries = 1;
        la.echo_timeout_ms = 200;
        CHECK(tcp_echo(&la) == TcpErrTimeout, "echo with nobody listening times out");
        close(sv[0]);
        close(sv[1]);
    }

    // ---- gift exchange ----
    gift_test(true);
    gift_test(false);

    // ---- error handling ----
    {
        int sv[2];
        assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        Ep ea = {sv[0], 5}, eb = {sv[1], 6};
        TcpLink la, lb;
        make_link(&la, &ea);
        make_link(&lb, &eb);
        lb.secret = (const uint8_t*)"nope";
        lb.secret_len = 4;
        uint8_t tx[10] = {0}, rx[10];
        SendArgs a = {&la, TCP_TYPE_GIFT, tx, sizeof(tx), TcpOk};
        pthread_t t;
        pthread_create(&t, NULL, sender, &a);
        size_t got;
        uint8_t type;
        TcpResult r = tcp_recv_packet(&lb, TCP_TYPE_ANY, 2000, rx, sizeof(rx), &got, &type);
        pthread_join(t, NULL);
        CHECK(r == TcpErrProtocol && a.result == TcpErrCancelled, "mismatched secret: receiver errors, sender sees CAN");
        close(sv[0]);
        close(sv[1]);
    }
    {
        int sv[2];
        assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        Ep ea = {sv[0], 5}, eb = {sv[1], 6};
        TcpLink la, lb;
        make_link(&la, &ea);
        make_link(&lb, &eb);
        uint8_t tx[10] = {0}, rx[10];
        SendArgs a = {&la, TCP_TYPE_PLAYDATE, tx, sizeof(tx), TcpOk};
        pthread_t t;
        pthread_create(&t, NULL, sender, &a);
        size_t got;
        uint8_t type;
        TcpResult r = tcp_recv_packet(&lb, TCP_TYPE_GIFT, 2000, rx, sizeof(rx), &got, &type);
        pthread_join(t, NULL);
        CHECK(r == TcpErrProtocol && a.result == TcpErrCancelled, "unexpected packet type is NAKed, then cancelled");
        close(sv[0]);
        close(sv[1]);
    }
    {
        int sv[2];
        assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        Ep ea = {sv[0], 5};
        TcpLink la;
        make_link(&la, &ea);
        volatile bool stop = false;
        la.abort = &stop;
        stop = true;
        uint8_t rx[4];
        size_t got;
        uint8_t type;
        CHECK(tcp_recv_packet(&la, TCP_TYPE_ANY, 5000, rx, sizeof(rx), &got, &type) == TcpErrCancelled, "abort flag cancels a waiting receive");
        close(sv[0]);
        close(sv[1]);
    }
    {
        TcpLink l;
        memset(&l, 0, sizeof(l));
        CHECK(tcp_send_packet(&l, 0, NULL, 0) == TcpErrNoSecret, "no secret configured is reported (send)");
        CHECK(tcp_gift_exchange(&l, 1, NULL, NULL) == TcpErrNoSecret, "no secret configured is reported (gift)");
    }

    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
