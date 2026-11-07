#ifndef ALT_SCREEN_PACKET_H
#define ALT_SCREEN_PACKET_H

#include <stdint.h>

/* Read the original bytes without alignment assumptions. Wireless uses them as AAD. */
#define ALT_HEADER_SIZE 128
enum { ALT_PACKET_VIDEO = 0, ALT_PACKET_CONFIG = 1, ALT_PACKET_DIAGNOSTICS = 5 };

static inline uint32_t alt_packet_size(const uint8_t *h) {
    return (uint32_t)h[0] | ((uint32_t)h[1] << 8) | ((uint32_t)h[2] << 16) | ((uint32_t)h[3] << 24);
}

static inline uint8_t alt_packet_opcode(const uint8_t *h) { return h[4]; }

static inline uint64_t alt_packet_pts(const uint8_t *h) {
    uint64_t pts = 0;
    for (unsigned i = 0; i < 8; ++i) pts |= (uint64_t)h[8 + i] << (8 * i);
    return pts;
}

#endif
