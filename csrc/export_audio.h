#ifndef EDITROOM_EXPORT_AUDIO_H
#define EDITROOM_EXPORT_AUDIO_H

#include "project.h"
#include <gio/gio.h>
#include <framework/mlt_service.h>

typedef struct ErExportAudio ErExportAudio;

ErExportAudio *er_export_audio_prepare(const ErProject *project, double target_lufs, double ceiling_dbtp,
                                       GCancellable *cancellable, GError **error);
/* The processed audio must outlive the attached service. */
gboolean er_export_audio_attach(ErExportAudio *audio, mlt_service service, gint *failed, GError **error);
void er_export_audio_free(ErExportAudio *audio);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ErExportAudio, er_export_audio_free)

#endif
