#include "ripple_edit.h"
#include "track_edit.h"

#include <math.h>

static const ErAsset *asset(ErProject *project, const char *name, ErMediaKind kind, double seconds)
{
    g_autofree char *path = g_canonicalize_filename(name, NULL);
    ErAsset source = {
        .name = (char *)name, .path = path, .kind = kind, .duration = seconds,
        .width = kind == ER_MEDIA_VIDEO ? 160 : 0, .height = kind == ER_MEDIA_VIDEO ? 90 : 0,
        .fps = kind == ER_MEDIA_VIDEO ? 30 : 0, .has_audio = kind != ER_MEDIA_IMAGE,
    };
    g_autoptr(GError) error = NULL;
    const ErAsset *media = er_project_add_asset(project, &source, &error);
    g_assert_no_error(error);
    g_assert_nonnull(media);
    return media;
}

static const ErClip *place(ErProject *project, const ErAsset *media, const ErTrack *track,
                           const ErTrack *partner, double time)
{
    g_autoptr(GError) error = NULL;
    const ErClip *clip = er_project_place(project, media->id, track->id, partner ? partner->id : NULL,
                                         time, &error);
    g_assert_no_error(error);
    g_assert_nonnull(clip);
    return clip;
}

static const ErClip *clip_at(const ErProject *project, const ErTrack *track, double start)
{
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (g_str_equal(clip->track_id, track->id) && fabs(clip->start - start) < 1e-6)
            return clip;
    }
    return NULL;
}

static void assert_span(const ErClip *clip, double at, double duration, double source)
{
    g_assert_nonnull(clip);
    g_assert_cmpfloat_with_epsilon(clip->start, at, 1e-6);
    g_assert_cmpfloat_with_epsilon(clip->duration, duration, 1e-6);
    g_assert_cmpfloat_with_epsilon(clip->source_start, source, 1e-6);
}

