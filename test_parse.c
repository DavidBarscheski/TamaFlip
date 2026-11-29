// Throwaway probe for the review. Includes the real tcp_proto.c so the static
// classify() and the send/receive paths are the ones under test.
#define _POSIX_C_SOURCE 200809L
#include "tcp_proto.c"

#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <stdio.h>
#include <signal.h>

typedef struct { int fd; uint32_t seed; } Ep;
static bool ep_write(void* c, const uint8_t* b, size_t n) { Ep* e = c; while(n) { ssize_t w = write(e->fd, b, n); if(w <= 0) return false; b += w; n -= (size_t)w; } return true; }
static size_t ep_read(void* c, uint8_t* b, size_t n, uint32_t t) { Ep* e = c; struct pollfd p = {.fd = e->fd, .events = POLLIN}; if(poll(&p, 1, (int)t) <= 0) return 0; ssize_t r = read(e->fd, b, n); return r > 0 ? (size_t)r : 0; }
static uint32_t ep_rand(void* c) { Ep* e = c; e->seed = e->seed * 1664525u + 1013904223u; return e->seed; }
static uint32_t ep_now(void* c) { (void)c; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u); }
static void ep_delay(void* c, uint32_t ms) { (void)c; struct timespec ts = {.tv_sec = ms / 1000u, .tv_nsec = (long)(ms % 1000u) * 1000000L}; nanosleep(&ts, NULL); }
static const uint8_t SECRET[] = "test-secret-not-the-real-one";
static void make_link(TcpLink* l, Ep* e) {
    memset(l, 0, sizeof(*l));
    l->write = ep_write; l->read = ep_read; l->rand32 = ep_rand; l->now_ms = ep_now; l->delay_ms = ep_delay; l->ctx = e;
    l->secret = SECRET; l->secret_len = sizeof(SECRET) - 1;
    tcp_link_defaults(l);
    l->cmd_timeout_ms = 600; l->data_timeout_ms = 1500; l->echo_timeout_ms = 600;
}

static const char* kn[] = {"Other", "Ack", "Nak", "Enq", "Can", "Pkt", "EchoReq", "EchoRep"};

// ---- sender-side probe: peer answers chunk 1 with a bare "ENQ" ----
typedef struct { int fd; int seen[16]; int nseen; } Peer;
static bool peer_line(Peer* p, char* out, size_t cap) {
    size_t i = 0; uint8_t c;
    for(;;) { if(read(p->fd, &c, 1) != 1) return false; if(c == '\r') continue; if(c == '\n') { out[i] = 0; return true; } if(i + 1 < cap) out[i++] = (char)c; }
}
static bool peer_exact(Peer* p, uint8_t* b, size_t n) { size_t g = 0; while(g < n) { ssize_t r = read(p->fd, b + g, n - g); if(r <= 0) return false; g += (size_t)r; } return true; }
static void* peer_enq_bare(void* a) {
    Peer* p = a; char line[40]; uint8_t* raw = malloc(TCP_CHUNK_MAX); TcpChunk c;
    peer_line(p, line, sizeof(line)); // PKT 8192
    write(p->fd, "ACK\r\n", 5);
    for(int step = 0; step < 4; step++) {
        size_t n = TCP_NONCE_LEN + TCP_HEADER_LEN + TCP_CHUNK_DATA_MAX;
        if(!peer_exact(p, raw, n)) break;
        if(!tcp_chunk_decode(raw, n, SECRET, sizeof(SECRET) - 1, &c)) break;
        p->seen[p->nseen++] = c.chunk_index;
        if(step == 1) write(p->fd, "ENQ\r\n", 5); // malformed: no argument
        else write(p->fd, "ACK\r\n", 5);
    }
    free(raw); return NULL;
}
typedef struct { TcpLink* l; uint8_t* d; size_t n; TcpResult r; } Snd;
static void* snd(void* a) { Snd* s = a; s->r = tcp_send_packet(s->l, TCP_TYPE_GIFT, s->d, s->n); return NULL; }

