// Card Insight: what does your card reveal?
// Read-only. Nothing is saved, written or emulated. Use only on your own cards.
#include <furi.h>
#include <gui/gui.h>
#include <gui/elements.h>
#include <input/input.h>
#include <notification/notification_messages.h>
#include <nfc/nfc.h>
#include <nfc/nfc_scanner.h>
#include <nfc/protocols/iso14443_3a/iso14443_3a_poller_sync.h>
#include <nfc/protocols/mf_classic/mf_classic_poller_sync.h>
#include <lfrfid/lfrfid_worker.h>
#include <lfrfid/protocols/lfrfid_protocols.h>
#include <toolbox/protocols/protocol_dict.h>

typedef enum { ModeNfc, ModeLf } Mode;
typedef enum { StScan, StBusy, StResult } St;
typedef enum { EvInput, EvNfcFound, EvLfFound } EvType;

typedef struct {
    EvType type;
    InputEvent input;
    uint32_t protos;
    ProtocolId lf;
} Ev;

typedef struct {
    FuriMessageQueue* q;
    ViewPort* vp;
    Gui* gui;
    NotificationApp* notif;
    FuriMutex* mx;
    Mode mode;
    St st;
    Nfc* nfc;
    NfcScanner* scanner;
    ProtocolDict* dict;
    LFRFIDWorker* lf;
    bool lf_running;
    char title[32];
    int risk; // 0 low, 1 medium, 2 high
    FuriString* text;
    int scroll;
    int total;
} App;

#define LINE_H 10
#define VISIBLE 5

// Draws word-wrapped text, returns total line count
static int draw_wrapped(Canvas* c, const char* s, int width, int first, int y0) {
    char line[64];
    int total = 0;
    size_t i = 0, n = strlen(s);
    while(i < n) {
        size_t ll = 0, j = i, sp_i = 0, sp_ll = 0;
        while(j < n && s[j] != '\n' && ll < sizeof(line) - 1) {
            line[ll] = s[j];
            line[ll + 1] = 0;
            if(canvas_string_width(c, line) > width) break;
            if(s[j] == ' ') {
                sp_i = j;
                sp_ll = ll;
            }
            ll++;
            j++;
        }
        size_t next;
        if(j < n && s[j] != '\n' && sp_ll > 0) {
            ll = sp_ll;
            next = sp_i + 1;
        } else {
            next = (j < n && s[j] == '\n') ? j + 1 : j;
        }
        if(next <= i) next = i + 1;
        line[ll] = 0;
        if(total >= first && total < first + VISIBLE)
            canvas_draw_str(c, 0, y0 + (total - first) * LINE_H, line);
        total++;
        i = next;
    }
    return total;
}

static void draw_cb(Canvas* c, void* ctx) {
    App* a = ctx;
    furi_mutex_acquire(a->mx, FuriWaitForever);
    canvas_clear(c);
    if(a->st != StResult) {
        canvas_set_font(c, FontPrimary);
        canvas_draw_str_aligned(
            c, 64, 2, AlignCenter, AlignTop, a->mode == ModeNfc ? "NFC 13.56 MHz" : "RFID 125 kHz");
        canvas_set_font(c, FontSecondary);
        if(a->st == StBusy) {
            canvas_draw_str_aligned(c, 64, 30, AlignCenter, AlignCenter, "Reading... hold still");
        } else {
            // card + waves
            canvas_draw_rframe(c, 10, 18, 22, 30, 2);
            canvas_draw_box(c, 14, 22, 8, 6);
            canvas_draw_circle(c, 36, 33, 4);
            canvas_draw_circle(c, 36, 33, 8);
            canvas_set_color(c, ColorWhite);
            canvas_draw_box(c, 26, 22, 10, 22);
            canvas_set_color(c, ColorBlack);
            canvas_draw_str(c, 50, 26, "Hold YOUR card");
            canvas_draw_str(c, 50, 36, "to Flipper's back");
            canvas_draw_str(c, 50, 46, "Read-only");
        }
        canvas_draw_str_aligned(
            c,
            64,
            63,
            AlignCenter,
            AlignBottom,
            a->mode == ModeNfc ? "< > switch to 125 kHz" : "< > switch to NFC");
    } else {
        canvas_set_font(c, FontPrimary);
        const char* r = a->risk == 2 ? "HIGH" : a->risk == 1 ? "MED" : "LOW";
        int w = canvas_string_width(c, r) + 6;
        canvas_draw_rbox(c, 127 - w, 0, w, 12, 2);
        canvas_set_color(c, ColorWhite);
        canvas_draw_str(c, 127 - w + 3, 10, r);
        canvas_set_color(c, ColorBlack);
        canvas_draw_str(c, 0, 10, a->title);
        canvas_draw_line(c, 0, 13, 127, 13);
        canvas_set_font(c, FontSecondary);
        a->total = draw_wrapped(c, furi_string_get_cstr(a->text), 121, a->scroll, 23);
        if(a->total > VISIBLE) elements_scrollbar(c, a->scroll, a->total - VISIBLE + 1);
    }
    furi_mutex_release(a->mx);
}

