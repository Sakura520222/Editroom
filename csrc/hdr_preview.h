#ifndef EDITROOM_HDR_PREVIEW_H
#define EDITROOM_HDR_PREVIEW_H

#include "source_frames.h"
#include <framework/mlt_producer.h>
#include <framework/mlt_frame.h>
#include <glib.h>
#include <libavutil/pixfmt.h>

/* Presents an HLG frame on an SDR viewer. The underlying render graph remains ten-bit. */
GBytes *er_hdr_preview_frame(mlt_frame frame, int *width, int *height);

typedef struct {
    enum AVColorTransferCharacteristic transfer;
    enum AVColorPrimaries primaries;
    enum AVColorSpace matrix;
    ErLogProfile log;
    gboolean full;
} ErTimelineColor;

/* Request original Y'CbCr in the source profile, then render to the project space. */
gboolean er_timeline_color_attach(mlt_producer producer, const ErTimelineColor *input,
                                  gboolean hlg, gint *failed);

#endif
