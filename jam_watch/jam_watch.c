// Jam Watch: alarm when the car-key band is flooded (a jammer nearby).
// Receive-only: measures RSSI, never transmits, never decodes anything.
#include <furi.h>
#include <gui/gui.h>
#include <input/input.h>
#include <notification/notification_messages.h>
#include <lib/subghz/devices/devices.h>
#include <lib/subghz/devices/cc1101_int/cc1101_int_interconnect.h>

#define SAMPLE_MS   20
#define WINDOW      150 // 3 s of samples
#define HIST        128
#define DWELL_MS    4000
#define LEVEL_BUSY  (-72.0f)
#define JAM_SHARE   0.85f

static const uint32_t freqs[] = {315000000, 433920000, 868350000};
static const char* freq_names[] = {"315.00", "433.92", "868.35"};
#define FREQ_N COUNT_OF(freqs)

typedef enum { StatQuiet, StatActivity, StatJam } Status;

typedef struct {
    FuriMessageQueue* q;
    ViewPort* vp;
    Gui* gui;
    NotificationApp* notif;
    FuriMutex* mx;
    const SubGhzDevice* dev;
    uint8_t fi;
    bool valid[FREQ_N];
    bool autoscan;
    bool mute;
    float hist[HIST];
    uint8_t hpos;
    uint8_t busy[WINDOW];
    uint16_t wpos, wfill, busy_count;
    float rssi;
    Status status;
    uint32_t last_alarm, dwell_start;
    uint32_t jams_seen;
} App;

static void tune(App* a) {
    subghz_devices_idle(a->dev);
    subghz_devices_set_frequency(a->dev, freqs[a->fi]);
    subghz_devices_set_rx(a->dev);
    a->wpos = a->wfill = a->busy_count = 0;
    memset(a->busy, 0, sizeof(a->busy));
    a->status = StatQuiet;
    a->dwell_start = furi_get_tick();
}

static void next_freq(App* a, int dir) {
    for(size_t k = 0; k < FREQ_N; k++) {
        a->fi = (a->fi + FREQ_N + dir) % FREQ_N;
        if(a->valid[a->fi]) break;
    }
    tune(a);
}

static int y_of(float r) {
    // -110 dBm -> bottom (63), -30 dBm -> top of graph (34)
    float v = (r + 110.0f) / 80.0f;
    if(v < 0) v = 0;
    if(v > 1) v = 1;
    return 63 - (int)(v * 29.0f);
}

static void draw_cb(Canvas* c, void* ctx) {
    App* a = ctx;
    furi_mutex_acquire(a->mx, FuriWaitForever);
    canvas_clear(c);
    canvas_set_font(c, FontSecondary);
    char buf[32];
    snprintf(buf, sizeof(buf), "%s MHz%s", freq_names[a->fi], a->autoscan ? " AUTO" : "");
    canvas_draw_str(c, 0, 8, buf);
    snprintf(buf, sizeof(buf), "%d dBm", (int)a->rssi);
    canvas_draw_str_aligned(c, 127, 8, AlignRight, AlignBottom, buf);

    canvas_set_font(c, FontPrimary);
    const char* s = a->status == StatJam      ? "JAMMING!" :
                    a->status == StatActivity ? "Activity" :
                                                "Quiet";
    if(a->status == StatJam) {
        canvas_draw_box(c, 0, 11, 128, 16);
        canvas_set_color(c, ColorWhite);
    }
    canvas_draw_str_aligned(c, 64, 20, AlignCenter, AlignCenter, s);
    canvas_set_color(c, ColorBlack);
    canvas_set_font(c, FontSecondary);
    if(a->mute) canvas_draw_str(c, 0, 33, "muted");
    if(a->jams_seen) {
        snprintf(buf, sizeof(buf), "alarms: %lu", (unsigned long)a->jams_seen);
        canvas_draw_str_aligned(c, 127, 33, AlignRight, AlignBottom, buf);
    }

    // threshold line (dotted) and RSSI history
    int ty = y_of(LEVEL_BUSY);
    for(int x = 0; x < 128; x += 4)
        canvas_draw_dot(c, x, ty);
    for(int i = 0; i < HIST; i++) {
        float r = a->hist[(a->hpos + i) % HIST];
        canvas_draw_line(c, i, 63, i, y_of(r));
    }
    furi_mutex_release(a->mx);
}