static void input_cb(InputEvent* e, void* ctx) {
    App* a = ctx;
    Ev ev = {.type = EvInput, .input = *e};
    furi_message_queue_put(a->q, &ev, FuriWaitForever);
}

static void scan_cb(NfcScannerEvent e, void* ctx) {
    App* a = ctx;
    if(e.type != NfcScannerEventTypeDetected) return;
    uint32_t m = 0;
    for(size_t i = 0; i < e.data.protocol_num; i++)
        m |= 1u << e.data.protocols[i];
    Ev ev = {.type = EvNfcFound, .protos = m};
    furi_message_queue_put(a->q, &ev, 0);
}

static void lf_cb(LFRFIDWorkerReadResult r, ProtocolId p, void* ctx) {
    App* a = ctx;
    if(r != LFRFIDWorkerReadDone) return;
    Ev ev = {.type = EvLfFound, .lf = p};
    furi_message_queue_put(a->q, &ev, 0);
}

static void start_scan(App* a) {
    if(a->mode == ModeNfc) {
        a->scanner = nfc_scanner_alloc(a->nfc);
        nfc_scanner_start(a->scanner, scan_cb, a);
    } else {
        lfrfid_worker_start_thread(a->lf);
        lfrfid_worker_read_start(a->lf, LFRFIDWorkerReadTypeAuto, lf_cb, a);
        a->lf_running = true;
    }
    a->st = StScan;
    notification_message(a->notif, &sequence_blink_start_cyan);
}

static void stop_scan(App* a) {
    if(a->scanner) {
        nfc_scanner_stop(a->scanner);
        nfc_scanner_free(a->scanner);
        a->scanner = NULL;
    }
    if(a->lf_running) {
        lfrfid_worker_stop(a->lf);
        lfrfid_worker_stop_thread(a->lf);
        a->lf_running = false;
    }
    notification_message(a->notif, &sequence_blink_stop);
}

static void set_result(App* a, const char* title, int risk) {
    strlcpy(a->title, title, sizeof(a->title));
    a->risk = risk;
}

#define HAS(p) (m & (1u << (p)))

