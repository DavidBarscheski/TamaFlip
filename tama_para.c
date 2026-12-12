// TamaFlip: Tamagotchi Paradise gift tool for Flipper Zero.
//
// Wiring (Flipper GPIO header, USART): pin 13 = TX, pin 14 = RX, pin 8/11/18 = GND.
// Paradise prongs, left to right: TX, GND, RX. Cross them over:
//   Flipper TX (13)  ->  right prong (Paradise RX)
//   Flipper RX (14)  ->  left prong  (Paradise TX)
//   Flipper GND      ->  middle prong
// Do NOT connect the Flipper's 3V3/5V pins. 3.3V logic, 460800 8N1.
//
// The protocol secret is read from the SD card (see README), not compiled in.
//
// Screens: menu (gift count / category / item / Send gift or Ping), a live "what to do on the Tama" screen with
// a countdown while an action runs, and a result screen.

#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <input/input.h>
#include <expansion/expansion.h>
#include <storage/storage.h>
#include <stdio.h>
#include <string.h>

#include "tcp_proto.h"
#include "tama_items.h"

#define RX_BUF_SIZE 8192
#define SECRET_PATH APP_DATA_PATH("secret.txt")
#define SECRET_MAX 64
#define LOG_PATH APP_DATA_PATH("log.txt")
#define LOG_MAX_BYTES 65536
#define SETTINGS_PATH APP_DATA_PATH("settings.txt") // one character: 1 = screen flipped
#define ICON_PATH APP_DATA_PATH("icons.bin") // optional item pictures, built by tools/make_icons.py
#define ICON_W 24
#define ICON_H 24
#define ICON_BYTES (ICON_W / 8 * ICON_H)
#define ICON_HDR 8
#define FLIP_HOLD_MS 2000 // hold Up this long (after the long-press event) to flip the screen
#define QUEUE_MAX 99
#define UI_WAIT_MS 60000 // the app waits this long for the Tama to start and for the player to choose

typedef enum { ActPing, ActGift } Action;

typedef enum {
    PhaseIdle = 0,
    PhaseWaitStart, // waiting for the player to start Sent Gift on the Tama
    PhaseHandshake, // talking to the Tama
    PhaseWaitChoose, // waiting for the player to choose on the Tama
    PhaseFinishing,
    PhasePing,
} Phase;

typedef enum { ResultNone = 0, ResultOk, ResultFail, ResultCancelled } ResultKind;

typedef enum {
    RowTimes = 0,
    RowType,
    RowItem,
    RowAction,
    RowCount,
} Row;

typedef struct {
    FuriMutex* mutex;
    ViewPort* view_port;
    FuriMessageQueue* input_queue;

    FuriHalSerialHandle* serial;
    FuriStreamBuffer* rx;

    FuriThread* worker;
    volatile bool busy;
    volatile bool cancel;

    uint8_t secret[SECRET_MAX];
    size_t secret_len;
    char secret_msg[44]; // why the secret is not usable (or how many chars it has); never its contents

    // Log file for the running action (worker thread only); never contains the secret
    Storage* log_storage;
    File* log_file;
    uint32_t log_t0;
    // Log lines are collected in RAM and written to the SD card only when the action ends:
    // an SD write inside the exchange can stall for 100+ ms, and the Tama only waits ~100 ms
    // for our next line after it ACKs our item.
    char log_buf[4096];
    uint16_t log_len;

    // menu state
    uint8_t row;
    uint8_t times; // how many times to send the item (1..QUEUE_MAX)
    uint8_t type; // item category
    uint16_t item; // index into TAMA_ITEMS (always of the selected type)
    bool act_ping; // Action row: false = Send gift, true = Ping
    uint8_t icon[ICON_BYTES]; // picture of the selected item (XBM, 1 = black)
    bool icon_ok; // false when icons.bin is missing or has no picture for this item
    bool flip; // screen turned 180 degrees (hold Up on the menu); saved on the SD card
    bool up_held; // Up was held long: ignore its auto-repeat so the cursor does not run away
    bool flip_pending; // Up is being held for the flip: the header shows a hint
    bool flip_done; // the flip already happened during this hold
    uint32_t up_t0; // tick when the hold started

    // running / result state (guarded by mutex)
    uint8_t run_action;
    uint16_t run_item;
    uint8_t q_total; // queue size of the running/finished run
    uint8_t q_done; // gifts sent so far
    uint8_t q_try; // 1-based index of the gift being tried
    volatile uint8_t phase;
    uint32_t phase_t0;
    bool show_result;
    uint8_t result_kind;
    uint8_t result_action;
    uint16_t result_item;
    char result_reason[44];
} App;

