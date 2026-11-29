#include "tcp_proto.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

// ---------------------------------------------------------------- SHA-256

typedef struct {
    uint32_t h[8];
    uint8_t buf[64];
    size_t buf_len;
    uint64_t total;
} Sha256;

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
    0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
    0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
    0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
    0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
    0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(Sha256* s, const uint8_t* p) {
    uint32_t w[64];
    for(int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    }
    for(int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
    uint32_t e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for(int i = 0; i < 64; i++) {
        uint32_t S1 = ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K256[i] + w[i];
        uint32_t S0 = ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    s->h[0] += a;
    s->h[1] += b;
    s->h[2] += c;
    s->h[3] += d;
    s->h[4] += e;
    s->h[5] += f;
    s->h[6] += g;
    s->h[7] += h;
}

static void sha256_init(Sha256* s) {
    static const uint32_t iv[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, iv, sizeof(iv));
    s->buf_len = 0;
    s->total = 0;
}

static void sha256_update(Sha256* s, const uint8_t* d, size_t len) {
    s->total += len;
    while(len) {
        size_t n = 64 - s->buf_len;
        if(n > len) n = len;
        memcpy(s->buf + s->buf_len, d, n);
        s->buf_len += n;
        d += n;
        len -= n;
        if(s->buf_len == 64) {
            sha256_block(s, s->buf);
            s->buf_len = 0;
        }
    }
}

static void sha256_final(Sha256* s, uint8_t out[32]) {
    uint64_t bits = s->total * 8;
    uint8_t pad = 0x80;
    sha256_update(s, &pad, 1);
    uint8_t zero = 0;
    while(s->buf_len != 56) sha256_update(s, &zero, 1);
    uint8_t lenb[8];
    for(int i = 0; i < 8; i++) lenb[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(s, lenb, 8);
    for(int i = 0; i < 8; i++) {
        out[i * 4] = (uint8_t)(s->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(s->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(s->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(s->h[i]);
    }
}

void tcp_sha256(const uint8_t* data, size_t len, uint8_t out[32]) {
    Sha256 s;
    sha256_init(&s);
    sha256_update(&s, data, len);
    sha256_final(&s, out);
}

// ---------------------------------------------------------------- CRC-16

uint16_t tcp_crc16(const uint8_t* data, size_t len) {
    // Rocksoft: width 16, poly 0x8005, init 0, refin/refout true, xorout 0 (a.k.a. CRC-16/ARC)
    uint16_t crc = 0;
    for(size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for(int b = 0; b < 8; b++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
    }
    return crc;
}

// ---------------------------------------------------------------- crypto

void tcp_crypt(uint8_t* data, size_t len, uint32_t nonce, const uint8_t* secret, size_t secret_len) {
    uint8_t ks[32];
    Sha256 s;
    uint8_t n[4] = {
        (uint8_t)nonce, (uint8_t)(nonce >> 8), (uint8_t)(nonce >> 16), (uint8_t)(nonce >> 24)};
    sha256_init(&s);
    sha256_update(&s, n, 4);
    sha256_update(&s, secret, secret_len);
    sha256_final(&s, ks);

    for(size_t i = 0; i < len; i++) {
        size_t k = i % 32;
        data[i] ^= ks[k];
        ks[k] = (uint8_t)(ks[k] * 2 + 1); // update used keystream byte
    }
}

// ---------------------------------------------------------------- chunks

static void put32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
static uint32_t get32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

size_t tcp_chunk_encode(
    uint8_t* out,
    uint32_t nonce,
    uint32_t session_id,
    uint8_t type,
    uint8_t chunk_index,
    const uint8_t* data,
    size_t data_len,
    const uint8_t* secret,
    size_t secret_len) {
    put32(out, nonce);
    uint8_t* hdr = out + TCP_NONCE_LEN;
    put32(hdr, session_id);
    hdr[4] = 'T';
    hdr[5] = 'C';
    hdr[6] = 'P';
    hdr[7] = type;
    hdr[8] = chunk_index;
    hdr[9] = (uint8_t)(0xff - chunk_index);
    uint16_t crc = tcp_crc16(data, data_len);
    hdr[10] = (uint8_t)crc;
    hdr[11] = (uint8_t)(crc >> 8);
    if(data_len) memcpy(hdr + TCP_HEADER_LEN, data, data_len);
    tcp_crypt(hdr, TCP_HEADER_LEN + data_len, nonce, secret, secret_len);
    return TCP_NONCE_LEN + TCP_HEADER_LEN + data_len;
}

bool tcp_chunk_decode(uint8_t* buf, size_t len, const uint8_t* secret, size_t secret_len, TcpChunk* out) {
    if(len < TCP_NONCE_LEN + TCP_HEADER_LEN) return false;
    uint32_t nonce = get32(buf);
    uint8_t* hdr = buf + TCP_NONCE_LEN;
    size_t body = len - TCP_NONCE_LEN;
    tcp_crypt(hdr, body, nonce, secret, secret_len);
    if(hdr[4] != 'T' || hdr[5] != 'C' || hdr[6] != 'P') return false;
    if((uint8_t)(hdr[8] + hdr[9]) != 0xff) return false;
    size_t dlen = body - TCP_HEADER_LEN;
    uint16_t crc = (uint16_t)(hdr[10] | (hdr[11] << 8));
    if(tcp_crc16(hdr + TCP_HEADER_LEN, dlen) != crc) return false;
    out->session_id = get32(hdr);
    out->type = hdr[7];
    out->chunk_index = hdr[8];
    out->data = hdr + TCP_HEADER_LEN;
    out->data_len = dlen;
    return true;
}

// ---------------------------------------------------------------- misc

const char* tcp_result_str(TcpResult r) {
    switch(r) {
    case TcpOk: return "OK";
    case TcpErrTimeout: return "Timeout (no reply)";
    case TcpErrCancelled: return "Cancelled";
    case TcpErrProtocol: return "Protocol error";
    case TcpErrTooBig: return "Packet too big";
    case TcpErrNoSecret: return "Secret not set";
    default: return "I/O error";
    }
}

void tcp_link_defaults(TcpLink* l) {
    l->cmd_timeout_ms = 2000;
    l->data_timeout_ms = 5000;
    l->echo_timeout_ms = 3000;
    l->retries = 3;
    l->gift_version_wait_ms = 2500;
    l->gift_item_wait_ms = 25000;
    l->gift_start_wait_ms = 60000;
    l->gift_linger_ms = 3000;
    l->pkt_patience_ms = 0;
    l->pkt_resend_ms = 15000;
    l->has_unread = false;
    l->session_id = 0;
    l->session_set = false;
}

#define TRACEF(l, ...) \
    do { \
        if((l)->trace) { \
            char _t[72]; \
            snprintf(_t, sizeof(_t), __VA_ARGS__); \
            (l)->trace((l)->ctx, _t); \
        } \
    } while(0)

#define LOGF(l, ...) \
    do { \
        if((l)->log || (l)->trace) { \
            char _b[48]; \
            snprintf(_b, sizeof(_b), __VA_ARGS__); \
            if((l)->log) (l)->log((l)->ctx, _b); \
            TRACEF(l, "# %s", _b); \
        } \
    } while(0)

// Trace one chunk: direction, index, type, length and, for tiny payloads, the bytes.
static void trace_chunk(TcpLink* l, char dir, unsigned idx, unsigned type, const uint8_t* d, size_t n) {
    if(!l->trace) return;
    char hex[20] = "";
    for(size_t i = 0; i < n && i < 8; i++) snprintf(hex + 2 * i, sizeof(hex) - 2 * i, "%02X", d[i]);
    TRACEF(l, "%c chunk idx=%u type=%02X len=%u %s", dir, idx, type, (unsigned)n, hex);
}

static bool aborted(const TcpLink* l) {
    return l->abort && *l->abort;
}

static void sleep_ms(TcpLink* l, uint32_t ms) {
    // sleep in slices so an abort is noticed quickly
    while(ms && !aborted(l)) {
        uint32_t s = ms > 50 ? 50 : ms;
        l->delay_ms(l->ctx, s);
        ms -= s;
    }
}

// ---------------------------------------------------------------- line IO

#define LINE_CAP 32

static bool write_line(TcpLink* l, const char* s) {
    char tmp[LINE_CAP + 4];
    int n = snprintf(tmp, sizeof(tmp), "%s\r\n", s);
    if(n <= 0 || n >= (int)sizeof(tmp)) return false;
    bool ok = l->write(l->ctx, (const uint8_t*)tmp, (size_t)n);
    TRACEF(l, "> %s%s", s, ok ? "" : " (write failed)");
    return ok;
}

// Read one non-empty line within timeout_ms in total. Like the device, keep only
// the most recent LINE_CAP-1 characters if a line is too long.
static TcpResult read_line(TcpLink* l, char* out, size_t cap, uint32_t timeout_ms) {
    if(l->has_unread) {
        l->has_unread = false;
        snprintf(out, cap, "%s", l->unread);
        return TcpOk;
    }
    size_t idx = 0;
    uint32_t start = l->now_ms(l->ctx);
    for(;;) {
        if(aborted(l)) return TcpErrCancelled;
        uint32_t el = l->now_ms(l->ctx) - start;
        if(el >= timeout_ms) return TcpErrTimeout;
        uint32_t slice = timeout_ms - el;
        if(slice > 100) slice = 100;
        uint8_t c;
        if(l->read(l->ctx, &c, 1, slice) != 1) continue;
        if(c == '\r') continue;
        if(c == '\n') {
            if(idx == 0) continue;
            out[idx] = 0;
            TRACEF(l, "< %s", out);
            return TcpOk;
        }
        if(idx == cap - 1) {
            memmove(out, out + 1, cap - 2);
            idx--;
        }
        out[idx++] = (char)c;
    }
}

static TcpResult read_exact(TcpLink* l, uint8_t* buf, size_t len, uint32_t timeout_ms) {
    size_t got = 0;
    uint32_t last = l->now_ms(l->ctx);
    while(got < len) {
        if(aborted(l)) return TcpErrCancelled;
        uint32_t el = l->now_ms(l->ctx) - last;
        if(el >= timeout_ms) return TcpErrTimeout;
        uint32_t slice = timeout_ms - el;
        if(slice > 100) slice = 100;
        size_t n = l->read(l->ctx, buf + got, len - got, slice);
        if(n) {
            got += n;
            last = l->now_ms(l->ctx); // timeout is between bytes, like the device
        }
    }
    return TcpOk;
}

typedef enum { LineOther, LineAck, LineNak, LineEnq, LineCan, LinePkt, LineEchoReq, LineEchoRep } LineKind;

// Strict numeric argument: one or more spaces, then 1..7 decimal digits, then optional
// trailing spaces and end of line. Anything else (missing, signed, hex, junk after the
// number, absurdly large) returns -1 so callers treat it as invalid.
static long parse_arg(const char* s) {
    if(*s != ' ') return -1;
    while(*s == ' ') s++;
    if(*s < '0' || *s > '9') return -1;
    long v = 0;
    int digits = 0;
    while(*s >= '0' && *s <= '9') {
        if(++digits > 7) return -1;
        v = v * 10 + (*s - '0');
        s++;
    }
    while(*s == ' ') s++;
    return *s == '\0' ? v : -1;
}

static LineKind classify(const char* s, long* arg) {
    *arg = -1;
    if(strncmp(s, "ACK", 3) == 0) return LineAck;
    if(strncmp(s, "NAK", 3) == 0) return LineNak;
    if(strncmp(s, "CAN", 3) == 0) return LineCan;
    if(strncmp(s, "ENQ", 3) == 0) {
        *arg = parse_arg(s + 3);
        return LineEnq;
    }
    if(strncmp(s, "PKT", 3) == 0) {
        *arg = parse_arg(s + 3);
        return LinePkt;
    }
    if(strncmp(s, "ECHO", 4) == 0) {
        if(strstr(s + 4, "REQ")) return LineEchoReq;
        if(strstr(s + 4, "REP")) return LineEchoRep;
    }
    return LineOther;
}

// ---------------------------------------------------------------- echo

TcpResult tcp_echo_check(TcpLink* l, bool response_only) {
    char line[LINE_CAP];
    long arg;
    for(unsigned attempt = 0; attempt < l->retries; attempt++) {
        uint32_t start = l->now_ms(l->ctx);
        if(!response_only && !write_line(l, "ECHO REQ")) return TcpErrIo;
        while(l->now_ms(l->ctx) - start < l->echo_timeout_ms) {
            TcpResult r = read_line(l, line, sizeof(line), 100);
            if(r == TcpErrCancelled) return r;
            if(r != TcpOk) continue;
            LineKind k = classify(line, &arg);
            if(k == LineEchoRep) return TcpOk;
            if(k == LinePkt) {
                // The Tama has moved on and is already sending its packet (a real Paradise did this
                // when our echo request came a little late). Keep the line for the receive step.
                snprintf(l->unread, sizeof(l->unread), "%s", line);
                l->has_unread = true;
                return TcpOk;
            }
            if(k == LineEchoReq && !write_line(l, "ECHO REP")) return TcpErrIo;
        }
    }
    return TcpErrTimeout;
}

// ---------------------------------------------------------------- send

static TcpResult send_packet_ex(
    TcpLink* l,
    uint8_t type,
    uint32_t session_id,
    const uint8_t* data,
    size_t len) {
    if(len > TCP_PACKET_MAX) return TcpErrTooBig;
    if(!l->secret || !l->secret_len) return TcpErrNoSecret;

    char line[LINE_CAP];
    char cmd[LINE_CAP];
    long arg;
    snprintf(cmd, sizeof(cmd), "PKT %u", (unsigned)len);

    // 1. PKT <len>, wait for ACK
    bool acked = false;
    if(l->pkt_patience_ms) {
        // Patient mode: the Tama may be waiting on the player, so do not flood it with lines.
        uint32_t t0 = l->now_ms(l->ctx);
        uint32_t next = t0;
        uint32_t resend = l->pkt_resend_ms ? l->pkt_resend_ms : l->pkt_patience_ms;
        while(!acked && l->now_ms(l->ctx) - t0 < l->pkt_patience_ms) {
            if((int32_t)(l->now_ms(l->ctx) - next) >= 0) {
                if(!write_line(l, cmd)) return TcpErrIo;
                next = l->now_ms(l->ctx) + resend;
            }
            TcpResult r = read_line(l, line, sizeof(line), 100);
            if(r == TcpErrCancelled) return r;
            if(r != TcpOk) continue;
            LineKind k = classify(line, &arg);
            if(k == LineAck) acked = true;
            else if(k == LineCan) return TcpErrCancelled;
            else if(k == LineEchoReq) write_line(l, "ECHO REP");
        }
    }
    for(unsigned attempt = 0; !l->pkt_patience_ms && attempt < l->retries && !acked; attempt++) {
        if(!write_line(l, cmd)) return TcpErrIo;
        uint32_t start = l->now_ms(l->ctx);
        while(l->now_ms(l->ctx) - start < l->cmd_timeout_ms) {
            TcpResult r = read_line(l, line, sizeof(line), 100);
            if(r == TcpErrCancelled) return r;
            if(r != TcpOk) continue;
            LineKind k = classify(line, &arg);
            if(k == LineAck) {
                acked = true;
                break;
            }
            if(k == LineCan) return TcpErrCancelled;
            if(k == LineEchoReq) write_line(l, "ECHO REP");
            if(k == LineNak) break; // resend PKT
        }
    }
    if(!acked) {
        write_line(l, "CAN");
        return TcpErrTimeout;
    }

    // 2. chunks
    uint8_t* out = malloc(TCP_CHUNK_MAX);
    if(!out) return TcpErrIo;
    TcpResult res = TcpOk;
    size_t off = 0;
    uint8_t index = 0;
    bool first = true;

    while(first || off < len) {
        first = false;
        size_t n = len - off;
        if(n > TCP_CHUNK_DATA_MAX) n = TCP_CHUNK_DATA_MAX;
        bool chunk_done = false;
        unsigned attempts = 0;
        while(!chunk_done && attempts < l->retries) {
            if(aborted(l)) {
                res = TcpErrCancelled;
                goto done;
            }
            size_t total = tcp_chunk_encode(
                out, l->rand32(l->ctx), session_id, type, index, data + off, n, l->secret, l->secret_len);
            if(!l->write(l->ctx, out, total)) {
                res = TcpErrIo;
                goto done;
            }
            trace_chunk(l, '>', index, type, data + off, n);
            uint32_t start = l->now_ms(l->ctx);
            bool resend = false;
            while(!resend && !chunk_done && l->now_ms(l->ctx) - start < l->data_timeout_ms) {
                TcpResult r = read_line(l, line, sizeof(line), 100);
                if(r == TcpErrCancelled) {
                    res = r;
                    goto done;
                }
                if(r != TcpOk) continue;
                LineKind k = classify(line, &arg);
                if(k == LineAck) {
                    chunk_done = true;
                } else if(k == LineNak) {
                    resend = true;
                } else if(k == LineEnq) {
                    size_t nchunks = len ? (len + TCP_CHUNK_DATA_MAX - 1) / TCP_CHUNK_DATA_MAX : 1;
                    if(arg < 0 || arg > 255 || (size_t)arg >= nchunks) {
                        write_line(l, "CAN");
                        res = TcpErrProtocol;
                        goto done;
                    }
                    index = (uint8_t)arg;
                    off = (size_t)arg * TCP_CHUNK_DATA_MAX;
                    n = len - off;
                    if(n > TCP_CHUNK_DATA_MAX) n = TCP_CHUNK_DATA_MAX;
                    resend = true;
                    attempts = 0;
                } else if(k == LineCan) {
                    res = TcpErrCancelled;
                    goto done;
                } else if(k == LineEchoReq) {
                    write_line(l, "ECHO REP");
                }
            }
            if(!chunk_done) attempts++;
        }
        if(!chunk_done) {
            write_line(l, "CAN");
            res = TcpErrTimeout;
            goto done;
        }
        off += n;
        index++;
    }
done:
    free(out);
    return res;
}

TcpResult tcp_send_packet(TcpLink* l, uint8_t type, const uint8_t* data, size_t len) {
    return send_packet_ex(l, type, l->session_set ? l->session_id : 0, data, len);
}

TcpResult tcp_set_session(TcpLink* l, uint8_t packet_type) {
    uint32_t id = l->rand32(l->ctx);
    uint8_t junk[2] = {(uint8_t)l->rand32(l->ctx), (uint8_t)l->rand32(l->ctx)};
    TcpResult r = send_packet_ex(l, (uint8_t)(packet_type | TCP_FLAG_SET_SESSION), id, junk, sizeof(junk));
    if(r == TcpOk) {
        l->session_id = id;
        l->session_set = true;
    }
    return r;
}

// ---------------------------------------------------------------- receive

TcpResult tcp_recv_packet(
    TcpLink* l,
    uint8_t expected_type,
    uint32_t wait_ms,
    uint8_t* buf,
    size_t buf_cap,
    size_t* out_len,
    uint8_t* out_type) {
    if(!l->secret || !l->secret_len) return TcpErrNoSecret;

    char line[LINE_CAP];
    long arg;
    size_t total = 0;
    uint32_t start = l->now_ms(l->ctx);
    uint32_t wait = wait_ms ? wait_ms : l->cmd_timeout_ms;

    for(;;) {
        uint32_t el = l->now_ms(l->ctx) - start;
        if(el >= wait) return TcpErrTimeout;
        TcpResult r = read_line(l, line, sizeof(line), wait - el);
        if(r != TcpOk) return r;
        LineKind k = classify(line, &arg);
        if(k == LineEchoReq) {
            write_line(l, "ECHO REP");
            continue;
        }
        if(k == LinePkt && arg >= 0) {
            total = (size_t)arg;
            break;
        }
    }
    if(total > TCP_PACKET_MAX || total > buf_cap) {
        write_line(l, "CAN");
        return TcpErrTooBig;
    }
    if(!write_line(l, "ACK")) return TcpErrIo;

    uint8_t* raw = malloc(TCP_CHUNK_MAX);
    if(!raw) return TcpErrIo;
    TcpResult res = TcpOk;
    size_t off = 0;
    unsigned counter = 0;
    unsigned bad = 0;
    bool first = true;

    while(first || off < total) {
        size_t n = total - off;
        if(n > TCP_CHUNK_DATA_MAX) n = TCP_CHUNK_DATA_MAX;
        size_t expect = TCP_NONCE_LEN + TCP_HEADER_LEN + n;

        TcpResult rr = read_exact(l, raw, expect, l->data_timeout_ms);
        bool ok = (rr == TcpOk);
        if(rr == TcpErrCancelled) {
            res = rr;
            goto done;
        }
        TcpChunk c = {0};
        if(ok) ok = tcp_chunk_decode(raw, expect, l->secret, l->secret_len, &c);
        if(ok) {
            uint8_t typ = c.type & 0x0F;
            if(expected_type && typ && typ != expected_type) ok = false;
            if(ok && l->session_set && c.session_id != l->session_id) ok = false;
        }
        if(!ok) {
            TRACEF(l, "< chunk bad (read %s, %u bytes)", rr == TcpOk ? "ok" : "timeout", (unsigned)expect);
            if(++bad >= l->retries) {
                write_line(l, "CAN");
                res = (rr == TcpOk) ? TcpErrProtocol : TcpErrTimeout; // wrong secret ends up here
                goto done;
            }
            write_line(l, "NAK");
            continue;
        }
        if(c.chunk_index != (uint8_t)counter) {
            char enq[LINE_CAP];
            snprintf(enq, sizeof(enq), "ENQ %u", counter);
            write_line(l, enq);
            continue;
        }
        trace_chunk(l, '<', c.chunk_index, c.type, c.data, c.data_len);
        if(!l->session_set) {
            l->session_id = c.session_id;
            l->session_set = true;
        }
        if(first && out_type) *out_type = c.type & 0x0F;
        first = false;
        memcpy(buf + off, c.data, c.data_len);
        off += c.data_len;
        counter++;
        bad = 0;
        write_line(l, "ACK");
    }
    if(out_len) *out_len = off;
done:
    free(raw);
    return res;
}

// ---------------------------------------------------------------- gift exchange
//
// Mirrors PatchiLab's RunGiftFlow (from its IL), all packets are type 2:
//
//   1. Receive a packet (any type)           -- the Tama starts talking first;
//   2. Receive another packet (any type)        its first chunk sets the session
//   3. Receive a type-2 packet, 4 bytes (the Tama's "version"), wait >= 2.5 s
//
//   If that arrived ("Tama initiates"):
//   4. Send our version: int32 1, 4 bytes (retried, 250 ms apart)
//   5. Receive the Tama's item id: uint16, 2 bytes, wait >= 25 s
//      (the player picks an item on the device and presses B)
//   6. Answer its echo (response-only echo check)
//   7. Send our item id: uint16, 2 bytes (patient PKT: one PKT, repeated every 15 s, up to 60 s)
//
//   Otherwise (we initiate):
//   4. Send version, 5. send item id, 6. echo check (we send REQ),
//   7. Receive the Tama's item id (any size accepted; used if 2 bytes)
//
// Integers are little-endian (BitConverter on x86).

static TcpResult send_retry(TcpLink* l, const uint8_t* data, size_t len, unsigned tries, uint32_t gap_ms) {
    TcpResult last = TcpErrTimeout;
    for(unsigned i = 0; i < tries; i++) {
        last = tcp_send_packet(l, TCP_TYPE_GIFT, data, len);
        if(last == TcpOk || last == TcpErrCancelled || last == TcpErrNoSecret) return last;
        sleep_ms(l, gap_ms);
        if(aborted(l)) return TcpErrCancelled;
    }
    return last;
}

// Our item: the Tama only accepts it once the player has chosen on the device, which can take a
// while. A real Paradise log showed that repeating PKT/CAN every 2 s during that wait made it
// reject the data chunk afterwards, so send one PKT, repeat only slowly, and never send CAN early.
static TcpResult send_item(TcpLink* l, const uint8_t* item, size_t len) {
    l->pkt_patience_ms = 60000;
    TcpResult r = send_retry(l, item, len, 1, 0);
    l->pkt_patience_ms = 0;
    return r;
}

// After the exchange the Tama is still on the link while the player picks "Don't Give".
// Keep answering its echo checks (it pings every few seconds while idle) and report any other line.
static void gift_linger(TcpLink* l) {
    if(!l->gift_linger_ms) return;
    LOGF(l, "Choose on Tama (Back=end)");
    char line[LINE_CAP];
    long arg;
    uint32_t start = l->now_ms(l->ctx);
    while(!aborted(l) && l->now_ms(l->ctx) - start < l->gift_linger_ms) {
        if(read_line(l, line, sizeof(line), 200) != TcpOk) continue;
        LineKind k = classify(line, &arg);
        if(k == LineEchoReq) {
            write_line(l, "ECHO REP");
            LOGF(l, "Answered echo");
        } else if(k != LineEchoRep) {
            LOGF(l, "Tama: %.30s", line);
        }
    }
}

TcpResult tcp_gift_exchange(TcpLink* l, uint16_t our_item_id, uint16_t* peer_item_id, bool* peer_item_valid) {
    if(!l->secret || !l->secret_len) return TcpErrNoSecret;
    if(peer_item_valid) *peer_item_valid = false;

    uint8_t rx[16];
    size_t rxlen = 0;
    uint8_t rxtype = 0;
    TcpResult r;

    LOGF(l, "Receive packet 0...");
    // The user starts the gift on the Tama by hand, so wait long for the first packet.
    uint32_t start_wait = l->gift_start_wait_ms > l->cmd_timeout_ms ? l->gift_start_wait_ms : l->cmd_timeout_ms;
    r = tcp_recv_packet(l, TCP_TYPE_ANY, start_wait, rx, sizeof(rx), &rxlen, &rxtype);
    if(r != TcpOk) return r;
    LOGF(l, "Receive packet 1...");
    r = tcp_recv_packet(l, TCP_TYPE_ANY, 0, rx, sizeof(rx), &rxlen, &rxtype);
    if(r != TcpOk) return r;

    LOGF(l, "Waiting for version");
    uint32_t wait = l->gift_version_wait_ms > l->cmd_timeout_ms ? l->gift_version_wait_ms : l->cmd_timeout_ms;
    r = tcp_recv_packet(l, TCP_TYPE_GIFT, wait, rx, sizeof(rx), &rxlen, &rxtype);
    if(r == TcpErrCancelled) return r;

    uint8_t version[4] = {1, 0, 0, 0};
    uint8_t item[2] = {(uint8_t)our_item_id, (uint8_t)(our_item_id >> 8)};
    uint32_t item_wait = l->gift_item_wait_ms > l->data_timeout_ms ? l->gift_item_wait_ms : l->data_timeout_ms;

    if(r == TcpOk && rxlen == 4) {
        uint32_t ver = (uint32_t)rx[0] | ((uint32_t)rx[1] << 8) | ((uint32_t)rx[2] << 16) | ((uint32_t)rx[3] << 24);
        LOGF(l, "Tama version=%u", (unsigned)ver);
        r = send_retry(l, version, sizeof(version), l->retries, 250);
        if(r != TcpOk) return r;

        LOGF(l, "Pick item, press B");
        r = tcp_recv_packet(l, TCP_TYPE_GIFT, item_wait, rx, sizeof(rx), &rxlen, &rxtype);
        if(r != TcpOk) return r;
        if(rxlen != 2) return TcpErrProtocol;
        uint16_t peer = (uint16_t)(rx[0] | (rx[1] << 8));
        if(peer_item_id) *peer_item_id = peer;
        if(peer_item_valid) *peer_item_valid = true;
        LOGF(l, "Tama item 0x%04X", peer);

        (void)tcp_echo_check(l, true); // result ignored, like PatchiLab
        r = send_item(l, item, sizeof(item));
        if(r == TcpOk) gift_linger(l);
        return r;
    }

    // we initiate
    LOGF(l, "Sending version");
    r = send_retry(l, version, sizeof(version), l->retries, 250);
    if(r != TcpOk) return r;
    LOGF(l, "Sending item id");
    r = send_item(l, item, sizeof(item));
    if(r != TcpOk) return r;
    LOGF(l, "Echo check...");
    (void)tcp_echo_check(l, false);
    r = tcp_recv_packet(l, TCP_TYPE_GIFT, item_wait, rx, sizeof(rx), &rxlen, &rxtype);
    if(r != TcpOk) return r;
    if(rxlen == 2) {
        uint16_t peer = (uint16_t)(rx[0] | (rx[1] << 8));
        if(peer_item_id) *peer_item_id = peer;
        if(peer_item_valid) *peer_item_valid = true;
        LOGF(l, "Tama item 0x%04X", peer);
    }
    gift_linger(l);
    return TcpOk;
}
