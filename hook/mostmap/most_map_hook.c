/* MOST map - the phone's cluster display in the MOST MAP view (most_map_hook.h). */
#include "most_map_hook.h"
#include "../altscreen/screen_packet.h"
#include "cflite.h"
#include "../../common/alt_monotonic_condition.h"
#include "../altscreen/command_policy.h"
#include "../altscreen/recovery_policy.h"
#include "../altscreen/avcc_config.h"
#include "../altscreen/avcc_frame.h"
#include "../../common/cluster_video_ring.h"
#include "../../common/alt_timing_stats.h"
#ifdef CARPLAY_WIRELESS_ALT
#include "../wireless/media.h"
#include "../wireless/paired_screen_crypto.h"
#include "../wireless/wireless_hook.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <sys/poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define LOG_MODULE "mostmap"

static uint64_t now_ns(void) { return alt_timing_now_us() * 1000u; }

/* ---- /info: the cluster display, one view area covering it, safe where the dials are not */

static int display_int(void *dict, const char *key, int64_t value) {
    return cf_set_int64(cflite(), dict, key, value);
}

static cf_ref_t cluster_display(const cflite_t *cf) {
    cf_ref_t display = cf_dictionary(cf), areas = cf_array(cf), area = cf_dictionary(cf), safe = cf_dictionary(cf);
    if (!display || !areas || !area || !safe ||
        alt_set_rect(display_int, (void *)area, 0, 0, ALT_WIDTH, ALT_HEIGHT) ||
        alt_set_rect(display_int, (void *)safe, ALT_SAFE_X, ALT_SAFE_Y, ALT_SAFE_WIDTH, ALT_SAFE_HEIGHT) ||
        alt_set_display(display_int, (void *)display, MOST_MAP_FPS, ALT_WIDTH, ALT_HEIGHT,
                        (ALT_WIDTH + ALT_PIXELS_PER_MM / 2) / ALT_PIXELS_PER_MM,
                        (ALT_HEIGHT + ALT_PIXELS_PER_MM / 2) / ALT_PIXELS_PER_MM)) {
        cf_release(cf, display);
        cf_release(cf, areas);
        cf_release(cf, area);
        cf_release(cf, safe);
        return NULL;
    }
    cf_set(cf, safe, "drawUIOutsideSafeArea", cf->boolean_false);
    cf_set(cf, area, "viewAreaTransitionControl", cf->boolean_false);
    cf_set(cf, area, "safeArea", safe);
    cf->release(safe);
    cf->array_append_value(areas, area);
    cf->release(area);
    cf_set_cstring(cf, display, "uuid", ALT_DISPLAY_UUID);
    cf_set_int64(cf, display, "features", ALT_DISPLAY_FEATURES);
    cf_set_int64(cf, display, "primaryInputDevice", ALT_PRIMARY_INPUT);
    cf_set_cstring(cf, display, "initialURL", ALT_DISPLAY_URL);
    cf_set(cf, display, "viewAreas", areas);
    cf->release(areas);
    cf_set_int64(cf, display, "initialViewArea", 0);
    return display;
}

static int remember_main_display(const cflite_t *cf, void *session, cf_ref_t info, cf_ref_t displays);

/* Snapshot the effective night bit and override together for /info and
 * the command worker. -1 means no Java state yet. */
enum map_theme { AUTO_DAY = 0, AUTO_NIGHT = 1, FIXED_LIGHT = 2, FIXED_DARK = 3 };
static int g_cluster_theme = -1;
static int cluster_theme(void) { return __sync_fetch_and_add(&g_cluster_theme, 0); }
static int mode_of(int theme) { return theme >= 0 ? theme & 1 : 0; }

/* Test mapping. Confirm forced settings against a vehicle trace. */
static int setting_of(int theme) {
    return theme == FIXED_LIGHT ? 1 : theme == FIXED_DARK ? 2 : 0;
}

static void advertise_appearance(const cflite_t *cf, cf_ref_t display, int ui, int map) {
    if (map < 0) return; /* Do not seed day before stock reports the current mode. */
    if (ui < 0) ui = mode_of(map);
    cf_set(cf, display, "nightMode", mode_of(map) ? cf->boolean_true : cf->boolean_false);
    cf_set_int64(cf, display, "uiAppearanceMode", mode_of(ui));
    cf_set_int64(cf, display, "uiAppearanceSetting", 0);
    cf_set_int64(cf, display, "mapAppearanceMode", mode_of(map));
    cf_set_int64(cf, display, "mapAppearanceSetting", setting_of(map));
}

static void most_map_on_server_info(void *session, void **info) {
    const cflite_t *cf = cflite();
    cf_ref_t copy, displays, extended = NULL, display = NULL, data;
    int64_t features;
    int ok, main_mode, cluster_mode;
    if (!cf) return;
    main_mode = remember_main_display(cf, session, *info, cf_get(cf, *info, "displays"));
#ifdef CARPLAY_WIRELESS_ALT
    if (cp_dio_owner_is_wireless() && !cp_media_alt_available()) return;
#endif
    if (!(copy = cf->plist_create_deep_copy(NULL, *info, CF_PLIST_MUTABLE_ALL))) return;
    if ((displays = cf_get(cf, copy, "displays"))) {
        extended = cf->array_create_mutable_copy(NULL, 0, displays);
        display = cluster_display(cf);
    }
    if (!extended || !display) {
        LOG_WARN(LOG_MODULE, "cannot extend /info displays; keeping stock display list");
        cf_release(cf, extended);
        cf_release(cf, display);
        cf->release(copy);
        return;
    }
    /* Without its own nightMode the secondary display inherits stock's untargeted
     * MMI changes, even when the driver has explicitly selected Light or Dark. */
    cluster_mode = cluster_theme();
    if (cluster_mode < 0) cluster_mode = main_mode;
    advertise_appearance(cf, display, main_mode, cluster_mode);
    if (cf->array_get_count(extended) > 0)
        advertise_appearance(cf, cf->array_get_value_at_index(extended, 0), main_mode, main_mode);
    LOG_WARN(LOG_MODULE, "/info UI and main mode=%d cluster map mode=%d setting=%d",
             main_mode, mode_of(cluster_mode), setting_of(cluster_mode));
    cf->array_append_value(extended, display);
    cf->release(display);
    cf_set(cf, copy, "displays", extended);
    cf->release(extended);
    features = cf_get_int64(cf, copy, "features", &ok);
    if (ok) cf_set_int64(cf, copy, "features", features | ALT_FEATURES_BIT);
    /* Stock fails the whole connection on an /info it cannot serialize (map04: 500), so such a
     * copy is dropped and stock's goes out. */
    if (!(data = cf->plist_create_data(NULL, copy, CF_PLIST_BINARY_FORMAT, 0, NULL))) {
        LOG_WARN(LOG_MODULE, "extended /info cannot be serialized; stock's is sent unchanged");
        cf->release(copy);
        return;
    }
    cf->release(data);
    cf->release(*info);
    *info = (void *)copy;
    LOG_WARN(LOG_MODULE, "/info advertises the cluster display %dx%d (type %d, %s)",
             ALT_WIDTH, ALT_HEIGHT, ALT_STREAM_TYPE, ALT_DISPLAY_URL);
}

/* ---- The stream's keys: stock derives a screen stream's AES-128-CTR key and IV from the
 * session's master key (only ever handed over through SetSecurityInfo, hence the seam) and
 * the stream's connection id.  One CarPlay session per process. */

static pthread_mutex_t g_key_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t g_master_key[16];
static uint64_t g_connection_id;
static int g_connection_id_set;

