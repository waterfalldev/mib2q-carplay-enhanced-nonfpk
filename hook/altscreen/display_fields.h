#ifndef ALT_DISPLAY_FIELDS_H
#define ALT_DISPLAY_FIELDS_H

#include <stdint.h>

#define ALT_STREAM_TYPE 111

/* AirPlay uses the same geometry keys for both cluster transports. */
typedef int (*alt_set_int_t)(void *, const char *, int64_t);

static inline int alt_set_rect(alt_set_int_t put, void *d, int64_t x, int64_t y, int64_t w, int64_t h) {
    return put(d, "originXPixels", x) || put(d, "originYPixels", y) ||
           put(d, "widthPixels", w) || put(d, "heightPixels", h);
}

static inline int alt_set_display(alt_set_int_t put, void *d, int fps, int w, int h, int mm_w, int mm_h) {
    return put(d, "type", ALT_STREAM_TYPE) || put(d, "maxFPS", fps) ||
           put(d, "widthPixels", w) || put(d, "heightPixels", h) ||
           put(d, "widthPhysical", mm_w) || put(d, "heightPhysical", mm_h);
}

#endif