static void analyze_nfc(App* a, uint32_t m) {
    FuriString* t = a->text;
    furi_string_reset(t);
    Iso14443_3aData* d = iso14443_3a_alloc();
    bool uid_ok = false;
    if(HAS(NfcProtocolIso14443_3a))
        uid_ok = iso14443_3a_poller_sync_read(a->nfc, d) == Iso14443_3aErrorNone;

    if(HAS(NfcProtocolMfClassic)) {
        set_result(a, "MIFARE Classic", 2);
        furi_string_cat_str(
            t,
            "Uses the old Crypto1 cipher, broken since 2008. Cards like this can be read and copied.\n");
        MfClassicType type;
        if(mf_classic_poller_sync_detect_type(a->nfc, &type) == MfClassicErrorNone)
            furi_string_cat_printf(
                t,
                "Size: %s.\n",
                type == MfClassicType4k ? "4K" :
                type == MfClassicType1k ? "1K" :
                                          "Mini");
        static const uint8_t keys[][6] = {
            {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
            {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5},
            {0xD3, 0xF7, 0xD3, 0xF7, 0xD3, 0xF7},
            {0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
        };
        static const uint8_t blocks[] = {0, 4};
        bool def = false;
        for(size_t b = 0; b < COUNT_OF(blocks) && !def; b++) {
            for(size_t k = 0; k < COUNT_OF(keys) && !def; k++) {
                MfClassicKey key;
                memcpy(key.data, keys[k], 6);
                MfClassicAuthContext ac;
                if(mf_classic_poller_sync_auth(a->nfc, blocks[b], &key, MfClassicKeyTypeA, &ac) ==
                   MfClassicErrorNone)
                    def = true;
            }
        }
        furi_string_cat_str(
            t,
            def ? "WARNING: a sector opens with a factory key. Anyone can read it in seconds.\n" :
                  "Factory keys did not open the first sectors. Better, but Crypto1 is still weak.\n");
        furi_string_cat_str(t, "Tip: for doors ask for DESFire EV2/EV3.\n");
    } else if(HAS(NfcProtocolMfDesfire)) {
        set_result(a, "MIFARE DESFire", 0);
        furi_string_cat_str(
            t, "Strong AES/3DES crypto. Very hard to clone. A good choice for access control.\n");
    } else if(HAS(NfcProtocolMfPlus)) {
        set_result(a, "MIFARE Plus", 1);
        furi_string_cat_str(
            t,
            "Strong AES in security level 3. In level 1 it acts like Classic and is weak. Ask your admin which level is used.\n");
    } else if(HAS(NfcProtocolMfUltralight)) {
        set_result(a, "Ultralight / NTAG", 1);
        furi_string_cat_str(
            t,
            "Simple memory tag, usually without encryption. Anyone can read its data, and many can be copied. Fine for stickers, bad as a key.\n");
    } else if(HAS(NfcProtocolIso14443_4a) || HAS(NfcProtocolIso14443_4b)) {
        set_result(a, "Smart card", 1);
        furi_string_cat_str(
            t,
            "Looks like a bank or ID card with a chip. Payments can't be cloned: each one is signed by the chip. Some cards still reveal the number and expiry date without a PIN. Tip: an RFID-blocking sleeve.\n");
    } else if(HAS(NfcProtocolFelica)) {
        set_result(a, "FeliCa", 1);
        furi_string_cat_str(t, "Sony FeliCa (transit, mostly Asia). Has crypto, but its ID is readable.\n");
    } else if(HAS(NfcProtocolIso15693_3) || HAS(NfcProtocolSlix)) {
        set_result(a, "ISO 15693 / SLIX", 1);
        furi_string_cat_str(
            t,
            "Vicinity tag (libraries, ski passes). Reads from farther away and often has no password.\n");
    } else if(HAS(NfcProtocolSt25tb)) {
        set_result(a, "ST25TB", 1);
        furi_string_cat_str(t, "Simple memory tag, often used in transit. Usually no strong crypto.\n");
    } else {
        set_result(a, "NFC tag", 1);
        furi_string_cat_str(t, "Unknown type. Its ID is still readable by any reader.\n");
    }

    if(uid_ok) {
        furi_string_cat_printf(t, "UID (%u bytes):", d->uid_len);
        for(uint8_t i = 0; i < d->uid_len; i++)
            furi_string_cat_printf(t, " %02X", d->uid[i]);
        furi_string_cat_str(t, "\n");
        if(d->uid_len == 4 && d->uid[0] == 0x08)
            furi_string_cat_str(
                t, "Random UID: it changes every tap, so readers can't track you by it.\n");
        else
            furi_string_cat_str(
                t, "Fixed UID: any reader can recognize this card, and you with it.\n");
    }
    furi_string_cat_str(t, "\nOK: scan again  Back: exit");
    iso14443_3a_free(d);
}

static void analyze_lf(App* a, ProtocolId p) {
    FuriString* t = a->text;
    furi_string_reset(t);
    set_result(a, protocol_dict_get_name(a->dict, p), 2);
    FuriString* data = furi_string_alloc();
    protocol_dict_render_brief_data(a->dict, data, p);
    furi_string_cat_printf(
        t,
        "Maker: %s.\n125 kHz tags have NO encryption. The ID is sent to any reader and can be copied to a blank in a second.\nIf this opens your door, ask for a 13.56 MHz key with crypto (DESFire).\n%s\n\nOK: scan again  Back: exit",
        protocol_dict_get_manufacturer(a->dict, p),
        furi_string_get_cstr(data));
    furi_string_free(data);
}

int32_t card_insight_app(void* p) {
    UNUSED(p);
    App* a = malloc(sizeof(App));
    memset(a, 0, sizeof(App));
    a->q = furi_message_queue_alloc(8, sizeof(Ev));
    a->mx = furi_mutex_alloc(FuriMutexTypeNormal);
    a->text = furi_string_alloc();
    a->nfc = nfc_alloc();
    a->dict = protocol_dict_alloc(lfrfid_protocols, LFRFIDProtocolMax);
    a->lf = lfrfid_worker_alloc(a->dict);
    a->notif = furi_record_open(RECORD_NOTIFICATION);
    a->vp = view_port_alloc();
    view_port_draw_callback_set(a->vp, draw_cb, a);
    view_port_input_callback_set(a->vp, input_cb, a);
    a->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(a->gui, a->vp, GuiLayerFullscreen);

    start_scan(a);
    bool run = true;
    Ev ev;
    while(run) {
        if(furi_message_queue_get(a->q, &ev, 100) != FuriStatusOk) continue;
        if(ev.type == EvInput) {
            InputEvent* in = &ev.input;
            if(in->type != InputTypeShort && in->type != InputTypeRepeat) continue;
            furi_mutex_acquire(a->mx, FuriWaitForever);
            if(a->st == StResult) {
                if(in->key == InputKeyUp && a->scroll > 0) a->scroll--;
                if(in->key == InputKeyDown && a->scroll + VISIBLE < a->total) a->scroll++;
                // OK or Back: scan again (Back on the scan screen exits)
                if(in->key == InputKeyOk || in->key == InputKeyBack) start_scan(a);
            } else if(a->st == StScan) {
                if(in->key == InputKeyBack) run = false;
                if(in->key == InputKeyLeft || in->key == InputKeyRight) {
                    stop_scan(a);
                    a->mode = a->mode == ModeNfc ? ModeLf : ModeNfc;
                    start_scan(a);
                }
            }
            furi_mutex_release(a->mx);
        } else if(a->st == StScan) {
            furi_mutex_acquire(a->mx, FuriWaitForever);
            stop_scan(a);
            a->st = StBusy;
            furi_mutex_release(a->mx);
            view_port_update(a->vp);
            if(ev.type == EvNfcFound && a->mode == ModeNfc) analyze_nfc(a, ev.protos);
            else if(ev.type == EvLfFound && a->mode == ModeLf) analyze_lf(a, ev.lf);
            else {
                start_scan(a);
                continue;
            }
            furi_mutex_acquire(a->mx, FuriWaitForever);
            a->scroll = 0;
            a->st = StResult;
            furi_mutex_release(a->mx);
            notification_message(
                a->notif, a->risk == 2 ? &sequence_double_vibro : &sequence_single_vibro);
        }
        view_port_update(a->vp);
    }

    stop_scan(a);
    gui_remove_view_port(a->gui, a->vp);
    view_port_free(a->vp);
    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_NOTIFICATION);
    lfrfid_worker_free(a->lf);
    protocol_dict_free(a->dict);
    nfc_free(a->nfc);
    furi_string_free(a->text);
    furi_mutex_free(a->mx);
    furi_message_queue_free(a->q);
    free(a);
    return 0;
}