static void most_map_on_security_info(void *session, const uint8_t *key, const uint8_t *iv) {
    (void)session;
    (void)iv;
    pthread_mutex_lock(&g_key_lock);
    memcpy(g_master_key, key, sizeof(g_master_key));
    pthread_mutex_unlock(&g_key_lock);
    LOG_WARN(LOG_MODULE, "session key set: the cluster stream can be decrypted");
}

static int is_cluster_stream(const cflite_t *cf, cf_ref_t stream) {
    int ok;
    return cf_get_int64(cf, stream, "type", &ok) == ALT_STREAM_TYPE && ok;
}

/* A SETUP mixing the cluster stream with others reaches stock as a copy without it (the seam
 * releases the copy); stock ignores a cluster-only SETUP and succeeds. */
static void most_map_on_setup_request(hook_setup_ctx_t *setup) {
    const cflite_t *cf;
    cf_ref_t streams, kept, copy;
    long i, count, cluster = 0;
    if (!setup->request || !(cf = cflite())) return;
    streams = cf_get(cf, setup->request, "streams");
    if (!streams || (count = cf->array_get_count(streams)) <= 0 || !(kept = cf_array(cf))) return;
    for (i = 0; i < count; ++i) {
        cf_ref_t stream = cf->array_get_value_at_index(streams, i);
        int ok;
        int64_t id;
        if (!is_cluster_stream(cf, stream)) {
            cf->array_append_value(kept, stream);
        } else if (!cluster++) {
            id = cf_get_int64(cf, stream, "streamConnectionID", &ok);
            pthread_mutex_lock(&g_key_lock);
            g_connection_id = (uint64_t)id;
            g_connection_id_set = ok;
            pthread_mutex_unlock(&g_key_lock);
        }
    }
    if (cluster && cluster < count && (copy = cf->plist_create_deep_copy(NULL, setup->request, CF_PLIST_MUTABLE_ALL))) {
        cf_set(cf, copy, "streams", kept);
        setup->request = (void *)copy;
    }
    cf->release(kept);
}

/* ---- The session the stream belongs to, retained from the SETUP reply that gave the stream
 * its port, so the phone can be asked for key frames.  Stock is never called under a lock of
 * ours nor from the receiver thread, and the last release never happens on stock's thread
 * (docs/deploy/session-lifecycle.md).  The reference goes when stock tears the session down
 * (a pulled cable never closes the connection: map14), its connection ends, a new phone
 * session starts (Identify) or no connection comes within ALT_HOLD_CONNECT_MS. */

static pthread_mutex_t g_session_lock = PTHREAD_MUTEX_INITIALIZER;
static void *g_session;
static void *g_session_replaced;    /* replaced by a newer SETUP: the receiver lets it go */
static uint32_t g_session_hold;     /* one per held session */
static uint64_t g_session_since;    /* when it was held, until its connection came (then 0) */
static uint32_t g_end_hold;         /* a session to end, recorded on stock's thread */
static const char *g_end_why;

/* Queue keys only. The held session owns cluster work until dispatch. The main
 * display can start independently and holds one reference for its pending sync. */
static alt_command_policy_t g_commands;
static alt_monotonic_condition_t g_command_wake = {
    .fallback = PTHREAD_COND_INITIALIZER, .active = &g_command_wake.fallback
};
static int g_worker, g_selected;
static uint64_t g_show_due, g_main_due;
static void *g_main_pending;

static void command_generation_locked(int live) {
    alt_command_item_t retired[ALT_COMMAND_CAPACITY];
    if (!g_commands.generation) alt_command_init(&g_commands);
    alt_command_generation(&g_commands, g_session_hold, live, retired);
    g_show_due = 0;
    g_selected = 0;
    pthread_cond_signal(g_command_wake.active);
}

/* The primary map follows the MMI even when the cluster uses a fixed colour. */
static struct {
    void *session;
    cf_ref_t uuid;
    int night;
    int stock_update;
    int ready;
} g_main_display;

static int remember_main_display(const cflite_t *cf, void *session, cf_ref_t info, cf_ref_t displays) {
    cf_ref_t uuid, previous, raw_night;
    int night, ok;
    raw_night = cf_get(cf, info, "nightMode");
    night = cf_get_int64(cf, info, "nightMode", &ok) != 0;
    if (!ok) night = raw_night == cf->boolean_true ? 1 : raw_night == cf->boolean_false ? 0 : -1;
    if (!session || !displays || cf->array_get_count(displays) < 1) return night;
    uuid = cf_get(cf, cf->array_get_value_at_index(displays, 0), "uuid");
    if (!uuid) return night;
    uuid = cf->retain(uuid);
    pthread_mutex_lock(&g_session_lock);
    previous = g_main_display.uuid;
    if (g_main_display.session != session) {
        memset(&g_main_display, 0, sizeof(g_main_display));
        g_main_display.session = session;
    }
    g_main_display.uuid = uuid;
    if (!g_main_display.stock_update) g_main_display.night = night;
    night = g_main_display.night;
    pthread_mutex_unlock(&g_session_lock);
    cf_release(cf, previous);
    return night;
}

#ifdef CARPLAY_WIRELESS_ALT
static uint8_t g_paired_key[32];
static struct sockaddr_storage g_paired_peer;
static int g_paired_pending;

static void erase_key(uint8_t key[32]) {
    volatile uint8_t *byte = key;
    size_t i;
    for (i = 0; i < 32; ++i) byte[i] = 0;
}

static int same_peer(const struct sockaddr_storage *a, const struct sockaddr_storage *b) {
    if (a->ss_family != b->ss_family) return 0;
    if (a->ss_family == AF_INET)
        return ((const struct sockaddr_in *)a)->sin_addr.s_addr == ((const struct sockaddr_in *)b)->sin_addr.s_addr;
    if (a->ss_family == AF_INET6) {
        const struct sockaddr_in6 *a6 = (const struct sockaddr_in6 *)a, *b6 = (const struct sockaddr_in6 *)b;
        return a6->sin6_scope_id == b6->sin6_scope_id && !memcmp(&a6->sin6_addr, &b6->sin6_addr, sizeof(a6->sin6_addr));
    }
    return 0;
}
#endif

static void hold_session(const cflite_t *cf, void *session, const uint8_t *key,
                         const struct sockaddr_storage *peer) {
    void *release = NULL;
    cf->retain(session);
    pthread_mutex_lock(&g_session_lock);
    if (g_session == session || g_session_replaced) release = g_session;   /* ours still held, or two in a row */
    else g_session_replaced = g_session;
    g_session = session;
    ++g_session_hold;
    command_generation_locked(1);
    g_session_since = now_ns();
#ifdef CARPLAY_WIRELESS_ALT
    g_paired_pending = key != NULL;
    if (key) {
        memcpy(g_paired_key, key, sizeof(g_paired_key));
        g_paired_peer = *peer;
    } else {
        erase_key(g_paired_key);
    }
#else
    (void)key;
    (void)peer;
#endif
    pthread_mutex_unlock(&g_session_lock);
    if (release) cf->release(release);
}

static void release_session(void *session, const char *why) {
    const cflite_t *cf = cflite();
    if (!session || !cf) return;
    LOG_WARN(LOG_MODULE, "cluster stream's session released (%s)", why);
    (void)why;
    cf->release(session);
}

/* Receiver, outside the lock: a replaced session goes, and the held one if it is still
 * `hold`'s (0: the current one) - with `expired`, only one held that long with no connection. */