static void test_delete_linked(void)
{
    g_autoptr(ErProject) project = er_project_new();
    const ErTrack *v1 = project->video_tracks->pdata[0], *v2 = project->video_tracks->pdata[1];
    const ErTrack *a1 = project->audio_tracks->pdata[0], *a2 = project->audio_tracks->pdata[1];
    const ErAsset *video = asset(project, "take.mp4", ER_MEDIA_VIDEO, 2);
    const ErAsset *music = asset(project, "music.wav", ER_MEDIA_AUDIO, 8);
    const ErClip *before = place(project, video, v1, NULL, 0);
    const ErClip *deleted = place(project, video, v1, a1, 3);
    const ErClip *after = place(project, video, v1, a1, 6);
    const ErClip *overlay = place(project, video, v2, NULL, 5);
    const ErClip *sound = place(project, music, a2, NULL, 0);
    g_autofree char *id = g_strdup(deleted->id);

    g_autoptr(ErProject) locked = er_project_copy(project);
    g_assert_true(er_project_set_track_flag(locked, a1->id, ER_TRACK_LOCKED, TRUE, NULL));
    g_assert_true(er_project_ripple_delete(locked, id, NULL));
    assert_span(er_project_clip(locked, after->id), 4, 2, 0);
    assert_span(clip_at(locked, a1, 3), 3, 2, 0);
    assert_span(clip_at(locked, a1, 6), 6, 2, 0);

    g_autoptr(GError) error = NULL;
    g_assert_true(er_project_ripple_delete(project, id, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(project->clips->len, ==, 5);
    g_assert_null(er_project_clip(project, id));
    assert_span(before, 0, 2, 0);
    assert_span(after, 4, 2, 0);
    assert_span(clip_at(project, a1, 4), 4, 2, 0);
    assert_span(overlay, 5, 2, 0);
    assert_span(sound, 0, 8, 0);
}

static void test_trim_all(void)
{
    g_autoptr(ErProject) project = er_project_new();
    const ErTrack *v1 = project->video_tracks->pdata[0], *v2 = project->video_tracks->pdata[1];
    const ErTrack *a1 = project->audio_tracks->pdata[0], *a2 = project->audio_tracks->pdata[1];
    const ErTrack *v3 = er_project_add_track(project, ER_VIDEO, NULL);
    const ErAsset *long_take = asset(project, "long.mp4", ER_MEDIA_VIDEO, 6);
    const ErAsset *overlay = asset(project, "overlay.mp4", ER_MEDIA_VIDEO, 3);
    const ErAsset *music = asset(project, "bed.wav", ER_MEDIA_AUDIO, 9);
    const ErClip *linked = place(project, long_take, v1, a1, 0);
    place(project, overlay, v2, NULL, 2);
    const ErClip *after = place(project, overlay, v3, NULL, 8);
    const ErClip *locked = place(project, music, a2, NULL, 0);
    g_assert_true(er_project_set_track_flag(project, a2->id, ER_TRACK_LOCKED, TRUE, NULL));
    const ErMarker *marker = er_project_add_marker(project, 4);
    er_project_set_range_edge(project, TRUE, 2.5);
    g_assert_true(er_project_can_ripple_trim(project, NULL, 3, TRUE));
    g_assert_false(er_project_can_ripple_trim(project, NULL, 0, TRUE));
    g_assert_false(er_project_can_ripple_trim(project, NULL, NAN, TRUE));
    double time = -1;
    /* Selection outside the edit falls back to all unlocked tracks. */
    g_assert_true(er_project_ripple_trim(project, after->id, 3, TRUE, &time));
    g_assert_cmpfloat(time, ==, 2);
    assert_span(linked, 0, 2, 0);
    assert_span(clip_at(project, a1, 0), 0, 2, 0);
    const ErClip *right_video = clip_at(project, v1, 2);
    const ErClip *right_audio = clip_at(project, a1, 2);
    assert_span(right_video, 2, 3, 3);
    assert_span(right_audio, 2, 3, 3);
    g_assert_nonnull(right_video->linked_id);
    g_assert_cmpstr(right_video->linked_id, ==, right_audio->linked_id);
    g_assert_cmpstr(right_video->linked_id, !=, linked->linked_id);
    assert_span(clip_at(project, v2, 2), 2, 2, 1);
    assert_span(after, 7, 3, 0);
    assert_span(locked, 0, 9, 0);
    g_assert_cmpfloat(marker->time, ==, 4);
    g_assert_cmpfloat(project->in_point, ==, 2.5);
}

static void test_trim_scope(void)
{
    g_autoptr(ErProject) project = er_project_new();
    const ErTrack *v1 = project->video_tracks->pdata[0];
    const ErTrack *a1 = project->audio_tracks->pdata[0], *a2 = project->audio_tracks->pdata[1];
    const ErAsset *video = asset(project, "take.mp4", ER_MEDIA_VIDEO, 4);
    const ErAsset *music = asset(project, "music.wav", ER_MEDIA_AUDIO, 8);
    const ErClip *selected = place(project, video, v1, a1, 0);
    const ErClip *next = place(project, video, v1, NULL, 4);
    const ErClip *bed = place(project, music, a2, NULL, 0);
    g_autoptr(ErProject) all = er_project_copy(project);
    g_assert_true(er_project_ripple_trim(all, NULL, 6, FALSE, NULL));
    assert_span(er_project_clip(all, next->id), 4, 2, 0);
    assert_span(er_project_clip(all, bed->id), 0, 6, 0);
    g_assert_cmpfloat(er_project_duration(all), ==, 6);

    double time = -1;
    g_assert_true(er_project_ripple_trim(project, selected->id, 1, FALSE, &time));
    g_assert_cmpfloat(time, ==, 1);
    g_assert_cmpuint(project->clips->len, ==, 4);
    assert_span(selected, 0, 1, 0);
    assert_span(clip_at(project, a1, 0), 0, 1, 0);
    assert_span(next, 1, 4, 0);
    assert_span(bed, 0, 8, 0);
}

static void test_close_gap_and_detach(void)
{
    g_autoptr(ErProject) project = er_project_new();
    const ErTrack *v1 = project->video_tracks->pdata[0];
    const ErTrack *a1 = project->audio_tracks->pdata[0];
    const ErAsset *video = asset(project, "take.mp4", ER_MEDIA_VIDEO, 1);
    const ErAsset *audio = asset(project, "sound.wav", ER_MEDIA_AUDIO, 1);
    const ErClip *first = place(project, video, v1, NULL, 0);
    const ErClip *blocked = place(project, audio, a1, NULL, 1);
    const ErClip *linked = place(project, video, v1, a1, 4);
    const ErClip *later = place(project, video, v1, NULL, 7);
    double from, to;
    g_assert_true(er_project_gap_at(project, v1->id, 1, &from, &to));
    g_assert_cmpfloat(from, ==, 1);
    g_assert_cmpfloat(to, ==, 4);
    g_assert_false(er_project_gap_at(project, v1->id, 0, NULL, NULL));
    g_assert_false(er_project_gap_at(project, v1->id, 8, NULL, NULL));
    /* The linked audio pins the pull one second early: the whole shift would land it on
     * the independent clip, so the search settles on the largest displacement that fits. */
    g_assert_true(er_project_close_gap(project, v1->id, 2));
    assert_span(first, 0, 1, 0);
    assert_span(blocked, 1, 1, 0);
    assert_span(linked, 2, 1, 0);
    const ErClip *partner = clip_at(project, a1, 2);
    assert_span(partner, 2, 1, 0);
    assert_span(later, 5, 1, 0);
    /* Still pinned, so closing the remaining gaps on V1 cannot move the pair. */
    g_assert_false(er_project_close_all_gaps(project, v1->id));
    assert_span(linked, 2, 1, 0);
    g_assert_true(er_project_detach_audio(project, linked->id));
    g_assert_null(linked->linked_id);
    g_assert_null(partner->linked_id);
    g_assert_false(er_project_detach_audio(project, linked->id));
    /* Freed from its audio, the video closes both remaining gaps on V1. */
    g_assert_true(er_project_close_all_gaps(project, v1->id));
    assert_span(linked, 1, 1, 0);
    assert_span(later, 2, 1, 0);
    assert_span(partner, 2, 1, 0);
}

static void test_close_leading_gap(void)
{
    g_autoptr(ErProject) project = er_project_new();
    const ErTrack *v1 = project->video_tracks->pdata[0];
    const ErTrack *a1 = project->audio_tracks->pdata[0];
    const ErAsset *video = asset(project, "take.mp4", ER_MEDIA_VIDEO, 1);
    const ErAsset *audio = asset(project, "sound.wav", ER_MEDIA_AUDIO, 1);
    const ErClip *first = place(project, video, v1, a1, 3);
    const ErClip *later = place(project, video, v1, NULL, 8);
    const ErClip *independent = place(project, audio, a1, NULL, 1.5);
    g_assert_true(er_project_close_all_gaps(project, v1->id));
    assert_span(first, 3, 1, 0);
    assert_span(later, 4, 1, 0);
    /* The full leading shift lands the linked audio cleanly before the independent clip. */
    g_assert_true(er_project_close_gap(project, v1->id, 0));
    assert_span(first, 0, 1, 0);
    assert_span(later, 1, 1, 0);
    assert_span(clip_at(project, a1, 0), 0, 1, 0);
    assert_span(independent, 1.5, 1, 0);
    g_assert_true(er_project_close_all_gaps(project, NULL));
    assert_span(independent, 1, 1, 0);
    g_assert_false(er_project_close_all_gaps(project, NULL));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/ripple/delete-linked", test_delete_linked);
    g_test_add_func("/ripple/trim-all", test_trim_all);
    g_test_add_func("/ripple/trim-scope", test_trim_scope);
    g_test_add_func("/ripple/gap-and-detach", test_close_gap_and_detach);
    g_test_add_func("/ripple/leading-gap", test_close_leading_gap);
    return g_test_run();
}
