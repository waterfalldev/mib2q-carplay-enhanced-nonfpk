/* MOST also needs the video range to prepare the encoder's NV12 input. */
#include "h264_sps.h"
#include <string.h>
#include "../altscreen_render/h264_sps.h"

int h264_sps_range(const uint8_t *unit, uint32_t bytes, int *matrix) {
    int width, height;
    h264_colour_t colour;
    h264_sps_read_annexb(unit, bytes, &width, &height, &colour);
    *matrix = colour.matrix;
    return colour.full_range;
}
