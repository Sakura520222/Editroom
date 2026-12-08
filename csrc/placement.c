#include "placement.h"
#include "project_internal.h"
#include "track_edit.h"

#include <gio/gio.h>
#include <math.h>

static const double placement_epsilon = 1e-6;

double er_project_placement_duration(const ErProject *project, const ErAsset *asset)
{
    return asset->kind == ER_MEDIA_IMAGE ? 5 :
        MAX(1 / project->fps, floor(asset->duration * project->fps + placement_epsilon) / project->fps);
}

static gboolean track_is_free(const ErProject *project, const ErTrack *track, double first, double last)
{
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (clip->start < last - placement_epsilon &&
            clip->start + clip->duration > first + placement_epsilon &&
            g_ascii_strcasecmp(clip->track_id, track->id) == 0)
            return FALSE;
    }
    return TRUE;
}

static const ErTrack *open_track(ErProject *project, ErTrackKind kind,
                                 double first, double last, GError **error)
{
    GPtrArray *tracks = kind == ER_VIDEO ? project->video_tracks : project->audio_tracks;
    for (guint i = 0; i < tracks->len; i++) {
        const ErTrack *track = tracks->pdata[i];
        if (!track->locked && track_is_free(project, track, first, last))
            return track;
    }
    return er_project_add_track(project, kind, error);
}

const ErClip *er_project_place_at_playhead(ErProject *project, const char *asset_id,
                                           const char *track_id, double time, GError **error)
{
    const ErAsset *asset = er_project_asset(project, asset_id);
    if (!asset || !isfinite(time) || time < 0 || !isfinite(project->fps) || project->fps <= 0) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "素材或放置时间无效。");
        return NULL;
    }
    const double last = time + er_project_placement_duration(project, asset);
    if (!isfinite(last) || last <= time || last > er_project_time_limit(project)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "放置位置超出时间线范围。");
        return NULL;
    }
    const ErTrack *track = track_id ? er_project_track(project, track_id) : NULL;
    if (track_id && (!track || track->locked ||
                     (track->kind == ER_AUDIO ? !asset->has_audio : asset->kind == ER_MEDIA_AUDIO))) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                            "素材与目标轨道不匹配，或轨道已锁定。");
        return NULL;
    }
    const guint video_count = project->video_tracks->len;
    const guint audio_count = project->audio_tracks->len;
    if (!track)
        track = open_track(project, asset->kind == ER_MEDIA_AUDIO ? ER_AUDIO : ER_VIDEO, time, last, error);
    const ErClip *result = NULL;
    if (track) {
        const gboolean link = track->kind == ER_VIDEO && asset->has_audio;
        const ErTrack *audio = link ? open_track(project, ER_AUDIO, time, last, error) : NULL;
        if (!link || audio)
            result = er_project_place(project, asset->id, track->id, audio ? audio->id : NULL, time, error);
    }
    if (!result) {
        g_ptr_array_set_size(project->video_tracks, video_count);
        g_ptr_array_set_size(project->audio_tracks, audio_count);
    }
    return result;
}