// ---- receiver-side probe: peer sends bare "PKT" then an empty chunk ----
static void* peer_pkt_bare(void* a) {
    Peer* p = a; uint8_t out[TCP_CHUNK_MAX]; char line[40];
    write(p->fd, "PKT\r\n", 5);
    peer_line(p, line, sizeof(line)); // expect ACK
    size_t n = tcp_chunk_encode(out, 1, 0x1111, TCP_TYPE_GIFT, 0, NULL, 0, SECRET, sizeof(SECRET) - 1);
    write(p->fd, out, n);
    peer_line(p, line, sizeof(line)); // ACK for chunk
    return NULL;
}




// Slow Tama: reads nothing for 3 s (like a player still choosing), then looks at what piled up.
static int slow_pkts, slow_cans, slow_chunk_ok;
static void* peer_slow(void* a) {
    Peer* p = a; char buf[256]; uint8_t* raw = malloc(TCP_CHUNK_MAX); TcpChunk c;
    struct timespec ts = {.tv_sec = 3, .tv_nsec = 0}; nanosleep(&ts, NULL);
    ssize_t n = read(p->fd, buf, sizeof(buf) - 1); if(n < 0) n = 0; buf[n] = 0;
    for(const char* s = buf; (s = strstr(s, "PKT")); s++) slow_pkts++;
    for(const char* s = buf; (s = strstr(s, "CAN")); s++) slow_cans++;
    write(p->fd, "ACK\r\n", 5);
    size_t want = TCP_NONCE_LEN + TCP_HEADER_LEN + 2;
    if(peer_exact(p, raw, want) && tcp_chunk_decode(raw, want, SECRET, sizeof(SECRET) - 1, &c) && c.data_len == 2) slow_chunk_ok = 1;
    write(p->fd, "ACK\r\n", 5);
    free(raw); return NULL;
}