static void drop_session(uint32_t hold, int expired, const char *why) {
    void *session = NULL, *replaced;
    pthread_mutex_lock(&g_session_lock);
    if (!hold) hold = g_session_hold;
    if (g_session && g_session_hold == hold
            && (!expired || (g_session_since && now_ns() - g_session_since >= ALT_HOLD_CONNECT_MS * 1000000ull))) {
        session = g_session;
        g_session = NULL;
        command_generation_locked(0);
#ifdef CARPLAY_WIRELESS_ALT
        g_paired_pending = 0;
        erase_key(g_paired_key);
#endif
    }
    replaced = g_session_replaced;
    g_session_replaced = NULL;
    pthread_mutex_unlock(&g_session_lock);
    release_session(replaced, "a newer SETUP replaced it");
    release_session(session, why);
}

static void end_session_soon(uint32_t hold, const char *why) {
    if (hold && hold == g_session_hold) command_generation_locked(0);
    g_end_hold = hold;
    g_end_why = why;
}

static void most_map_on_state(hook_context_t *ctx, int event, void *event_data) {
    (void)ctx; (void)event_data;
    if (event != HOOK_EVENT_IDENTIFY_START) return;
    pthread_mutex_lock(&g_session_lock);
    end_session_soon(g_session_hold, "a new phone session started");
    pthread_mutex_unlock(&g_session_lock);
}

/* After stock tore the whole session down (request NULL; the phone also tears single
 * streams down). */
static void most_map_on_session_teardown(void *session, void *request, int reason) {
    const cflite_t *cf;
    cf_ref_t uuid = NULL;
    (void)reason;
    if (request || !session) return;
    pthread_mutex_lock(&g_session_lock);
    if (session == g_session) end_session_soon(g_session_hold, "stock tore its session down");
    if (session == g_main_display.session) {
        uuid = g_main_display.uuid;
        if (g_main_pending == session) {
            g_main_due = 0;
            pthread_cond_signal(g_command_wake.active);
        }
        memset(&g_main_display, 0, sizeof(g_main_display));
    }
    pthread_mutex_unlock(&g_session_lock);
    if (uuid && (cf = cflite())) cf->release(uuid);
}

static uint32_t take_end(const char **why) {
    uint32_t hold;
    pthread_mutex_lock(&g_session_lock);
    hold = g_end_hold;
    *why = g_end_why;
    g_end_hold = 0;
    pthread_mutex_unlock(&g_session_lock);
    return hold;
}

/* ---- Commands to the phone (stock AirPlayReceiverSessionSendCommand, as the reference
 * receivers send them): {type, params: {uuid[, url | zoomDirection | nightMode]}}.  The phone
 * starts the cluster UI and stream only after showUI (map07); forceKeyFrame brings a new avcC
 * record and an IDR frame (map11); changeMapZoomLevel zooms the cluster map one step,
 * zoomDirection 0 in and 1 out (the reference sends one per wheel step, map23 confirmed);
 * setNightMode is stock's own command (AirPlayReceiverSessionSetNightMode, nightMode a
 * boolean), which stock sends without a uuid and the cluster map does not follow (map23) -
 * with the cluster's uuid it changes that display's theme (yuedizhibo/MHI2Q-CarPlay-AltScreen
 * issue 25).  The worker retains the session for each dispatch. */

typedef void (*command_done_fn)(int status, cf_ref_t response, void *context);
typedef int (*send_command_fn)(void *session, cf_ref_t command, command_done_fn done, void *context);
/* Signed wheel steps and a snapshot of the cluster map preference.
 * A showUI batch uses the latest preference when it runs. */
enum map_command {
    MAP_ZOOM = ALT_COMMAND_ZOOM,
    MAP_KEYFRAME = ALT_COMMAND_IDR,
    MAP_SHOW_UI = ALT_COMMAND_SHOW_UI,
    CLUSTER_APPEARANCE = ALT_COMMAND_NIGHT_MODE,
    CLUSTER_SELECTION, MAIN_APPEARANCE_UPDATE, MAIN_APPEARANCE_START
};
typedef struct {
    void *session;
    enum map_command kind;
    int zoom, map;
} alt_commands_t;

static void command_done(int status, cf_ref_t response, void *context) {
    (void)response;
    LOG_WARN(LOG_MODULE, "%s answered: status %d", (const char *)context, status);
    (void)status;
    (void)context;
}

/* Cache only a fully acknowledged theme.  Callback contexts are generation/step tokens,
 * never borrowed session pointers or heap allocations: rejection may omit the callback and
 * accepted commands may answer after a later batch or showUI.  One bounded attempt is kept;
 * missing/failed answers stay dirty until the next ordinary appearance request. */
static pthread_mutex_t g_theme_lock = PTHREAD_MUTEX_INITIALIZER;
static void *g_shown_session, *g_theme_session;
static int g_shown_map = -1, g_theme_map, g_theme_failed, g_theme_sending;
static uintptr_t g_theme_serial, g_theme_generation;
static unsigned g_theme_answered;

static void theme_complete_locked(void) {
    if (g_theme_generation && !g_theme_sending && !g_theme_failed && g_theme_answered == 7u) {
        g_shown_session = g_theme_session;
        g_shown_map = g_theme_map;
    }
}

static void theme_done(int status, cf_ref_t response, void *context) {
    uintptr_t token = (uintptr_t)context, generation = token >> 2;
    unsigned step = (unsigned)(token & 3u);
    (void)response;
    LOG_WARN(LOG_MODULE, "cluster theme command %u answered: status %d", step, status);
    pthread_mutex_lock(&g_theme_lock);
    if (generation == g_theme_generation && step < 3) {
        g_theme_answered |= 1u << step;
        if (status) g_theme_failed = 1;
        theme_complete_locked();
    }
    pthread_mutex_unlock(&g_theme_lock);
}

static void forget_theme(void) {
    pthread_mutex_lock(&g_theme_lock);
    g_theme_generation = 0;
    g_shown_map = -1;
    pthread_mutex_unlock(&g_theme_lock);
}

/* The generation also fences sessions; it is never reused, even if a session address is.
 * If the token space is exhausted, sends continue without caching or callback state. */
static int begin_theme(void *session, int map, uintptr_t *generation) {
    int needed;
    pthread_mutex_lock(&g_theme_lock);
    needed = session != g_shown_session || map != g_shown_map;
    if (needed) {
        g_shown_map = -1;
        g_theme_session = session;
        g_theme_map = map;
        g_theme_answered = 0;
        g_theme_failed = 0;
        g_theme_sending = 1;
        g_theme_generation = g_theme_serial < (UINTPTR_MAX >> 2) ? ++g_theme_serial : 0;
    }
    *generation = g_theme_generation;
    pthread_mutex_unlock(&g_theme_lock);
    return needed;
}

static void finish_theme(uintptr_t generation, int accepted) {
    pthread_mutex_lock(&g_theme_lock);
    if (generation && generation == g_theme_generation) {
        if (!accepted) g_theme_failed = 1;
        g_theme_sending = 0;
        theme_complete_locked();
    }
    pthread_mutex_unlock(&g_theme_lock);
}

static uintptr_t theme_context(uintptr_t generation, unsigned step) {
    return generation ? (generation << 2) | step : 0;
}

/* `zoom_direction`, `night` < 0: none. */
static int send_command(const cflite_t *cf, send_command_fn send, void *session, const char *type,
                        const char *url, int zoom_direction, int night, uintptr_t theme, cf_ref_t main_uuid) {
    cf_ref_t command = cf_dictionary(cf), params = cf_dictionary(cf);
    int status = -1;
    if (command && params) {
        if (main_uuid) cf_set(cf, params, "uuid", main_uuid);
        else cf_set_cstring(cf, params, "uuid", ALT_DISPLAY_UUID);
        if (url) cf_set_cstring(cf, params, "url", url);
        if (zoom_direction >= 0) cf_set_int64(cf, params, "zoomDirection", zoom_direction);
        if (night >= 0) cf_set(cf, params, "nightMode", night ? cf->boolean_true : cf->boolean_false);
        cf_set_cstring(cf, command, "type", type);
        cf_set(cf, command, "params", params);
        status = send(session, command, theme ? theme_done : command_done,
                      theme ? (void *)theme : (void *)type);
    }
    LOG_WARN(LOG_MODULE, "%s for the %s display sent (status %d)", type, main_uuid ? "main" : "cluster", status);
    (void)status;
    cf_release(cf, params);
    cf_release(cf, command);
    return status;
}