// ------------------------------------------------------------ item helpers

static uint16_t items_of_type(uint8_t type, uint16_t* first) {
    uint16_t n = 0;
    *first = 0;
    for(uint16_t i = 0; i < TAMA_ITEM_COUNT; i++) {
        if(TAMA_ITEMS[i].type == type) {
            if(n == 0) *first = i;
            n++;
        }
    }
    return n;
}

static void select_type(App* app, int delta) {
    int t = (int)app->type + delta;
    if(t < 0) t = TAMA_ITEM_TYPE_COUNT - 1;
    if(t >= TAMA_ITEM_TYPE_COUNT) t = 0;
    app->type = (uint8_t)t;
    uint16_t first;
    items_of_type(app->type, &first);
    app->item = first;
}

static void select_item(App* app, int delta) {
    uint16_t first;
    uint16_t n = items_of_type(app->type, &first);
    if(!n) return;
    int rel = (int)app->item - (int)first + delta;
    rel %= (int)n;
    if(rel < 0) rel += n;
    app->item = (uint16_t)(first + rel);
}

// Loads the picture of the selected item from icons.bin (optional). Without the file, or without a
// picture for this item, icon_ok is false and the screens use the plain layout.
static void load_icon(App* app) {
    uint8_t tmp[ICON_BYTES];
    bool ok = false;
    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* file = storage_file_alloc(storage);
    if(storage_file_open(file, ICON_PATH, FSAM_READ, FSOM_OPEN_EXISTING)) {
        uint8_t hdr[ICON_HDR];
        uint8_t present = 0;
        if(storage_file_read(file, hdr, sizeof(hdr)) == sizeof(hdr) && memcmp(hdr, "TPI1", 4) == 0 &&
           hdr[4] == ICON_W && hdr[5] == ICON_H &&
           (uint16_t)(hdr[6] | (hdr[7] << 8)) == TAMA_ITEM_COUNT) {
            uint32_t pos = ICON_HDR + app->item;
            if(storage_file_seek(file, pos, true) && storage_file_read(file, &present, 1) == 1 && present) {
                pos = ICON_HDR + TAMA_ITEM_COUNT + (uint32_t)app->item * ICON_BYTES;
                ok = storage_file_seek(file, pos, true) &&
                     storage_file_read(file, tmp, ICON_BYTES) == ICON_BYTES;
            }
        }
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    if(ok) memcpy(app->icon, tmp, ICON_BYTES);
    app->icon_ok = ok;
    furi_mutex_release(app->mutex);
}

// ------------------------------------------------------------ screen flip setting

static void load_flip(App* app) {
    app->flip = false;
    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* file = storage_file_alloc(storage);
    if(storage_file_open(file, SETTINGS_PATH, FSAM_READ, FSOM_OPEN_EXISTING)) {
        char c = 0;
        if(storage_file_read(file, &c, 1) == 1) app->flip = (c == '1');
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
}

static void save_flip(App* app) {
    Storage* storage = furi_record_open(RECORD_STORAGE);
    storage_simply_mkdir(storage, APP_DATA_PATH(""));
    File* file = storage_file_alloc(storage);
    if(storage_file_open(file, SETTINGS_PATH, FSAM_WRITE, FSOM_CREATE_ALWAYS)) {
        char c = app->flip ? '1' : '0';
        storage_file_write(file, &c, 1);
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
}

// The GUI also swaps the keys when the screen is flipped, so Up stays "up" on the screen.
static void apply_flip(App* app) {
    view_port_set_orientation(
        app->view_port, app->flip ? ViewPortOrientationHorizontalFlip : ViewPortOrientationHorizontal);
}

// ------------------------------------------------------------ secret

// Loads and validates the secret. On success app->secret_len > 0 and secret_msg holds only the
// length. On any problem app->secret_len is 0 and secret_msg says why (never contents).
static void load_secret(App* app) {
    app->secret_len = 0;
    const char* msg = "No secret file on SD card";
    Storage* storage = furi_record_open(RECORD_STORAGE);
    storage_simply_mkdir(storage, APP_DATA_PATH(""));
    File* file = storage_file_alloc(storage);
    if(storage_file_open(file, SECRET_PATH, FSAM_READ, FSOM_OPEN_EXISTING)) {
        uint8_t tmp[SECRET_MAX + 1];
        size_t n = storage_file_read(file, tmp, sizeof(tmp));
        size_t b = 0, e = n;
        if(e >= 3 && tmp[0] == 0xEF && tmp[1] == 0xBB && tmp[2] == 0xBF) b = 3; // UTF-8 BOM
        while(b < e && (tmp[b] == ' ' || tmp[b] == '\t' || tmp[b] == '\r' || tmp[b] == '\n')) b++;
        while(e > b && (tmp[e - 1] == ' ' || tmp[e - 1] == '\t' || tmp[e - 1] == '\r' ||
                        tmp[e - 1] == '\n'))
            e--;
        bool ok = true;
        for(size_t i = b; i < e; i++) {
            if(tmp[i] <= 0x20 || tmp[i] >= 0x7F) ok = false; // incl. UTF-16 NULs, spaces inside
        }
        if(e == b) {
            msg = "Secret file empty";
        } else if(n > SECRET_MAX || e - b > SECRET_MAX) {
            msg = "Secret too long";
        } else if(!ok) {
            msg = "Secret bad chars/UTF-16?";
        } else {
            memcpy(app->secret, tmp + b, e - b);
            app->secret_len = e - b;
            snprintf(app->secret_msg, sizeof(app->secret_msg), "Secret OK (%u chars)", (unsigned)app->secret_len);
            msg = NULL;
        }
    }
    if(msg) snprintf(app->secret_msg, sizeof(app->secret_msg), "%s", msg);
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
}

// ------------------------------------------------------------ serial glue

static void serial_rx_cb(FuriHalSerialHandle* handle, FuriHalSerialRxEvent event, void* context) {
    App* app = context;
    if(event == FuriHalSerialRxEventData) {
        uint8_t b = furi_hal_serial_async_rx(handle);
        furi_stream_buffer_send(app->rx, &b, 1, 0);
    }
}

static bool link_write(void* ctx, const uint8_t* buf, size_t len) {
    App* app = ctx;
    furi_hal_serial_tx(app->serial, buf, len);
    furi_hal_serial_tx_wait_complete(app->serial);
    return true;
}

static size_t link_read(void* ctx, uint8_t* buf, size_t len, uint32_t timeout_ms) {
    App* app = ctx;
    return furi_stream_buffer_receive(app->rx, buf, len, furi_ms_to_ticks(timeout_ms));
}

static uint32_t link_rand(void* ctx) {
    UNUSED(ctx);
    return furi_hal_random_get();
}

static uint32_t link_now(void* ctx) {
    UNUSED(ctx);
    return furi_get_tick();
}

static void link_delay(void* ctx, uint32_t ms) {
    UNUSED(ctx);
    furi_delay_ms(ms);
}

// ------------------------------------------------------------ log file

static void log_flush(App* app) {
    if(app->log_file && app->log_len) storage_file_write(app->log_file, app->log_buf, app->log_len);
    app->log_len = 0;
}

static void log_open(App* app) {
    app->log_len = 0;
    app->log_t0 = furi_get_tick();
    app->log_storage = furi_record_open(RECORD_STORAGE);
    app->log_file = storage_file_alloc(app->log_storage);
    bool ok = storage_file_open(app->log_file, LOG_PATH, FSAM_WRITE, FSOM_OPEN_APPEND);
    if(ok && storage_file_size(app->log_file) > LOG_MAX_BYTES) {
        // keep the file small: start over when it gets big
        storage_file_close(app->log_file);
        ok = storage_file_open(app->log_file, LOG_PATH, FSAM_WRITE, FSOM_CREATE_ALWAYS);
    }
    if(!ok) {
        storage_file_free(app->log_file);
        app->log_file = NULL;
        furi_record_close(RECORD_STORAGE);
        app->log_storage = NULL;
    }
}

static void link_trace(void* ctx, const char* msg) {
    App* app = ctx;
    if(!app->log_file) return;
    char line[104];
    int n = snprintf(line, sizeof(line), "%7lu %s\n", (unsigned long)(furi_get_tick() - app->log_t0), msg);
    if(n <= 0) return;
    if(n >= (int)sizeof(line)) n = sizeof(line) - 1;
    if((size_t)app->log_len + (size_t)n > sizeof(app->log_buf)) log_flush(app); // rare: a very long action
    memcpy(app->log_buf + app->log_len, line, (size_t)n);
    app->log_len += (uint16_t)n;
}

static void log_close(App* app) {
    if(!app->log_file) return;
    log_flush(app);
    storage_file_sync(app->log_file);
    storage_file_close(app->log_file);
    storage_file_free(app->log_file);
    app->log_file = NULL;
    furi_record_close(RECORD_STORAGE);
    app->log_storage = NULL;
}

// ------------------------------------------------------------ run state (worker -> screen)

static void set_phase(App* app, Phase ph) {
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    app->phase = ph;
    app->phase_t0 = furi_get_tick();
    furi_mutex_release(app->mutex);
    view_port_update(app->view_port);
}

static void set_result(App* app, ResultKind kind, const char* reason) {
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    app->result_kind = kind;
    app->result_action = app->run_action;
    app->result_item = app->run_item;
    snprintf(app->result_reason, sizeof(app->result_reason), "%s", reason ? reason : "");
    app->show_result = true;
    furi_mutex_release(app->mutex);
    view_port_update(app->view_port);
}

// The protocol core reports what it is doing; map the messages we know onto screen phases.
static void link_log(void* ctx, const char* msg) {
    App* app = ctx;
    Phase ph = PhaseIdle;
    if(strncmp(msg, "Receive packet 0", 16) == 0) {
        ph = PhaseWaitStart;
    } else if(
        strncmp(msg, "Receive packet 1", 16) == 0 || strncmp(msg, "Waiting for version", 19) == 0 ||
        strncmp(msg, "Sending version", 15) == 0) {
        ph = PhaseHandshake;
    } else if(strncmp(msg, "Sending item id", 15) == 0) {
        ph = PhaseWaitChoose;
    } else if(
        strncmp(msg, "Echo check", 10) == 0 || strncmp(msg, "Tama item", 9) == 0 ||
        strncmp(msg, "Choose on Tama", 14) == 0) {
        ph = PhaseFinishing;
    }
    if(ph != PhaseIdle && ph != app->phase) set_phase(app, ph);
}

// ------------------------------------------------------------ drawing (128 x 64, one color)

// Draw text centered on cx (baseline y), dropping trailing characters until it fits max_w.
static void draw_center(Canvas* canvas, int cx, int y, int max_w, const char* text) {
    char buf[48];
    snprintf(buf, sizeof(buf), "%s", text);
    size_t n = strlen(buf);
    while(n > 1 && (int)canvas_string_width(canvas, buf) > max_w) buf[--n] = 0;
    int w = (int)canvas_string_width(canvas, buf);
    canvas_draw_str(canvas, cx - w / 2, y, buf);
}

static void draw_header(Canvas* canvas, const char* left, const char* right) {
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_box(canvas, 0, 0, 128, 11);
    canvas_set_color(canvas, ColorWhite);
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str(canvas, 3, 9, left);
    if(right) canvas_draw_str(canvas, 125 - (int)canvas_string_width(canvas, right), 9, right);
    canvas_set_color(canvas, ColorBlack);
}

// small "<" and ">" chevrons at the left and right edge of a row, vertically centered on y
static void draw_chevrons(Canvas* canvas, int y) {
    canvas_draw_line(canvas, 8, y - 3, 5, y);
    canvas_draw_line(canvas, 5, y, 8, y + 3);
    canvas_draw_line(canvas, 119, y - 3, 122, y);
    canvas_draw_line(canvas, 122, y, 119, y + 3);
}

static void draw_button(Canvas* canvas, int x, int w, const char* label, bool selected) {
    canvas_set_font(canvas, FontSecondary);
    if(selected) {
        canvas_draw_rbox(canvas, x, 52, w, 12, 3);
        canvas_set_color(canvas, ColorWhite);
    } else {
        canvas_draw_rframe(canvas, x, 52, w, 12, 3);
    }
    draw_center(canvas, x + w / 2, 61, w - 4, label);
    canvas_set_color(canvas, ColorBlack);
}

// Item name: big if it fits, else small, else split over two lines at a space. Returns the number of
// lines drawn (1: baseline y; 2: baselines y - 3 and y + 6).
static int draw_item_name(Canvas* canvas, int cx, int y, int max_w, const char* name) {
    canvas_set_font(canvas, FontPrimary);
    if((int)canvas_string_width(canvas, name) <= max_w) {
        draw_center(canvas, cx, y, max_w, name);
        return 1;
    }
    canvas_set_font(canvas, FontSecondary);
    if((int)canvas_string_width(canvas, name) <= max_w) {
        draw_center(canvas, cx, y, max_w, name);
        return 1;
    }
    size_t len = strlen(name), best = 0;
    for(size_t i = 1; i + 1 < len; i++) {
        if(name[i] != ' ') continue;
        size_t d_best = best > len / 2 ? best - len / 2 : len / 2 - best;
        size_t d_i = i > len / 2 ? i - len / 2 : len / 2 - i;
        if(best == 0 || d_i < d_best) best = i;
    }
    if(best == 0) {
        draw_center(canvas, cx, y, max_w, name);
        return 1;
    }
    char l1[40];
    size_t n1 = best < sizeof(l1) - 1 ? best : sizeof(l1) - 1;
    memcpy(l1, name, n1);
    l1[n1] = 0;
    draw_center(canvas, cx, y - 3, max_w, l1);
    draw_center(canvas, cx, y + 6, max_w, name + best + 1);
    return 2;
}

static void draw_menu(Canvas* canvas, App* app) {
    draw_header(canvas, "TAMAFLIP", app->flip_pending ? "Keep holding..." : (app->secret_len ? "Key OK" : "No key"));

    // gift count next to the title; when selected it is inverted (rounded white box, black text)
    {
        char cnt[8];
        snprintf(cnt, sizeof(cnt), "x%u", app->times);
        canvas_set_font(canvas, FontSecondary);
        int x0 = 3 + (int)canvas_string_width(canvas, "TAMAFLIP") + 7;
        int w = (int)canvas_string_width(canvas, cnt);
        canvas_set_color(canvas, ColorWhite);
        if(app->row == RowTimes) {
            canvas_draw_rbox(canvas, x0 - 3, 1, w + 6, 10, 3);
            canvas_set_color(canvas, ColorBlack);
        }
        canvas_draw_str(canvas, x0, 9, cnt);
        canvas_set_color(canvas, ColorBlack);
    }

    // category row
    canvas_set_font(canvas, FontSecondary);
    draw_center(canvas, 64, 20, 100, TAMA_ITEM_TYPE_NAMES[app->type]);
    draw_chevrons(canvas, 16);
    if(app->row == RowType) canvas_draw_rframe(canvas, 1, 12, 126, 10, 3);

    // item row: picture on the left (when there is one), name and number on the right
    uint16_t first;
    uint16_t count = items_of_type(app->type, &first);
    const TamaItem* it = &TAMA_ITEMS[app->item];
    int cx = app->icon_ok ? 78 : 64;
    int mw = app->icon_ok ? 78 : 100;
    if(app->icon_ok) canvas_draw_xbm(canvas, 10, 25, ICON_W, ICON_H, app->icon);
    int lines = draw_item_name(canvas, cx, 36, mw, it->name);
    if(lines == 1) {
        char sub[32];
        snprintf(sub, sizeof(sub), "#%u    %u of %u", it->id, (unsigned)(app->item - first + 1), (unsigned)count);
        canvas_set_font(canvas, FontSecondary);
        draw_center(canvas, cx, 46, mw, sub);
    }
    draw_chevrons(canvas, 37);
    if(app->row == RowItem) canvas_draw_rframe(canvas, 1, 23, 126, 28, 3);

    // action buttons
    bool on_action = app->row == RowAction;
    draw_button(canvas, 4, 58, "Send gift", on_action && !app->act_ping);
    draw_button(canvas, 66, 58, "Ping", on_action && app->act_ping);
}

static void draw_progress(Canvas* canvas, uint32_t elapsed_ms) {
    uint32_t el = elapsed_ms > UI_WAIT_MS ? UI_WAIT_MS : elapsed_ms;
    int fill = (int)((el * 88u) / UI_WAIT_MS);
    canvas_draw_frame(canvas, 2, 57, 92, 6);
    if(fill > 0) canvas_draw_box(canvas, 4, 59, fill, 2);
    char t[12];
    snprintf(t, sizeof(t), "%us", (unsigned)(elapsed_ms / 1000));
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str(canvas, 100, 62, t);
}

static void draw_running(Canvas* canvas, App* app) {
    bool ping = app->run_action == ActPing;
    char hd[20];
    if(ping || app->q_total <= 1)
        snprintf(hd, sizeof(hd), "%s", ping ? "PING" : "SENDING GIFT");
    else
        snprintf(hd, sizeof(hd), "GIFT %u of %u", app->q_try, app->q_total);
    draw_header(canvas, hd, "Back = stop");

    if(!ping) {
        const TamaItem* it = &TAMA_ITEMS[app->run_item];
        int cx = app->icon_ok ? 80 : 64;
        int mw = app->icon_ok ? 88 : 120;
        if(app->icon_ok) canvas_draw_xbm(canvas, 6, 14, ICON_W, ICON_H, app->icon);
        int lines = draw_item_name(canvas, cx, 25, mw, it->name);
        if(lines == 1) {
            char sub[24];
            snprintf(sub, sizeof(sub), "#%u", it->id);
            canvas_set_font(canvas, FontSecondary);
            draw_center(canvas, cx, 34, mw, sub);
        }
    }

    const char* l1 = "";
    const char* l2 = "";
    bool bar = false;
    Phase ph = (Phase)app->phase;
    if(app->cancel) {
        l1 = "Stopping...";
    } else if(ph == PhasePing) {
        l1 = "Tama on Connect >";
        l2 = "Download (star icon)";
    } else if(ph == PhaseWaitStart) {
        l1 = "On the Tama open";
        l2 = "Sent Gift, press B";
        bar = true;
    } else if(ph == PhaseHandshake) {
        l1 = "Talking to the Tama";
        l2 = "Please wait...";
    } else if(ph == PhaseWaitChoose) {
        l1 = "On the Tama choose";
        l2 = "the last: Don't Give";
        bar = true;
    } else if(ph == PhaseFinishing) {
        l1 = "Finishing up...";
    }
    canvas_set_font(canvas, FontSecondary);
    int y1 = ping ? 28 : 45;
    draw_center(canvas, 64, y1, 124, l1);
    if(l2[0]) draw_center(canvas, 64, y1 + 9, 124, l2);
    if(bar && !app->cancel) draw_progress(canvas, furi_get_tick() - app->phase_t0);
}

static void draw_result(Canvas* canvas, App* app) {
    bool ping = app->result_action == ActPing;
    const char* head = "DONE";
    const char* big = ping ? "Tama answered" : "Gift sent!";
    if(app->result_kind == ResultFail) {
        head = "PROBLEM";
        big = ping ? "No reply" : "Didn't work";
    } else if(app->result_kind == ResultCancelled) {
        head = "STOPPED";
        big = "Cancelled";
    }
    draw_header(canvas, head, NULL);

    canvas_set_font(canvas, FontPrimary);
    draw_center(canvas, 64, 27, 124, big);
    canvas_set_font(canvas, FontSecondary);
    int y = 38;
    if(!ping) {
        draw_center(canvas, 64, y, 124, TAMA_ITEMS[app->result_item].name);
        y += 9;
    }
    if(app->result_kind == ResultOk && !app->result_reason[0]) {
        if(!ping) draw_center(canvas, 64, y, 124, "Check your Tama");
    } else if(app->result_reason[0]) {
        draw_center(canvas, 64, y, 124, app->result_reason);
    }
    if(app->result_kind == ResultFail && ping) {
        draw_center(canvas, 64, y + 9, 124, "Tama on Connect > Download?");
    }
    canvas_draw_rframe(canvas, 38, 52, 52, 11, 3);
    draw_center(canvas, 64, 60, 48, "OK");
}

static void draw_cb(Canvas* canvas, void* ctx) {
    App* app = ctx;
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    if(app->busy) {
        draw_running(canvas, app);
    } else if(app->show_result) {
        draw_result(canvas, app);
    } else {
        draw_menu(canvas, app);
    }
    furi_mutex_release(app->mutex);
}

static void input_cb(InputEvent* event, void* ctx) {
    App* app = ctx;
    furi_message_queue_put(app->input_queue, event, 0);
}

// ------------------------------------------------------------ worker

static void make_link(App* app, TcpLink* l) {
    memset(l, 0, sizeof(*l));
    l->write = link_write;
    l->read = link_read;
    l->rand32 = link_rand;
    l->now_ms = link_now;
    l->delay_ms = link_delay;
    l->log = link_log;
    l->ctx = app;
    l->abort = &app->cancel;
    l->secret = app->secret;
    l->secret_len = app->secret_len;
    tcp_link_defaults(l);
}

static Action pending_action;
static uint16_t pending_item_id;

static void finish(App* app, TcpResult r) {
    if(r == TcpOk)
        set_result(app, ResultOk, NULL);
    else if(r == TcpErrCancelled)
        set_result(app, ResultCancelled, NULL);
    else
        set_result(app, ResultFail, tcp_result_str(r));
}

static uint8_t pending_times;

static int32_t worker_cb(void* ctx) {
    App* app = ctx;
    TcpLink l;
    make_link(app, &l);
    furi_stream_buffer_reset(app->rx);

    uint8_t total = pending_action == ActGift ? pending_times : 1;
    app->q_total = total;
    app->q_done = 0;
    TcpResult r = TcpOk;
    uint8_t i = 1;
    bool retried = false;
    while(i <= total) {
        app->q_try = i;
        log_open(app);
        l.trace = link_trace;
        {
            char h[72];
            snprintf(h, sizeof(h), "=== %s %u/%u, build %s %s", pending_action == ActPing ? "PING" : "GIFT", i, total, __DATE__, __TIME__);
            link_trace(app, h);
            if(pending_action == ActGift) {
                snprintf(h, sizeof(h), "item id %u, secret %u chars", pending_item_id, (unsigned)app->secret_len);
                link_trace(app, h);
            }
        }
        if(pending_action == ActPing) {
            r = tcp_echo(&l);
        } else {
            uint16_t peer = 0;
            bool valid = false;
            r = tcp_gift_exchange(&l, pending_item_id, &peer, &valid);
        }
        {
            char h[72];
            snprintf(h, sizeof(h), "result: %s%s", tcp_result_str(r), app->cancel ? " (Back pressed)" : "");
            link_trace(app, h);
        }
        log_close(app);
        if(r == TcpOk) {
            app->q_done++;
            retried = false;
            i++;
            if(i <= total) {
                // short pause, then wait for the next Sent Gift on the Tama
                for(int t = 0; t < 10 && !app->cancel; t++) furi_delay_ms(100);
                furi_stream_buffer_reset(app->rx);
                set_phase(app, PhaseWaitStart);
            }
        } else if(r == TcpErrCancelled || app->cancel) {
            break;
        } else if(!retried && total > 1) {
            retried = true; // one retry of the same gift, then stop
            furi_stream_buffer_reset(app->rx);
            set_phase(app, PhaseWaitStart);
        } else {
            break;
        }
    }
    if(total > 1) {
        char msg[44];
        snprintf(msg, sizeof(msg), "%u of %u sent", app->q_done, total);
        if(r == TcpOk)
            set_result(app, ResultOk, msg);
        else if(r == TcpErrCancelled || app->cancel)
            set_result(app, ResultCancelled, msg);
        else
            set_result(app, ResultFail, msg);
    } else {
        finish(app, r);
    }
    app->busy = false;
    view_port_update(app->view_port);
    return 0;
}

static void start_action(App* app, Action act) {
    if(app->busy) return;
    app->run_action = act;
    app->run_item = app->item;
    if(act == ActGift && app->secret_len == 0) {
        set_result(app, ResultFail, app->secret_msg);
        return;
    }
    if(app->worker) {
        furi_thread_join(app->worker);
        furi_thread_free(app->worker);
        app->worker = NULL;
    }
    pending_action = act;
    pending_item_id = TAMA_ITEMS[app->item].id;
    pending_times = app->times;
    app->q_try = 1;
    app->q_total = act == ActGift ? app->times : 1;
    app->q_done = 0;
    app->cancel = false;
    app->show_result = false;
    set_phase(app, act == ActPing ? PhasePing : PhaseWaitStart);
    app->busy = true;
    app->worker = furi_thread_alloc_ex("TamaWorker", 6144, worker_cb, app);
    furi_thread_start(app->worker);
}

// ------------------------------------------------------------ entry

int32_t tama_para_app(void* p) {
    UNUSED(p);
    App* app = malloc(sizeof(App));
    if(!app) return 255;
    memset(app, 0, sizeof(App));
    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->input_queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    app->rx = furi_stream_buffer_alloc(RX_BUF_SIZE, 1);
    furi_check(app->mutex && app->input_queue && app->rx);
    app->times = 1;
    select_type(app, 0);
    app->row = RowItem;
    load_secret(app);
    load_icon(app);

    // The expansion protocol owns the USART by default; turn it off while we run.
    Expansion* expansion = furi_record_open(RECORD_EXPANSION);
    expansion_disable(expansion);

    app->serial = furi_hal_serial_control_acquire(FuriHalSerialIdUsart);
    furi_check(app->serial);
    furi_hal_serial_init(app->serial, TCP_BAUD);
    furi_hal_serial_async_rx_start(app->serial, serial_rx_cb, app, false);

    app->view_port = view_port_alloc();
    load_flip(app);
    apply_flip(app);
    view_port_draw_callback_set(app->view_port, draw_cb, app);
    view_port_input_callback_set(app->view_port, input_cb, app);
    Gui* gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(gui, app->view_port, GuiLayerFullscreen);

    InputEvent ev;
    bool running = true;
    while(running) {
        if(furi_message_queue_get(app->input_queue, &ev, 200) != FuriStatusOk) {
            if(app->busy) view_port_update(app->view_port); // keeps the countdown moving
            continue;
        }
        // Hold Up on the menu for about two seconds: turn the screen 180 degrees (device mounted
        // upside down). The header says "Keep holding..." meanwhile, so it cannot happen by accident.
        if(ev.key == InputKeyUp) {
            if(ev.type == InputTypeLong && !app->busy && !app->show_result) {
                app->up_held = true;
                app->flip_done = false;
                app->flip_pending = true;
                app->up_t0 = furi_get_tick();
                view_port_update(app->view_port);
                continue;
            }
            if(ev.type == InputTypeRepeat && app->up_held) {
                if(!app->flip_done && furi_get_tick() - app->up_t0 >= FLIP_HOLD_MS) {
                    app->flip = !app->flip;
                    app->flip_done = true;
                    app->flip_pending = false;
                    apply_flip(app);
                    save_flip(app);
                    view_port_update(app->view_port);
                }
                continue; // no cursor movement while the key is held for the flip
            }
            if(ev.type == InputTypeRelease) {
                app->up_held = false;
                if(app->flip_pending) {
                    app->flip_pending = false;
                    view_port_update(app->view_port);
                }
            }
        }
        if(ev.type != InputTypeShort && ev.type != InputTypeRepeat) continue;

        if(!app->busy && app->show_result) {
            // any key leaves the result screen
            if(ev.type == InputTypeShort) {
                app->show_result = false;
                view_port_update(app->view_port);
            }
            continue;
        }

        switch(ev.key) {
        case InputKeyBack:
            if(app->busy) {
                app->cancel = true; // first Back cancels the running operation
                view_port_update(app->view_port);
            } else {
                running = false;
            }
            break;
        case InputKeyUp:
            if(!app->busy && app->row > 0) app->row--;
            view_port_update(app->view_port);
            break;
        case InputKeyDown:
            if(!app->busy && app->row + 1 < RowCount) app->row++;
            view_port_update(app->view_port);
            break;
        case InputKeyLeft:
        case InputKeyRight: {
            if(app->busy) break;
            int dir = (ev.key == InputKeyRight) ? 1 : -1;
            if(app->row == RowTimes) {
                int t = (int)app->times + dir * (ev.type == InputTypeRepeat ? 5 : 1);
                if(t < 1) t = 1;
                if(t > QUEUE_MAX) t = QUEUE_MAX;
                app->times = (uint8_t)t;
            }
            if(app->row == RowType) select_type(app, dir);
            if(app->row == RowItem) select_item(app, dir * (ev.type == InputTypeRepeat ? 5 : 1));
            if(app->row == RowAction && ev.type == InputTypeShort) app->act_ping = !app->act_ping;
            if(app->row == RowType || app->row == RowItem) load_icon(app);
            view_port_update(app->view_port);
            break;
        }
        case InputKeyOk:
            if(ev.type != InputTypeShort) break;
            // OK on the item row sends that item; on the button row it runs the chosen button
            if(app->row == RowItem) start_action(app, ActGift);
            if(app->row == RowAction) start_action(app, app->act_ping ? ActPing : ActGift);
            break;
        default:
            break;
        }
    }

    app->cancel = true;
    if(app->worker) {
        furi_thread_join(app->worker);
        furi_thread_free(app->worker);
    }

    gui_remove_view_port(gui, app->view_port);
    furi_record_close(RECORD_GUI);
    view_port_free(app->view_port);

    furi_hal_serial_async_rx_stop(app->serial);
    furi_hal_serial_deinit(app->serial);
    furi_hal_serial_control_release(app->serial);

    expansion_enable(expansion);
    furi_record_close(RECORD_EXPANSION);

    furi_stream_buffer_free(app->rx);
    furi_message_queue_free(app->input_queue);
    furi_mutex_free(app->mutex);
    free(app);
    return 0;
}
