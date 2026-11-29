// Tamagotchi Paradise "TCP" prongs protocol, portable C (no Flipper deps).
//
// Sources:
//  - GMMan/tama-para-research  protocols/tcp.md  (transport + packet types)
//  - Behaviour of PatchiLab.dll, read from its disassembled IL: header layout,
//    keystream update, CRC, timeouts/retries, and the gift exchange sequence.
//
// Tested on a real Paradise (ping and gift exchange).
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define TCP_BAUD 460800u /* 8-N-1, no flow control, 3.3V logic */
#define TCP_CHUNK_DATA_MAX 0x1000u
#define TCP_PACKET_MAX 0x100000u
#define TCP_HEADER_LEN 12u
#define TCP_NONCE_LEN 4u
#define TCP_CHUNK_MAX (TCP_NONCE_LEN + TCP_HEADER_LEN + TCP_CHUNK_DATA_MAX)

// Packet types (low 4 bits of header.type)
#define TCP_TYPE_ANY 0x0 /* as "expected type": accept anything */
#define TCP_TYPE_PLAYDATE 0x1
#define TCP_TYPE_GIFT 0x2
#define TCP_TYPE_DOWNLOAD 0x3
#define TCP_TYPE_MINIGAME 0x4
#define TCP_TYPE_FACTORY 0xF
// Flags in header.type
#define TCP_FLAG_SET_SESSION 0x10
#define TCP_FLAG_CONNECTIONLESS 0x20

typedef enum {
    TcpOk = 0,
    TcpErrTimeout,
    TcpErrCancelled,
    TcpErrProtocol,
    TcpErrTooBig,
    TcpErrNoSecret,
    TcpErrIo,
} TcpResult;

const char* tcp_result_str(TcpResult r);

// ---- primitives (public so they can be unit tested) ----
uint16_t tcp_crc16(const uint8_t* data, size_t len); // CRC-16/ARC (PatchiLab "Crc16IBM")
void tcp_sha256(const uint8_t* data, size_t len, uint8_t out[32]);

// XOR (en|de)crypt in place. keystream = SHA256(nonce LE bytes || secret);
// each used keystream byte is updated to (b*2+1)&0xFF.
void tcp_crypt(uint8_t* data, size_t len, uint32_t nonce, const uint8_t* secret, size_t secret_len);

typedef struct {
    uint32_t session_id;
    uint8_t type; // full byte, includes flag bits
    uint8_t chunk_index;
    const uint8_t* data; // points into the caller's buffer after decode
    size_t data_len;
} TcpChunk;

// nonce(4) + encrypt(header(12) + data). Returns total length written to out.
size_t tcp_chunk_encode(
    uint8_t* out, // at least TCP_CHUNK_MAX
    uint32_t nonce,
    uint32_t session_id,
    uint8_t type, // include flag bits yourself
    uint8_t chunk_index,
    const uint8_t* data,
    size_t data_len,
    const uint8_t* secret,
    size_t secret_len);

// Decrypts buf in place; validates magic, index complement and CRC.
bool tcp_chunk_decode(uint8_t* buf, size_t len, const uint8_t* secret, size_t secret_len, TcpChunk* out);

// ---- transport ----
typedef struct TcpLink {
    // I/O + environment, provided by the platform
    bool (*write)(void* ctx, const uint8_t* buf, size_t len);
    size_t (*read)(void* ctx, uint8_t* buf, size_t len, uint32_t timeout_ms); // 0 = timeout
    uint32_t (*rand32)(void* ctx);
    uint32_t (*now_ms)(void* ctx);
    void (*delay_ms)(void* ctx, uint32_t ms);
    void (*log)(void* ctx, const char* msg); // optional: short status messages for the UI
    void (*trace)(void* ctx, const char* msg); // optional: everything (lines, chunks, status) for a log file
    void* ctx;
    volatile bool* abort; // optional; set true to cancel a running operation

    const uint8_t* secret;
    size_t secret_len;

    // Timing, defaults match PatchiLab (see tcp_link_defaults)
    uint32_t cmd_timeout_ms; // wait for a command line (PKT / ACK ...)
    uint32_t data_timeout_ms; // wait for chunk bytes / chunk ACK
    uint32_t echo_timeout_ms; // one echo attempt
    uint8_t retries;
    uint32_t gift_version_wait_ms; // wait for the Tama's version packet (2500)
    uint32_t gift_item_wait_ms; // wait for the Tama's item id (25000)
    uint32_t gift_start_wait_ms; // wait for the Tama to begin a gift (60000; Back cancels)
    uint32_t gift_linger_ms; // keep answering the Tama's echo checks after a gift (3000; Back ends it)
    // Patient PKT mode (0 = off, classic: PKT up to `retries` times, then CAN). When set, a send
    // writes "PKT n" once, repeats it only every pkt_resend_ms, sends no CAN, and waits up to
    // pkt_patience_ms for the ACK. Used when the Tama is waiting on the player.
    uint32_t pkt_patience_ms;
    uint32_t pkt_resend_ms;

    // One received line pushed back (an echo check that sees the Tama's "PKT n" hands it on)
    char unread[32];
    bool has_unread;

    // Session: adopted from the first valid chunk received, used on all sends
    uint32_t session_id;
    bool session_set;
} TcpLink;

void tcp_link_defaults(TcpLink* l); // zero-fills timing/session fields, sets defaults

// ECHO REQ/REP. response_only=true only answers incoming requests (used when the
// peer is the one probing). Returns TcpOk once an ECHO REP is seen.
TcpResult tcp_echo_check(TcpLink* l, bool response_only);
static inline TcpResult tcp_echo(TcpLink* l) {
    return tcp_echo_check(l, false);
}

// Send one packet (PKT line + encrypted chunks). `type` may include flag bits.
TcpResult tcp_send_packet(TcpLink* l, uint8_t type, const uint8_t* data, size_t len);

// Receive one packet. expected_type 0 accepts any; a received type of 0 is always
// accepted. wait_ms: how long to wait for the PKT line (0 = cmd_timeout_ms).
TcpResult tcp_recv_packet(
    TcpLink* l,
    uint8_t expected_type,
    uint32_t wait_ms,
    uint8_t* buf,
    size_t buf_cap,
    size_t* out_len,
    uint8_t* out_type);

// Initiator-side set-session (random ID, 2 random payload bytes). Not used by
// the gift exchange, where the Tama's session is adopted.
TcpResult tcp_set_session(TcpLink* l, uint8_t packet_type);

// Gift exchange, mirroring PatchiLab's RunGiftFlow. See tcp_proto.c.
// peer_item_id is set when a 2-byte item id was received (peer_item_valid says so).
TcpResult tcp_gift_exchange(TcpLink* l, uint16_t our_item_id, uint16_t* peer_item_id, bool* peer_item_valid);