/* UI follows the MMI. Only the cluster map can have a forced setting. */
static int send_appearance(const cflite_t *cf, send_command_fn send, void *session, int value,
                           uintptr_t theme, cf_ref_t main_uuid, int ui) {
    const char *type = ui ? "uiAppearanceUpdate" : "mapAppearanceUpdate";
    cf_ref_t command = cf_dictionary(cf), params = cf_dictionary(cf);
    int status = -1;
    if (command && params) {
        if (main_uuid) cf_set(cf, params, "uuid", main_uuid);
        else cf_set_cstring(cf, params, "uuid", ALT_DISPLAY_UUID);
        cf_set_int64(cf, params, "appearanceMode", mode_of(value));
        cf_set_int64(cf, params, "appearanceSetting", setting_of(value));
        cf_set_cstring(cf, command, "type", type);
        cf_set(cf, command, "params", params);
        status = send(session, command, theme ? theme_done : command_done,
                      theme ? (void *)theme : (void *)type);
    }
    LOG_WARN(LOG_MODULE, "%s mode=%d setting=%d display=%s status=%d",
             type, mode_of(value), setting_of(value), main_uuid ? "main" : "cluster", status);
    (void)status;
    cf_release(cf, params);
    cf_release(cf, command);
    return status;
}

/* Dashboard can start before a map app opens. Set the display and its map to
 * the same current MMI mode without toggling the main screen through its opposite. */
static void sync_main_appearance(const cflite_t *cf, send_command_fn send, void *session) {
    int night = -1;
    cf_ref_t uuid = NULL;
    pthread_mutex_lock(&g_session_lock);
    if (send && g_main_display.session == session && g_main_display.ready &&
            g_main_display.night >= 0 && g_main_display.uuid) {
        uuid = cf->retain(g_main_display.uuid);
        night = g_main_display.night;
    }
    pthread_mutex_unlock(&g_session_lock);
    if (uuid) {
        send_command(cf, send, session, "setNightMode", NULL, -1, night, 0, uuid);
        send_appearance(cf, send, session, night, 0, uuid, 1);
        send_appearance(cf, send, session, night, 0, uuid, 0);
        cf->release(uuid);
    }
}

static void run_commands(const cflite_t *cf, send_command_fn send, const alt_commands_t *c) {
    int map = c->map, ui = -1;
    uintptr_t generation;
    pthread_mutex_lock(&g_session_lock);
    if (g_main_display.session == c->session) ui = g_main_display.night;
    pthread_mutex_unlock(&g_session_lock);
    if (c->kind == MAIN_APPEARANCE_START || c->kind == MAIN_APPEARANCE_UPDATE) {
        int active;
        sync_main_appearance(cf, send, c->session);
        /* Stock repeats its global night mode after showUI. Reassert the map
         * setting last, even if the earlier request was acknowledged. */
        pthread_mutex_lock(&g_session_lock);
        active = g_session == c->session;
        pthread_mutex_unlock(&g_session_lock);
        map = cluster_theme();
        if (send && active && map >= 0 && ui >= 0) {
            send_appearance(cf, send, c->session, ui, 0, NULL, 1);
            send_appearance(cf, send, c->session, map, 0, NULL, 0);
        }
        return;
    }
    if (!send) {
        LOG_WARN(LOG_MODULE, "cluster display commands not sent: AirPlayReceiverSessionSendCommand unresolved");
    } else {
        if (c->kind == MAP_SHOW_UI || c->kind == CLUSTER_SELECTION) forget_theme();
        if (c->kind == MAP_SHOW_UI) {
            send_command(cf, send, c->session, "showUI", ALT_DISPLAY_URL, -1, -1, 0, NULL);
            map = cluster_theme();
        }
        if (map >= 0 && begin_theme(c->session, map, &generation)) {
            /* Keep the legacy boolean without inverting the display first. */
            int accepted = send_command(cf, send, c->session, "setNightMode", NULL, -1, mode_of(map),
                                        theme_context(generation, 0), NULL) == 0;
            if (c->kind == MAP_SHOW_UI) sync_main_appearance(cf, send, c->session);
            accepted &= send_appearance(cf, send, c->session, ui >= 0 ? ui : mode_of(map),
                                        theme_context(generation, 1), NULL, 1) == 0;
            accepted &= send_appearance(cf, send, c->session, map, theme_context(generation, 2), NULL, 0) == 0;
            finish_theme(generation, accepted);
        }
        if (c->kind == MAP_KEYFRAME) send_command(cf, send, c->session, "forceKeyFrame", NULL, -1, -1, 0, NULL);
        if (c->kind == MAP_ZOOM)
            send_command(cf, send, c->session, "changeMapZoomLevel", NULL, c->zoom, -1, 0, NULL);
    }
}

/* Caller holds g_session_lock. No heap allocation or borrowed command payloads. */
static int offer_locked(unsigned key) {
    alt_command_item_t item = {0}, replaced;
    int had_old;
    item.gen = g_session_hold;
    item.key = key;
    return alt_command_offer(&g_commands, item, &replaced, &had_old);
}

static void *commands_thread(void *unused) {
    const cflite_t *cf = cflite();
    send_command_fn send = NULL;
    (void)unused;
    for (;;) {
        alt_commands_t c = { .map = -1 };
        alt_zoom_dispatch_t zoom = {0};
        uint32_t generation = 0;
        int valid;
        pthread_mutex_lock(&g_session_lock);
        for (;;) {
            uint64_t now = alt_timing_now_us(), due;
            int index;
            if (g_show_due && now >= g_show_due) {
                offer_locked(ALT_COMMAND_SHOW_UI);
                g_show_due = 0;
            }
            index = alt_command_select(&g_commands, now);
            if (g_main_pending && now >= g_main_due &&
                (index < 0 || g_commands.items[index].key != ALT_COMMAND_IDR)) {
                c.session = g_main_pending;
                g_main_pending = NULL;
                c.kind = MAIN_APPEARANCE_UPDATE;
                break;
            }
            if (index != ALT_COMMAND_NONE) {
                generation = g_commands.generation;
                c.session = (void *)cf->retain(g_session);
                if (index == ALT_COMMAND_ZOOM) {
                    alt_zoom_take(&g_commands, now, &zoom);
                    c.kind = MAP_ZOOM;
                    c.zoom = zoom.direction;
                } else {
                    alt_command_item_t item;
                    alt_command_take(&g_commands, (unsigned)index, &item);
                    c.kind = (enum map_command)item.key;
                    if (item.key == ALT_COMMAND_NIGHT_MODE) {
                        c.map = cluster_theme();
                        if (g_selected) c.kind = CLUSTER_SELECTION;
                        g_selected = 0;
                    }
                }
                break;
            }
            due = g_show_due;
            if (g_main_pending && (!due || g_main_due < due)) due = g_main_due;
            if (g_commands.zoom_steps && (!due || g_commands.zoom_due_us < due))
                due = g_commands.zoom_due_us;
            if (due) alt_condition_wait_until(&g_command_wake, &g_session_lock, due);
            else pthread_cond_wait(g_command_wake.active, &g_session_lock);
        }
        pthread_mutex_unlock(&g_session_lock);
        if (!send) *(void **)&send = dlsym(RTLD_DEFAULT, "AirPlayReceiverSessionSendCommand");
        pthread_mutex_lock(&g_session_lock);
        valid = generation ? g_commands.live && generation == g_commands.generation
                           : c.session == g_main_display.session && g_main_display.ready;
        if (c.kind == MAP_ZOOM) valid = alt_zoom_dispatch_valid(&g_commands, &zoom, alt_timing_now_us());
        pthread_mutex_unlock(&g_session_lock);
        if (valid) run_commands(cf, send, &c);
        cf->release(c.session);
    }
    return NULL;
}

