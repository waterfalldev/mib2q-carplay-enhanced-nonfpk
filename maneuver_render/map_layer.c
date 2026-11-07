/* The MOST MAP view window's content (map_layer.h). */
#include "map_layer.h"
#include "cluster_decoder.h"
#include "cluster_video.h"
#include "platform.h"
#include "alt_timing_stats.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static unsigned g_window, g_serial;
static int g_have = -1;

/* Map thread only. Screen accepting a buffer does not measure the cluster refresh rate. */
static struct {
    uint64_t copy_sum, copy_max, post_sum, post_max;
    uint64_t last_post, last_copy, max_gap;
    unsigned copied, posted;
} timing;

static void report_timing(void) {
    if (!timing.copied) return;
    fprintf(stderr, "map_layer: %u/%u posted, max gap %llu us, mean/max us copy %llu/%llu post %llu/%llu\n",
            timing.posted, timing.copied, (unsigned long long)timing.max_gap,
            (unsigned long long)(timing.copy_sum / timing.copied), (unsigned long long)timing.copy_max,
            (unsigned long long)(timing.post_sum / timing.copied), (unsigned long long)timing.post_max);
    memset(&timing, 0, sizeof(timing));
}

static int64_t now_ns(void) { return (int64_t)alt_timing_now_us() * 1000; }

static void present_latest(int fresh) {
    unsigned char *y, *uv;
    int w, h, y_stride, uv_stride, have;
    unsigned window;
    uint64_t begin, copied, end, copy_us, post_us;
    int ok;
    have = platform_map_window(&w, &h, &window);
    if (have != g_have) cluster_video_want(have);
    g_have = have;
    if (!have) return;
    if (window != g_window) g_serial = 0;           /* a new window gets the newest picture at once */
    if ((!fresh && !cluster_decoder_fresh(g_serial)) || !platform_map_nv12_buffer(&y, &y_stride, &uv, &uv_stride))
        return;
    begin = alt_timing_now_us();
    if (!cluster_decoder_copy(&g_serial, y, y_stride, uv, uv_stride, w, h)) return;
    copied = alt_timing_now_us();
    ok = platform_map_nv12_post();
    end = alt_timing_now_us();
    copy_us = copied >= begin && begin ? copied - begin : 0;
    post_us = end >= copied && copied ? end - copied : 0;
    timing.copy_sum += copy_us;
    timing.post_sum += post_us;
    if (copy_us > timing.copy_max) timing.copy_max = copy_us;
    if (post_us > timing.post_max) timing.post_max = post_us;
    timing.last_copy = copied;
    ++timing.copied;
    if (!ok) return;
    if (timing.last_post && end > timing.last_post && end - timing.last_post > timing.max_gap)
        timing.max_gap = end - timing.last_post;
    timing.last_post = end;
    ++timing.posted;
    cluster_video_presented();
    if (window != g_window) fprintf(stderr, "map_layer: the phone's cluster map on map window %u\n", window);
    g_window = window;
}

void map_layer_tick(void) {
    if (timing.copied && (!g_have || alt_timing_now_us() >= timing.last_copy + CV_IDLE_AFTER_MS * 1000u))
        report_timing();
    present_latest(0);
}

void map_layer_sleep(int64_t ns) {
    const int64_t deadline = now_ns() + ns;
    int64_t left = ns;
    while (g_have > 0 && left > 0) {
        unsigned before = g_serial;
        if (!cluster_decoder_wait(g_serial, left)) return;     /* it slept until the deadline */
        present_latest(1);  /* wait checked freshness; copy still claims the latest under lock */
        left = deadline - now_ns();
        if (g_serial == before) break;          /* not shown (no buffer): sleep the rest, no spin */
    }
    if (left > 0) {
        struct timespec t = { (time_t)(left / 1000000000), (long)(left % 1000000000) };
        while (nanosleep(&t, &t) != 0 && errno == EINTR) { }
    }
}

static int g_run, g_started;
static pthread_t g_thread;

static int running(void) { return __sync_fetch_and_add(&g_run, 0); }

static void *map_main(void *unused) {
    int64_t next_recover = now_ns() + MAP_RECOVER_MS * 1000000LL;
    (void)unused;
    while (running()) {
        int64_t now = now_ns();
        platform_map_check(0);
        if (now >= next_recover) {
            next_recover = now + MAP_RECOVER_MS * 1000000LL;
            platform_map_check(1);
        }
        map_layer_tick();
        map_layer_sleep(MAP_CHECK_MS * 1000000LL);
    }
    report_timing();
    cluster_video_want(0);
    g_have = 0;
    return NULL;
}

void map_layer_start(void) {
    if (g_started) return;
    __sync_lock_test_and_set(&g_run, 1);
    if (pthread_create(&g_thread, NULL, map_main, NULL) != 0) {
        fprintf(stderr, "map_layer: map thread failed errno=%d; no MAP view pictures\n", errno);
        __sync_lock_test_and_set(&g_run, 0);
        return;
    }
    g_started = 1;
}

void map_layer_stop(void) {
    if (!g_started) return;
    __sync_lock_test_and_set(&g_run, 0);
    pthread_join(g_thread, NULL);
    g_started = 0;
}
