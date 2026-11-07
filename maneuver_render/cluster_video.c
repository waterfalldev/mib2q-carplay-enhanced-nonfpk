/* The phone's cluster stream, read from the hook's frame ring (cluster_video.h). */
#include "cluster_video.h"
#include "cluster_decoder.h"
#include "cluster_video_ring.h"
#include "alt_timing_stats.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define CV_BUSY_SLEEP_MS   4        /* between polls while units arrive, where the ring cannot wake */
#define CV_IDLE_SLEEP_MS   100      /* the longest wait for a record; the poll once nothing came for CV_IDLE_AFTER_MS */
#define CV_ATTACH_RETRY_MS 1000

static int g_run, g_started, g_wanted;
static unsigned g_presented;

void cluster_video_presented(void) { __sync_fetch_and_add(&g_presented, 1u); }
static pthread_mutex_t g_demand_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_demand = PTHREAD_COND_INITIALIZER;
static pthread_t g_thread;

static int running(void) { return __sync_fetch_and_add(&g_run, 0); }

/* Sleeps `ms`, in steps short enough to notice cluster_video_stop. */
static void pause_ms(long ms) {
    while (ms > 0 && running()) {
        long step = ms < CV_IDLE_SLEEP_MS ? ms : CV_IDLE_SLEEP_MS;
        struct timespec t = { 0, step * 1000000L };
        while (nanosleep(&t, &t) != 0 && errno == EINTR) { }
        ms -= step;
    }
}

static void *video_main(void *unused) {
    static uint8_t unit[CVR_RECORD_MAX];
    cvr_reader_t r;
    cvr_record_t rec;
    int attached = 0, last_errno = 0, decoding = 0;
    uint64_t last_unit = 0, last_request = 0;
    uint32_t stream = 0, epoch = 0, posted = 0;
    int need_config = 0, idle = 0;
    uint32_t replay_seq = 0;
    int replaying = 0;
    (void)unused;
    while (running()) {
        int got;
        uint64_t now = alt_timing_now_us();
        if (!__sync_fetch_and_add(&g_wanted, 0)) {
            if (decoding) cluster_decoder_close();
            decoding = need_config = replaying = 0;
            /* Sleep until the window opens or shutdown starts. Recheck under
             * the lock so an open during decoder teardown cannot be lost. */
            pthread_mutex_lock(&g_demand_lock);
            while (running() && !__sync_fetch_and_add(&g_wanted, 0))
                pthread_cond_wait(&g_demand, &g_demand_lock);
            pthread_mutex_unlock(&g_demand_lock);
            continue;
        }
        if (!attached) {
            if (cvr_reader_attach(&r) != 0) {
                if (errno != last_errno)
                    fprintf(stderr, "cluster_video: no frame ring %s yet (errno=%d)\n", CVR_SHM_NAME, errno);
                last_errno = errno;
                pause_ms(CV_ATTACH_RETRY_MS);
                continue;
            }
            attached = 1;
            fprintf(stderr, "cluster_video: following the frame ring %s\n", CVR_SHM_NAME);
        }
        if (!decoding) {
            /* After silence the ring still contains the previous GOP. Keep
             * the read cursor until the producer publishes something new. */
            if (idle && r.epoch == cvr_load(&r.h->epoch) && r.session == cvr_load(&r.h->session)) {
                if (r.seen == cvr_load(&r.h->head)) {
                    if (cvr_reader_wait(&r, CV_IDLE_SLEEP_MS) < 0) pause_ms(CV_IDLE_SLEEP_MS);
                    continue;
                }
                /* The closed decoder needs fresh parameters and an IDR.
                 * A dependent frame alone triggers paced recovery below. */
                need_config = 1;
            } else {
                cvr_reader_restart(&r);
            }
            idle = 0;
            decoding = 1;
            last_unit = now;
        }
        {
            unsigned latest = __sync_fetch_and_add(&g_presented, 0);
            if (posted != latest) {
                posted = latest;
                cvr_store(&r.h->presented, posted);
            }
        }
        got = cvr_reader_next_at(&r, &rec, unit, sizeof(unit), now * 1000ull);
        if (got) {
            int config = (rec.flags & CVR_CONFIG) != 0;
            if (r.epoch != epoch || stream != rec.session) {
                if (stream) cluster_decoder_close();
                stream = rec.session;
                epoch = r.epoch;
                last_request = 0;
                need_config = replaying = 0;
            }
            last_unit = now;
            if (!need_config || config) {
                int recovering = need_config;
                int result = cluster_decoder_feed(rec.session, config, unit, rec.bytes, rec.time_ns);
                need_config = result == CD_NEED_CONFIG;
                if (result == CD_REPLAY) {
                    /* A permanently rejected unit must not spin on its own GOP. */
                    if (replaying && rec.seq == replay_seq) need_config = 1;
                    else {
                        replaying = 1;
                        replay_seq = rec.seq;
                        cvr_reader_restart(&r);
                    }
                } else if (replaying && (int32_t)(rec.seq - replay_seq) >= 0) replaying = 0;
                if (result == CD_NEED_IDR || (recovering && !result)) {
                    r.state = CVR_NEED_KEY;
                    r.waited = 0;
                    r.wants_key = 0;
                }
            }
            if (!need_config) continue;
        } else if (cluster_decoder_poll() == CD_NEED_CONFIG) need_config = 1;
        if ((r.wants_key || need_config) && (!last_request || now - last_request >= CV_KEYFRAME_RETRY_MS * 1000u)) {
            cvr_reader_request_key(&r);
            last_request = now;
            fprintf(stderr, "cluster_video: stream %u: no decodable point in the ring; key frame asked for\n", r.session);
        }
        /* Drain queued replacements before sleeping. While recovering,
         * never rewind to the stale parameter sets that caused the fault. */
        if (got) continue;
        if (now - last_unit >= CV_IDLE_AFTER_MS * 1000u) {
            cluster_decoder_close();
            decoding = need_config = replaying = 0;
            idle = 1;
        }
        /* Woken by the hook's next record; where the ring cannot wake readers, polled. */
        if (cvr_reader_wait(&r, CV_IDLE_SLEEP_MS) < 0)
            pause_ms(now - last_unit < CV_IDLE_AFTER_MS * 1000u ? CV_BUSY_SLEEP_MS : CV_IDLE_SLEEP_MS);
    }
    cluster_decoder_close();
    if (attached) cvr_reader_detach(&r);
    return NULL;
}

void cluster_video_start(void) {
    if (g_started) return;
    __sync_lock_test_and_set(&g_run, 1);
    if (pthread_create(&g_thread, NULL, video_main, NULL) != 0) {
        fprintf(stderr, "cluster_video: reader thread failed errno=%d\n", errno);
        __sync_lock_test_and_set(&g_run, 0);
        return;
    }
    g_started = 1;
}

void cluster_video_stop(void) {
    if (!g_started) return;
    pthread_mutex_lock(&g_demand_lock);
    __sync_lock_test_and_set(&g_run, 0);
    pthread_cond_signal(&g_demand);
    pthread_mutex_unlock(&g_demand_lock);
    pthread_join(g_thread, NULL);
    g_started = 0;
}

void cluster_video_want(int wanted) {
    wanted = !!wanted;
    if (__sync_fetch_and_add(&g_wanted, 0) == wanted) return;
    pthread_mutex_lock(&g_demand_lock);
    __sync_lock_test_and_set(&g_wanted, wanted);
    if (wanted) pthread_cond_signal(&g_demand);
    pthread_mutex_unlock(&g_demand_lock);
}
