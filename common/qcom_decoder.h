#ifndef QCOM_DECODER_H
#define QCOM_DECODER_H

#include <stddef.h>
#include <stdint.h>

#define kOMXDecoderName "OMX.qcom.video.decoder.avc"
#define kQOMX_ColorFmt_32m 0x7F000004u
#define kQOMX_ExtIndex_DisplayPicBuf "OMX.QCOM.index.config.video.DisplayPictureBuffer"

/* The vendor extension uses Get/SetParameter. Preserve the word at offset 8. */
typedef struct {
    uint32_t nSize, nVersion, vendorWord, enabled, mode;
} DecoderOrderParam;
typedef char DecoderOrderAbi[(sizeof(DecoderOrderParam) == 20 &&
    offsetof(DecoderOrderParam, enabled) == 12 &&
    offsetof(DecoderOrderParam, mode) == 16) ? 1 : -1];

static inline DecoderOrderParam decoder_order_param(void) {
    return (DecoderOrderParam){ .nSize = sizeof(DecoderOrderParam), .nVersion = 0x101u };
}

static inline void decoder_order_enable(DecoderOrderParam *p) {
    p->enabled = 1;
    p->mode = 1;
}

#endif
