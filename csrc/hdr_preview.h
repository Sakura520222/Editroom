#ifndef EDITROOM_HDR_PREVIEW_H
#define EDITROOM_HDR_PREVIEW_H

#include <framework/mlt_frame.h>
#include <glib.h>

/* Presents an HLG frame on an SDR viewer. The underlying render graph remains ten-bit. */
GBytes *er_hdr_preview_frame(mlt_frame frame, int *width, int *height);

#endif
