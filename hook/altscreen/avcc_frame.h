/* Whole-AU validation/classification. A length-size-4 owned buffer can be
 * rewritten without copying payloads. Never publish a rejected partial AU. */
#ifndef ALT_AVCC_FRAME_H
#define ALT_AVCC_FRAME_H
#include "../../common/alt_video_wire.h"
typedef struct {
    uint32_t input_len, annexb_len;
    uint8_t length_size, annexb, idr;
} alt_avcc_frame_t;
static inline int alt_avcc_prepare_checked(uint8_t *p, uint32_t len, uint8_t ls, int rewrite,
                                           alt_avcc_frame_t *info, unsigned max_units) {
    uint32_t i = 0, total = 0;
    unsigned units = 0;
    int key = 0;
    if (!info)
        return -1;
    memset(info, 0, sizeof(*info));
    if (!p || !len || len > ALT_WIRE_MAX_PAYLOAD || ls < 1 || ls > 4 || (rewrite && ls != 4))
        return -1;
    while (len - i >= ls) {
        uint32_t n = 0, k, prefix = i;
        for (k = 0; k < ls; ++k)
            n = (n << 8) | p[i + k];
        i += ls;
        if (!n || n > len - i || n > ALT_WIRE_MAX_PAYLOAD - 4u ||
            total > ALT_WIRE_MAX_PAYLOAD - 4u - n)
            return -1;
        /* MOST also validates NAL headers on the wired stream. */
        if (max_units && ((p[i] & 128u) || !(p[i] & 31u) || (p[i] & 31u) > 23u ||
                          ++units > max_units))
            return -1;
        if ((p[i] & 31u) == 5u)
            key = 1;
        if (rewrite) {
            p[prefix] = p[prefix + 1] = p[prefix + 2] = 0;
            p[prefix + 3] = 1;
        }
        total += 4u + n;
        i += n;
    }
    if (i != len)
        return -1;
    info->input_len = len;
    info->annexb_len = total;
    info->length_size = ls;
    info->annexb = rewrite ? 1 : 0;
    info->idr = (uint8_t)key;
    return 0;
}
static inline int alt_avcc_prepare(uint8_t *p, uint32_t len, uint8_t ls, int rewrite,
                                   alt_avcc_frame_t *info) {
    return alt_avcc_prepare_checked(p, len, ls, rewrite, info, 0);
}

/* Convert AVCC (length_size-byte BE length prefixes) → Annex-B (00 00 00 01
 * start codes).  All arithmetic uses subtraction form so hostile length fields
 * cannot wrap: `nal > inlen - i` never underflows (loop keeps i <= inlen).
 * Reject the whole access unit if any length is malformed; forwarding a prefix
 * loses decoder references and conceals the need for a new IDR.
 * `out == NULL` = measure only. Returns the exact
 * Annex-B byte count (identical for measure and write passes → exact alloc). */
static inline uint32_t avcc_to_annexb(const uint8_t *in, uint32_t inlen, uint8_t ls,
                               uint8_t *out, uint32_t outcap, int *is_idr)
{
    uint32_t i = 0, o = 0;
    int idr = 0;
    if (is_idr) *is_idr = 0;
    if (ls < 1 || ls > 4) return 0;
    while (inlen - i >= ls) {                            /* i <= inlen invariant */
        uint32_t nal = 0, k;
        for (k = 0; k < ls; k++) nal = (nal << 8) | in[i + k];
        i += ls;                                         /* i <= inlen (checked above) */
        if (nal == 0 || nal > inlen - i) return 0;
        if (nal > 0xFFFFFFFFu - 4 || o > 0xFFFFFFFFu - 4 - nal) return 0;
        if ((in[i] & 0x1f) == 5) idr = 1;
        if (out) {
            if (o + 4 + nal > outcap) return 0;
            out[o] = 0; out[o + 1] = 0; out[o + 2] = 0; out[o + 3] = 1;
            memcpy(out + o + 4, in + i, nal);
        }
        o += 4 + nal;
        i += nal;
    }
    if (i != inlen) return 0;
    if (is_idr) *is_idr = idr;
    return o;
}

#endif
