#ifndef EDITROOM_HDR_PREVIEW_H
#define EDITROOM_HDR_PREVIEW_H

#include "source_frames.h"
#include <framework/mlt_producer.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_transition.h>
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
                                  gboolean hlg, gboolean working, gint *failed);

/* Edited HDR timelines use straight 16-bit HLG RGBA between layers. */
#define ER_HLG_ALPHA_PROPERTY "editroom-hlg-alpha"
gboolean er_hlg_layer_attach(mlt_producer producer, gboolean sdr_graphic, gint *failed);
mlt_frame er_hlg_composite(mlt_transition transition, mlt_frame below, mlt_frame above);
gboolean er_hlg_output_attach(mlt_service service, int width, int height, gint *failed, GError **error);
void er_hlg_blend_srgb(guint16 *base, const double rgb[3], double alpha);
double er_hlg_decode16(guint16 code);
guint16 er_hlg_encode16(double light);

#endif