// Tama that answers our ECHO REQ with its own "PKT 2" (it has already moved on).
static void* peer_pkt_for_echo(void* a) {
    Peer* p = a; char line[40];
    peer_line(p, line, sizeof(line)); // ECHO REQ
    write(p->fd, "PKT 2\r\n", 7);
    return NULL;
}
static char linger_reply[40];
static void* peer_echo(void* a) {
    Peer* p = a;
    write(p->fd, "ECHO REQ\r\n", 10);
    if(!peer_line(p, linger_reply, sizeof(linger_reply))) linger_reply[0] = 0;
    return NULL;
}
static char tracebuf[4096]; static size_t tracelen;
static void trace_cb(void* c, const char* m) { (void)c; tracelen += (size_t)snprintf(tracebuf + tracelen, sizeof(tracebuf) - tracelen, "%s\n", m); }
static int fails = 0;
#define CHECK(c, m) do { if(!(c)) { printf("FAIL: %s\n", m); fails++; } else printf("ok:   %s\n", m); } while(0)
static void cl(const char* s, LineKind k, long a, const char* m) { long arg; LineKind kk = classify(s, &arg); CHECK(kk == k && arg == a, m); }
int main(void) {
    signal(SIGPIPE, SIG_IGN);
    cl("ENQ 2", LineEnq, 2, "ENQ 2 valid");
    cl("ENQ   2  ", LineEnq, 2, "ENQ with extra spaces valid");
    cl("ENQ", LineEnq, -1, "bare ENQ invalid");
    cl("ENQ abc", LineEnq, -1, "ENQ abc invalid");
    cl("ENQ -5", LineEnq, -1, "ENQ -5 invalid");
    cl("ENQ 2junk", LineEnq, -1, "ENQ 2junk invalid");
    cl("ENQ99", LineEnq, -1, "ENQ99 (no space) invalid");
    cl("ENQ 99999999999999", LineEnq, -1, "ENQ overflow invalid");
    cl("PKT 4096", LineEnq + 0 == 3 ? LinePkt : LinePkt, 4096, "PKT 4096 valid");
    cl("PKT", LinePkt, -1, "bare PKT invalid");
    cl("PKT +7", LinePkt, -1, "PKT +7 invalid");
    cl("PKT 0x10", LinePkt, -1, "PKT 0x10 invalid");
    cl("PKT 12junk", LinePkt, -1, "PKT 12junk invalid");
    cl("PKT 4294967297", LinePkt, -1, "PKT huge invalid");
    cl("PKT 0", LinePkt, 0, "PKT 0 valid (empty packet)");
    {
        int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        Ep ea = {sv[0], 1}; TcpLink l; make_link(&l, &ea);
        Peer p = {sv[1], {0}, 0}; pthread_t tp, ts;
        uint8_t* data = calloc(2 * TCP_CHUNK_DATA_MAX, 1);
        Snd s = {&l, data, 2 * TCP_CHUNK_DATA_MAX, TcpErrIo};
        pthread_create(&tp, NULL, peer_enq_bare, &p); pthread_create(&ts, NULL, snd, &s);
        pthread_join(ts, NULL); close(sv[0]); pthread_join(tp, NULL); close(sv[1]);
        CHECK(s.r == TcpErrProtocol, "sender: bare ENQ -> protocol error (no silent rewind)");
        CHECK(!(p.nseen >= 3), "sender: did not resend from chunk 0");
        free(data);
    }
    {
        int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        Ep eb = {sv[0], 2}; TcpLink l; make_link(&l, &eb);
        Peer p = {sv[1], {0}, 0}; pthread_t tp;
        pthread_create(&tp, NULL, peer_pkt_bare, &p);
        uint8_t buf[8]; size_t got = 99; uint8_t type = 0xff;
        TcpResult r = tcp_recv_packet(&l, TCP_TYPE_ANY, 800, buf, sizeof(buf), &got, &type);
        close(sv[0]); pthread_join(tp, NULL); close(sv[1]);
        CHECK(r == TcpErrTimeout, "receiver: bare PKT ignored (times out, not accepted)");
    }
    {
        int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        Ep ec = {sv[0], 3}; TcpLink l; make_link(&l, &ec); l.gift_linger_ms = 1200; l.trace = trace_cb; tracelen = 0; tracebuf[0] = 0;
        Peer p = {sv[1], {0}, 0}; pthread_t tp;
        linger_reply[0] = 0;
        pthread_create(&tp, NULL, peer_echo, &p);
        uint32_t t0 = ep_now(NULL);
        gift_linger(&l);
        uint32_t dt = ep_now(NULL) - t0;
        pthread_join(tp, NULL); close(sv[0]); close(sv[1]);
        CHECK(strcmp(linger_reply, "ECHO REP") == 0, "linger: answers the Tama's ECHO REQ");
        CHECK(dt >= 1000 && dt < 3000, "linger: runs for about gift_linger_ms");
        CHECK(strstr(tracebuf, "< ECHO REQ") && strstr(tracebuf, "> ECHO REP"), "trace: lines in both directions are logged");
        printf("--- trace sample ---\n%s--------------------\n", tracebuf);
    }
    {
        int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        Ep ed = {sv[0], 4}; TcpLink l; make_link(&l, &ed);
        l.pkt_patience_ms = 8000; l.pkt_resend_ms = 2000;
        Peer p = {sv[1], {0}, 0}; pthread_t tp;
        pthread_create(&tp, NULL, peer_slow, &p);
        uint8_t item[2] = {0x61, 0x1F};
        TcpResult r = tcp_send_packet(&l, TCP_TYPE_GIFT, item, sizeof(item));
        pthread_join(tp, NULL); close(sv[0]); close(sv[1]);
        CHECK(r == TcpOk, "patient PKT: send succeeds when the Tama ACKs after 3 s");
        CHECK(slow_cans == 0, "patient PKT: no CAN sent while waiting");
        CHECK(slow_pkts >= 1 && slow_pkts <= 2, "patient PKT: at most 2 PKT lines queued during the wait");
        CHECK(slow_chunk_ok, "patient PKT: chunk arrives intact after the ACK");
    }
    {
        int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        Ep ee = {sv[0], 5}; TcpLink l; make_link(&l, &ee);
        Peer p = {sv[1], {0}, 0}; pthread_t tp;
        pthread_create(&tp, NULL, peer_pkt_for_echo, &p);
        TcpResult r = tcp_echo_check(&l, false);
        char got[40] = ""; TcpResult r2 = read_line(&l, got, sizeof(got), 500);
        pthread_join(tp, NULL); close(sv[0]); close(sv[1]);
        CHECK(r == TcpOk, "echo check: ends at once when the Tama starts its own PKT");
        CHECK(r2 == TcpOk && strcmp(got, "PKT 2") == 0, "echo check: the PKT line is handed on to the next read");
    }
    printf("%s (%d failures)\n", fails ? "FAILED" : "ALL PASSED", fails);
    return fails != 0;
}