/* The stock startup delay is a deadline, so recovery and wheel input can run
 * immediately. Only a pending standalone main sync needs its own reference. */
static void schedule_command(const cflite_t *cf, void *session, enum map_command kind, int steps) {
    pthread_t thread;
    uint64_t now = alt_timing_now_us(), delayed = now + ALT_SHOW_UI_DELAY_MS * UINT64_C(1000);
    int rc = 0;
    pthread_mutex_lock(&g_session_lock);
    if (!g_worker) {
        rc = alt_condition_init(&g_command_wake);
        if (!rc) rc = pthread_create(&thread, NULL, commands_thread, NULL);
        if (!rc) {
            pthread_detach(thread);
            g_worker = 1;
        }
    }
    if (g_worker) {
        if (kind == MAIN_APPEARANCE_START || kind == MAIN_APPEARANCE_UPDATE) {
            if (session == g_main_display.session && g_main_display.ready) {
                void *old = g_main_pending;
                g_main_pending = session;
                session = old;
                g_main_due = kind == MAIN_APPEARANCE_START ? delayed : now;
            }
        } else if (session == g_session && g_commands.live) {
            if (kind == MAP_SHOW_UI) g_show_due = delayed;
            else if (kind == MAP_KEYFRAME) rc = offer_locked(ALT_COMMAND_IDR);
            else if (kind == MAP_ZOOM) rc = alt_zoom_offer(&g_commands, g_session_hold, steps, now);
            else {
                g_selected |= kind == CLUSTER_SELECTION;
                rc = offer_locked(ALT_COMMAND_NIGHT_MODE);
            }
        }
        pthread_cond_signal(g_command_wake.active);
    }
    pthread_mutex_unlock(&g_session_lock);
    if (session) cf->release(session);
    if (rc) LOG_WARN(LOG_MODULE, "cluster command not scheduled (%d)", rc);
}

static void most_map_on_night_mode(void *session, int night) {
    const cflite_t *cf = cflite();
    int ready = 0;
    if (!cf || !session) return;
    pthread_mutex_lock(&g_session_lock);
    if (g_main_display.session == session) {
        g_main_display.night = night;
        g_main_display.stock_update = 1;
        ready = g_main_display.ready;
    }
    pthread_mutex_unlock(&g_session_lock);
    if (ready) schedule_command(cf, (void *)cf->retain(session), MAIN_APPEARANCE_UPDATE, 0);
}

static void main_display_started(const cflite_t *cf, void *session) {
    int ready = 0;
    if (!session) return;
    pthread_mutex_lock(&g_session_lock);
    if (g_main_display.session == session && !g_main_display.ready) {
        g_main_display.ready = 1;
        ready = 1;
    }
    pthread_mutex_unlock(&g_session_lock);
    if (ready) schedule_command(cf, (void *)cf->retain(session), MAIN_APPEARANCE_START, 0);
}

/* The held session, retained, or NULL. */
static void *held_session(const cflite_t *cf) {
    void *session = NULL;
    pthread_mutex_lock(&g_session_lock);
    if (g_session) session = (void *)cf->retain(g_session);
    pthread_mutex_unlock(&g_session_lock);
    return session;
}

/* CMD_MOST_MAP_ZOOM (bus thread): [int8 MapScale steps, positive out], from Java while the MAP view
 * shows the phone's map. */
static void on_zoom(uint16_t type, uint8_t flags, const uint8_t *payload, uint32_t len, void *ctx) {
    const cflite_t *cf = cflite();
    void *session;
    int steps = len >= 1 ? (int8_t)payload[0] : 0;
    (void)type;
    (void)flags;
    (void)ctx;
    if (!steps || !cf) return;
    if (!(session = held_session(cf))) {
        LOG_WARN(LOG_MODULE, "wheel zoom %d not sent: no cluster stream session", steps);
        return;
    }
    LOG_WARN(LOG_MODULE, "wheel zoom %d: changeMapZoomLevel %s", steps, steps > 0 ? "out" : "in");
    schedule_command(cf, session, MAP_ZOOM, steps);
}

/* CMD_MOST_MAP_APPEARANCE (bus thread): [night, explicit selection, BAP colour], the resolved cluster mode at CarPlay start and on
 * every change.  Kept for the next showUI; sent at once while a session is held. */
static void on_appearance(uint16_t type, uint8_t flags, const uint8_t *payload, uint32_t len, void *ctx) {
    const cflite_t *cf = cflite();
    void *session;
    int map, selected;
    (void)type;
    (void)flags;
    (void)ctx;
    if (!payload || len < 1 || len > 3 || payload[0] > 1) return;
    selected = len >= 2 && payload[1];
    map = payload[0]; /* Older one- and two-byte frames have no preference. */
    if (len == 3) {
        if (payload[2] > 2) return;
        if (payload[2] != 2) map = payload[2] ? FIXED_DARK : FIXED_LIGHT;
    }
    __sync_lock_test_and_set(&g_cluster_theme, map);
    LOG_WARN(LOG_MODULE, "Cluster map mode=%d setting=%d (%s)", mode_of(map), setting_of(map),
             selected ? "driver selection" : "sync");
    if (!cf || !(session = held_session(cf))) return;
    schedule_command(cf, session, selected ? CLUSTER_SELECTION : CLUSTER_APPEARANCE, 0);
}

static void most_map_init(void) {
    bus_on(CMD_MOST_MAP_ZOOM, on_zoom, NULL);
    bus_on(CMD_MOST_MAP_APPEARANCE, on_appearance, NULL);
}

static void most_map_shutdown(void) {
    bus_off(CMD_MOST_MAP_APPEARANCE);
    bus_off(CMD_MOST_MAP_ZOOM);
}

/* ---- One connection of the stream, in stock's screen framing (map11): a 128-byte header
 * (payload size little-endian, type in byte 4), then the payload.  Type 0 is a video frame,
 * AES-CTR encrypted with one keystream across the connection, its NAL units each behind a
 * big-endian length; type 1 the avcC record; the rest is plain and ignored. */

#define ALT_MAX_UNITS 64

typedef void (*derive_screen_key_fn)(const void *master, size_t length, uint64_t connection_id,
                                     uint8_t key[16], uint8_t iv[16]);   /* void: map12 */
typedef int (*ctr_init_fn)(void *context, const uint8_t key[16], const uint8_t iv[16]);
typedef int (*ctr_update_fn)(void *context, const void *in, size_t length, void *out);
typedef void (*ctr_final_fn)(void *context);