static void input_cb(InputEvent* e, void* ctx) {
    App* a = ctx;
    furi_message_queue_put(a->q, e, FuriWaitForever);
}

static void sample(App* a) {
    float r = subghz_devices_get_rssi(a->dev);
    a->rssi = r;
    a->hist[a->hpos] = r;
    a->hpos = (a->hpos + 1) % HIST;

    uint8_t b = r > LEVEL_BUSY ? 1 : 0;
    if(a->wfill == WINDOW) a->busy_count -= a->busy[a->wpos];
    else a->wfill++;
    a->busy[a->wpos] = b;
    a->busy_count += b;
    a->wpos = (a->wpos + 1) % WINDOW;

    Status prev = a->status;
    if(a->wfill == WINDOW && a->busy_count >= (uint16_t)(WINDOW * JAM_SHARE))
        a->status = StatJam;
    else if(b)
        a->status = StatActivity;
    else
        a->status = StatQuiet;

    uint32_t now = furi_get_tick();
    if(a->status == StatJam) {
        if(prev != StatJam) a->jams_seen++;
        if(!a->mute && (prev != StatJam || now - a->last_alarm > 2000)) {
            notification_message(a->notif, &sequence_error);
            notification_message(a->notif, &sequence_double_vibro);
            a->last_alarm = now;
        }
    }
    // while jamming, stay on this frequency even in auto mode
    if(a->autoscan && a->status != StatJam && now - a->dwell_start > DWELL_MS) next_freq(a, 1);
}

int32_t jam_watch_app(void* p) {
    UNUSED(p);
    App* a = malloc(sizeof(App));
    memset(a, 0, sizeof(App));
    for(int i = 0; i < HIST; i++)
        a->hist[i] = -110.0f;
    a->q = furi_message_queue_alloc(8, sizeof(InputEvent));
    a->mx = furi_mutex_alloc(FuriMutexTypeNormal);
    a->notif = furi_record_open(RECORD_NOTIFICATION);

    subghz_devices_init();
    a->dev = subghz_devices_get_by_name(SUBGHZ_DEVICE_CC1101_INT_NAME);
    subghz_devices_begin(a->dev);
    subghz_devices_reset(a->dev);
    subghz_devices_load_preset(a->dev, FuriHalSubGhzPresetOok650Async, NULL);
    bool any = false;
    for(size_t i = 0; i < FREQ_N; i++) {
        a->valid[i] = subghz_devices_is_frequency_valid(a->dev, freqs[i]);
        any |= a->valid[i];
    }
    a->fi = 1;
    if(!a->valid[a->fi]) next_freq(a, 1);
    else tune(a);
    a->autoscan = true;

    a->vp = view_port_alloc();
    view_port_draw_callback_set(a->vp, draw_cb, a);
    view_port_input_callback_set(a->vp, input_cb, a);
    a->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(a->gui, a->vp, GuiLayerFullscreen);

    bool run = any;
    InputEvent in;
    uint32_t last_draw = 0;
    while(run) {
        if(furi_message_queue_get(a->q, &in, SAMPLE_MS) == FuriStatusOk) {
            if(in.type != InputTypeShort) continue;
            furi_mutex_acquire(a->mx, FuriWaitForever);
            if(in.key == InputKeyBack) run = false;
            if(in.key == InputKeyLeft) {
                a->autoscan = false;
                next_freq(a, -1);
            }
            if(in.key == InputKeyRight) {
                a->autoscan = false;
                next_freq(a, 1);
            }
            if(in.key == InputKeyOk) a->autoscan = !a->autoscan;
            if(in.key == InputKeyUp || in.key == InputKeyDown) a->mute = !a->mute;
            furi_mutex_release(a->mx);
        } else {
            furi_mutex_acquire(a->mx, FuriWaitForever);
            sample(a);
            furi_mutex_release(a->mx);
        }
        uint32_t now = furi_get_tick();
        if(now - last_draw > 60) {
            view_port_update(a->vp);
            last_draw = now;
        }
    }

    gui_remove_view_port(a->gui, a->vp);
    view_port_free(a->vp);
    furi_record_close(RECORD_GUI);
    subghz_devices_idle(a->dev);
    subghz_devices_end(a->dev);
    subghz_devices_deinit();
    furi_record_close(RECORD_NOTIFICATION);
    furi_mutex_free(a->mx);
    furi_message_queue_free(a->q);
    free(a);
    return 0;
}