typedef struct {
    int fd;
    uint32_t hold;                  /* the held session it belongs to */
    uint32_t stream;                /* its stream in the frame ring; 0 without the ring */
    alt_recovery_policy_t recovery;
    uint64_t bootstrap_due, last_post;
    uint32_t presented;
    int key_pending, have_config;
    int live;                       /* its frames decrypt to H.264: published to Java */
    long long total;
    long frames;
    int dropped;
    uint8_t header[ALT_HEADER_SIZE];
    size_t header_fill;
    uint8_t *payload;
    size_t payload_size, payload_fill, payload_capacity;
    int framed;                     /* 0 once the framing is lost: the rest is only drained */
    int crypto;                     /* 1 ready, -1 unavailable, 0 not yet set up */
    uint64_t context[64];           /* stock's AES_CTR_Context (284 bytes in this libairplay) */
    ctr_update_fn ctr_update;
    ctr_final_fn ctr_final;
    int length_size;                /* bytes before each NAL unit, from the avcC record */
#ifdef CARPLAY_WIRELESS_ALT
    int paired;
    uint64_t keyframe_sent_ms;     /* cleared by a valid map frame */
    uint8_t paired_key[32];
    cp_screen_crypto paired_crypto;
#endif
} alt_rx_t;

/* Allow the first request and retry while either map frames or other phone
 * traffic still arrive. Don't queue more commands during wireless teardown. */
static void request_keyframe(alt_rx_t *rx, uint64_t now) {
    const cflite_t *cf = cflite();
    void *session = NULL;
    if (!cf || now < rx->recovery.request_due_us) return;
    rx->key_pending = 0;
    pthread_mutex_lock(&g_session_lock);
    if (g_session && rx->hold == g_session_hold && g_end_hold != rx->hold)
        session = (void *)cf->retain(g_session);
    pthread_mutex_unlock(&g_session_lock);
    if (!session) return;
#ifdef CARPLAY_WIRELESS_ALT
    if (rx->paired) {
        if (rx->keyframe_sent_ms && cp_wireless_peer_idle_since(session, rx->keyframe_sent_ms)) {
            cf->release(session);
            return;
        }
        rx->keyframe_sent_ms = now_ns() / 1000000u;
    }
#endif
    if (alt_recovery_request(&rx->recovery, rx->stream, ALT_KEYFRAME_RECOVERY, now))
        schedule_command(cf, session, MAP_KEYFRAME, 0);
    else cf->release(session);
}

/* The frame ring, written only by the receiver thread; set up at the first connection. */
static cvr_writer_t g_ring;
static int g_ring_ready;

static int ring_ready(void) {
    if (!g_ring_ready && cvr_writer_open(&g_ring, (uint32_t)now_ns()) == 0) {
        g_ring_ready = 1;
        LOG_WARN(LOG_MODULE, "cluster video ring %s ready for the renderer", CVR_SHM_NAME);
    } else if (!g_ring_ready) {
        LOG_WARN(LOG_MODULE, "cluster video ring %s unavailable errno=%d", CVR_SHM_NAME, errno);
    }
    return g_ring_ready;
}

/* Only sustained presentation resets backoff. Receiving an IDR cancels
 * a pending request but cannot prove that the decoder or window recovered. */
static void recover_stream(alt_rx_t *rx) {
    uint64_t now = alt_timing_now_us();
    uint32_t posted = cvr_load(&g_ring.h->presented);
    if (posted != rx->presented) {
        rx->presented = posted;
        rx->last_post = now;
        alt_recovery_health(&rx->recovery, now, 1);
        if (!rx->recovery.active) rx->key_pending = 0;
    } else if (rx->last_post && now - rx->last_post > UINT64_C(1000000)) {
        alt_recovery_health(&rx->recovery, now, 0);
        rx->last_post = 0;
    }
    if (cvr_writer_requests(&g_ring) || (rx->bootstrap_due && now >= rx->bootstrap_due)) {
        rx->bootstrap_due = 0;
        rx->key_pending = 1;
        alt_recovery_fault(&rx->recovery, now, 0);
    }
    if (rx->key_pending) {
        request_keyframe(rx, now);
        /* A silent start has no renderer yet to ask again. Retry only
         * on the shared schedule and stop on a quiet wireless peer. */
        if (!rx->live && rx->recovery.request_due_us > now)
            rx->bootstrap_due = rx->recovery.request_due_us;
    }
}

/* One validated access unit. The usual four-byte prefixes are already rewritten. */
static int ring_write(alt_rx_t *rx, const uint8_t *data, uint32_t size, uint32_t flags,
                      const alt_avcc_frame_t *frame) {
    uint32_t start;
    uint8_t *out;
    if (!rx->stream) return 0;
    out = cvr_writer_begin(&g_ring, size, &start);
    if (!out) {
        if (!rx->dropped++) LOG_WARN(LOG_MODULE, "cluster stream: a %u-byte access unit does not fit the frame ring", size);
        return 0;
    }
    if (frame && !frame->annexb) {
        /* The complete frame and exact output size were checked before reserving. */
        avcc_to_annexb(data, frame->input_len, frame->length_size, out, size, NULL);
    } else {
        memcpy(out, data, size);
    }
    cvr_writer_commit(&g_ring, start, size, flags, now_ns());
    return 1;
}

/* EVT_MOST_MAP_VIDEO (sticky): Java takes the MAP view during guidance while it is live. */
static void publish_live(alt_rx_t *rx, int live) {
    uint8_t buf[128];
    bus_text_builder_t b;
    rx->live = live;
    bus_text_begin_with(&b, "clustervideo", buf, sizeof(buf));
    bus_text_bool(&b, "live", live != 0);
    bus_text_uint(&b, "stream", rx->stream);
    bus_send_text(EVT_MOST_MAP_VIDEO, BUS_FLAG_STICKY, &b);
    LOG_WARN(LOG_MODULE, "cluster video %s (ring stream %u)", live ? "live" : "ended", rx->stream);
}

static void rx_crypto_start(alt_rx_t *rx) {
    derive_screen_key_fn derive;
    ctr_init_fn init;
    uint8_t master[16], key[16] = { 0 }, iv[16] = { 0 };
    uint64_t id;
    int have_id;
    rx->crypto = -1;
    *(void **)&derive = dlsym(RTLD_DEFAULT, "AirPlay_DeriveAESKeySHA512ForScreen");
    *(void **)&init = dlsym(RTLD_DEFAULT, "AES_CTR_Init");
    *(void **)&rx->ctr_update = dlsym(RTLD_DEFAULT, "AES_CTR_Update");
    *(void **)&rx->ctr_final = dlsym(RTLD_DEFAULT, "AES_CTR_Final");
    pthread_mutex_lock(&g_key_lock);
    memcpy(master, g_master_key, sizeof(master));
    id = g_connection_id;
    have_id = g_connection_id_set;
    pthread_mutex_unlock(&g_key_lock);
    if (!derive || !init || !rx->ctr_update || !rx->ctr_final || !have_id) {
        LOG_WARN(LOG_MODULE, "cluster stream not decrypted: %s", have_id ? "stock's functions unresolved"
                                                                         : "no streamConnectionID");
        return;
    }
    derive(master, sizeof(master), id, key, iv);
    if (init(rx->context, key, iv) == 0) rx->crypto = 1;
    memset(master, 0, sizeof(master));
    memset(key, 0, sizeof(key));
    memset(iv, 0, sizeof(iv));
    LOG_WARN(LOG_MODULE, "cluster stream decryption %s", rx->crypto > 0 ? "set up" : "failed: AES_CTR_Init");
}

static void on_codec(alt_rx_t *rx, const uint8_t *p, size_t n) {
    uint8_t config[MOST_MAP_CONFIG_MAX];
    uint32_t bytes;
    int ls = alt_video_config_to_annexb(p, (uint32_t)n, config, sizeof(config), &bytes);
    if (ls < 0) LOG_WARN(LOG_MODULE, "invalid cluster avcC; keeping previous configuration");
    if (ls > 0 && ring_write(rx, config, bytes, CVR_CONFIG, NULL)) {
        rx->length_size = ls;
        rx->have_config = 1;
    }
}

static void on_frame(alt_rx_t *rx, uint8_t *p, size_t n) {
    alt_avcc_frame_t frame;
#ifdef CARPLAY_WIRELESS_ALT
    if (rx->paired) {
        uint32_t length = (uint32_t)n;
        if (cp_screen_open(&rx->paired_crypto, rx->paired_key, rx->header, p, &length, cp_pair_open) != 0) {
            LOG_WARN(LOG_MODULE, "cluster paired video authentication failed");
            return;
        }
        n = length;
    } else
#endif
    {
        if (!rx->crypto) rx_crypto_start(rx);
        if (rx->crypto < 0 || rx->ctr_update(rx->context, p, n, p) != 0) return;
    }
    if (alt_avcc_prepare_checked(p, (uint32_t)n, rx->length_size, rx->length_size == 4,
                                 &frame, ALT_MAX_UNITS) != 0) return;
    if (!ring_write(rx, p, frame.annexb_len, CVR_FRAME | (frame.idr ? CVR_KEY : 0), &frame)) return;
    if (frame.idr && rx->have_config) {
        rx->bootstrap_due = 0;
        rx->key_pending = 0;
    }
    if (!rx->frames++) LOG_WARN(LOG_MODULE, "cluster stream decrypted: first H.264 frame");
#ifdef CARPLAY_WIRELESS_ALT
    rx->keyframe_sent_ms = 0;
#endif
    if (!rx->live && rx->stream) publish_live(rx, 1);
}

/* Feeds the next bytes of the connection, as they arrive. */
static void rx_feed(alt_rx_t *rx, const uint8_t *p, size_t n) {
    while (n > 0 && rx->framed) {
        size_t take;
        if (rx->header_fill < ALT_HEADER_SIZE) {
            take = ALT_HEADER_SIZE - rx->header_fill < n ? ALT_HEADER_SIZE - rx->header_fill : n;
            memcpy(rx->header + rx->header_fill, p, take);
            rx->header_fill += take;
            p += take;
            n -= take;
            if (rx->header_fill < ALT_HEADER_SIZE) break;
            rx->payload_size = alt_packet_size(rx->header);
            rx->payload_fill = 0;
            if (rx->payload_size > rx->payload_capacity) {
                uint8_t *grown = rx->payload_size <= ALT_PACKET_MAX ? (uint8_t *)realloc(rx->payload, rx->payload_size) : NULL;
                if (!grown) {
                    LOG_WARN(LOG_MODULE, "cluster stream: a %lu-byte packet; the rest is only drained",
                             (unsigned long)rx->payload_size);
                    rx->framed = 0;
                    break;
                }
                rx->payload = grown;
                rx->payload_capacity = rx->payload_size;
            }
        } else {
            take = rx->payload_size - rx->payload_fill < n ? rx->payload_size - rx->payload_fill : n;
            memcpy(rx->payload + rx->payload_fill, p, take);
            rx->payload_fill += take;
            p += take;
            n -= take;
        }
        if (rx->payload_fill == rx->payload_size) {
            if (alt_packet_opcode(rx->header) == ALT_PACKET_VIDEO) on_frame(rx, rx->payload, rx->payload_size);
            else if (alt_packet_opcode(rx->header) == ALT_PACKET_CONFIG) on_codec(rx, rx->payload, rx->payload_size);
            rx->header_fill = 0;
        }
    }
}

/* ---- The receiver: one thread and listener per process, at most one connection - the newest
 * (a newer one means the older is dead).  Every ALT_POLL_MS it also forwards the renderer's
 * key-frame requests and ends a session stock or a new phone session ended. */

static alt_rx_t *start_connection(int fd, int paired, const struct sockaddr_storage *peer) {
    alt_rx_t *rx = (alt_rx_t *)calloc(1, sizeof(*rx));
    if (!rx) {
        close(fd);
        return NULL;
    }
    rx->fd = fd;
    rx->framed = 1;
    rx->length_size = 4;
    pthread_mutex_lock(&g_session_lock);
#ifdef CARPLAY_WIRELESS_ALT
    if (paired) {
        if (!g_session || g_end_hold == g_session_hold || !g_paired_pending || !same_peer(peer, &g_paired_peer)) {
            pthread_mutex_unlock(&g_session_lock);
            close(fd);
            free(rx);
            return NULL;
        }
        rx->paired = 1;
        memcpy(rx->paired_key, g_paired_key, sizeof(rx->paired_key));
        g_paired_pending = 0;
        erase_key(g_paired_key);
    }
#else
    (void)paired;
    (void)peer;
#endif
    g_session_since = 0;
    rx->hold = g_session_hold;
    pthread_mutex_unlock(&g_session_lock);
    return rx;
}

/* `keep_session`: the session outlives this connection (a newer one, or its end is handled). */
static void end_connection(alt_rx_t *rx, const char *why, int keep_session) {
    LOG_WARN(LOG_MODULE, "cluster stream %s after %lld bytes, %ld frames", why, rx->total, rx->frames);
    (void)why;
    if (rx->live) publish_live(rx, 0);
    if (rx->crypto > 0) rx->ctr_final(rx->context);
    if (!keep_session) drop_session(rx->hold, 0, "its stream ended");
    close(rx->fd);
    free(rx->payload);
#ifdef CARPLAY_WIRELESS_ALT
    erase_key(rx->paired_key);
#endif
    free(rx);
}

static void *sink_thread(void *arg) {
    static uint8_t buf[16384];
    int listener = (int)(intptr_t)arg;
#ifdef CARPLAY_WIRELESS_ALT
    const int paired = cp_dio_owner_is_wireless();
#else
    const int paired = 0;
#endif
    alt_rx_t *rx = NULL;
    for (;;) {
        struct pollfd fds[2];
        const char *why;
        uint32_t end;
        int n;
        fds[0].fd = listener;
        fds[1].fd = rx ? rx->fd : -1;
        fds[0].events = fds[1].events = POLLIN;
        fds[0].revents = fds[1].revents = 0;
        n = poll(fds, rx ? 2 : 1, ALT_POLL_MS);
        if (n < 0 && errno != EINTR) usleep(ALT_POLL_MS * 1000);
        if ((end = take_end(&why))) {
            if (rx && rx->hold == end) {
                end_connection(rx, "ended with its session", 1);
                rx = NULL;
            }
            drop_session(end, 0, why);
        }
        if (n > 0 && rx && (fds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t got = read(rx->fd, buf, sizeof(buf));
            if (got > 0) {
                rx->total += got;
                rx_feed(rx, buf, (size_t)got);
#ifdef CARPLAY_WIRELESS_ALT
                if (rx->paired_crypto.failed) {
                    end_connection(rx, "failed authentication", 0);
                    rx = NULL;
                }
#endif
            } else if (got == 0 || (errno != EINTR && errno != EAGAIN)) {
                end_connection(rx, got == 0 ? "closed" : "failed", 0);
                rx = NULL;
            }
        }
        if (n > 0 && (fds[0].revents & POLLIN)) {
            struct sockaddr_storage peer;
            socklen_t length = sizeof(peer);
            int conn = accept(listener, (struct sockaddr *)&peer, &length);
            if (conn >= 0) {
                alt_rx_t *next;
                fcntl(conn, F_SETFD, FD_CLOEXEC);
                next = start_connection(conn, paired, &peer);
                if (next) {
                    if (rx) end_connection(rx, "replaced by a new connection", 1);
                    rx = next;
                    if (ring_ready()) {
                        rx->stream = cvr_writer_new_session(&g_ring);
                        rx->presented = cvr_load(&g_ring.h->presented);
                        rx->bootstrap_due = alt_timing_now_us() + ALT_BOOTSTRAP_US;
                        alt_recovery_reset(&rx->recovery, rx->stream);
                    }
                    LOG_WARN(LOG_MODULE, "cluster %sstream connected (ring stream %u)", paired ? "paired " : "", rx->stream);
                }
            } else if (errno != EINTR && errno != ECONNABORTED && errno != EAGAIN) {
                LOG_WARN(LOG_MODULE, "cluster stream accept failed errno=%d; receiver stops", errno);
                if (rx) end_connection(rx, "closed: the receiver stops", 0);
                return NULL;
            }
        }
        if (rx && rx->stream) recover_stream(rx);
        drop_session(0, 1, "no stream connection came");
    }
}

/* Pick a port the firmware firewall admits on the session's interface. The paired
 * listener uses the control connection's address family. Wired prefers IPv6. */
static int start_sink(int family, int paired) {
    static const int wired_ports[] = ALT_STREAM_PORTS;
    static const int paired_ports[] = {6031, 7100, 7000, 7001, 6100};
    const int *ports = paired ? paired_ports : wired_ports;
    size_t count = paired ? sizeof(paired_ports) / sizeof(paired_ports[0]) : sizeof(wired_ports) / sizeof(wired_ports[0]);
    struct sockaddr_in6 a6;
    struct sockaddr_in a4;
    struct sockaddr *addr = (struct sockaddr *)&a6;
    socklen_t length = sizeof(a6);
    pthread_t thread;
    int fd = socket(family, SOCK_STREAM, 0), reuse = 1;
    size_t i;
    memset(&a6, 0, sizeof(a6));
    memset(&a4, 0, sizeof(a4));
    a6.sin6_family = AF_INET6;
    a6.sin6_addr = in6addr_any;
    a4.sin_family = AF_INET;
    a4.sin_addr.s_addr = htonl(INADDR_ANY);
    if (!paired && fd < 0 && errno == EAFNOSUPPORT) {
        family = AF_INET;
        fd = socket(family, SOCK_STREAM, 0);
    }
    if (family == AF_INET) {
        addr = (struct sockaddr *)&a4;
        length = sizeof(a4);
    }
    if (fd < 0) return 0;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    for (i = 0; i < count; ++i) {
        a6.sin6_port = a4.sin_port = htons((uint16_t)ports[i]);
        if (bind(fd, addr, length) == 0) break;
        if (errno != EADDRINUSE) {
            i = count;
            break;
        }
    }
    if (i == count || listen(fd, 2) != 0
            || pthread_create(&thread, NULL, sink_thread, (void *)(intptr_t)fd) != 0) {
        LOG_WARN(LOG_MODULE, "cluster stream receiver unavailable errno=%d", errno);
        close(fd);
        return 0;
    }
    pthread_detach(thread);
    LOG_WARN(LOG_MODULE, "cluster %sstream receiver listening on IPv%d port %d",
             paired ? "paired " : "", family == AF_INET ? 4 : 6, ports[i]);
    return ports[i];
}

/* The receiver's port, started on first use; 0 when it cannot listen (retried next time). */
static int sink_port(int family, int paired) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static int wired_port, paired_v4_port, paired_v6_port;
    int *port = !paired ? &wired_port : family == AF_INET ? &paired_v4_port : &paired_v6_port;
    pthread_mutex_lock(&lock);
    if (!*port) *port = start_sink(family, paired);
    pthread_mutex_unlock(&lock);
    return *port;
}

/* ---- SETUP replies */

/* Stock's reply `key` (an array, possibly absent) with `value` appended. */
static void append_to_reply(const cflite_t *cf, cf_ref_t reply, const char *key, cf_ref_t value) {
    cf_ref_t current = cf_get(cf, reply, key);
    cf_ref_t extended = current ? cf->array_create_mutable_copy(NULL, 0, current) : cf_array(cf);
    if (extended && value) {
        cf->array_append_value(extended, value);
        cf_set(cf, reply, key, extended);
    }
    cf_release(cf, extended);
    cf_release(cf, value);
}

static cf_ref_t text_ref(const cflite_t *cf, const char *text) {
    return cf->string_create_with_cstring(NULL, text, CF_STRING_ENCODING_UTF8);
}

/* A successful reply enables the cluster display's features (stock never sends
 * `enabledFeatures`) and answers a request for the stream with the receiver's port (stock
 * omits type 111, and the phone then tears the session down: map06). */
static void most_map_on_setup_response(hook_setup_ctx_t *setup) {
    const cflite_t *cf = cflite();
    cf_ref_t streams, stream, descriptor = NULL;
    long i, count;
    int port, ok, family = AF_INET6, paired = 0;
#ifdef CARPLAY_WIRELESS_ALT
    uint8_t key[32];
    struct sockaddr_storage peer;
    paired = cp_dio_owner_is_wireless();
    if (paired && !cp_media_alt_available()) return;
#endif
    if (!cf || setup->result != 0 || !setup->response) return;
    append_to_reply(cf, setup->response, "enabledFeatures", text_ref(cf, "viewAreas"));
    append_to_reply(cf, setup->response, "enabledFeatures", text_ref(cf, "altScreen"));
    streams = setup->request ? cf_get(cf, setup->request, "streams") : NULL;
    count = streams ? cf->array_get_count(streams) : 0;
    for (i = 0; i < count; ++i) {
        cf_ref_t item = cf->array_get_value_at_index(streams, i);
        int64_t type = cf_get_int64(cf, item, "type", &ok);
        if (ok && type == 110) main_display_started(cf, setup->session);
        if (ok && type == ALT_STREAM_TYPE && !descriptor) descriptor = item;
    }
    if (!descriptor || !setup->session) return;
#ifdef CARPLAY_WIRELESS_ALT
    if (paired) {
        family = cp_wireless_control_peer(setup->session, &peer);
        if (family != AF_INET && family != AF_INET6) return;
    }
#endif
    if (!(port = sink_port(family, paired)) || !(stream = cf_dictionary(cf))) return;
#ifdef CARPLAY_WIRELESS_ALT
    if (paired) {
        int ok;
        uint64_t id = (uint64_t)cf_get_int64(cf, descriptor, "streamConnectionID", &ok);
        if (!ok || cp_media_alt_claim(setup->session, id, key) != 0) {
            LOG_WARN(LOG_MODULE, "cluster stream has no fresh paired video key");
            cf->release(stream);
            return;
        }
        hold_session(cf, setup->session, key, &peer);
        erase_key(key);
    } else
#endif
    {
        hold_session(cf, setup->session, NULL, NULL);
    }
    cf_set_int64(cf, stream, "type", ALT_STREAM_TYPE);
    cf_set_int64(cf, stream, "dataPort", port);
    append_to_reply(cf, setup->response, "streams", stream);
    LOG_WARN(LOG_MODULE, "SETUP %u reply: the cluster stream's data port is %d", setup->sequence, port);
    schedule_command(cf, (void *)cf->retain(setup->session), MAP_SHOW_UI, 0);
}

const hook_module_def_t most_map_module_def = {
    .name = "mostmap",
    .priority = HOOK_PRIORITY_NORMAL,
    .enabled = hook_cluster_is_most,
    .on_state = most_map_on_state,
    .on_init = most_map_init,
    .on_shutdown = most_map_shutdown,
    .airplay = {
        .on_setup_request = most_map_on_setup_request,
        .on_setup_response = most_map_on_setup_response,
        .on_server_info_replace = most_map_on_server_info,
        .on_security_info = most_map_on_security_info,
        .on_night_mode = most_map_on_night_mode,
        .on_teardown_final = most_map_on_session_teardown,
    },
};
