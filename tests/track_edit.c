#include "track_edit.h"

#include <gio/gio.h>
#include <glib/gstdio.h>
#include <math.h>

static const ErAsset *make_asset(ErProject *project, const char *name, ErMediaKind kind,
                                double duration)
{
    g_autofree char *path = g_canonicalize_filename(name, NULL);
    ErAsset asset = {
        .name = (char *)name, .path = path, .kind = kind, .duration = duration,
        .width = kind == ER_MEDIA_VIDEO ? 160 : 0, .height = kind == ER_MEDIA_VIDEO ? 90 : 0,
        .fps = kind == ER_MEDIA_VIDEO ? 30 : 0, .has_audio = TRUE
    };
    g_autoptr(GError) error = NULL;
    const ErAsset *added = er_project_add_asset(project, &asset, &error);
    g_assert_no_error(error);
    g_assert_nonnull(added);
    return added;
}

static const ErClip *place(ErProject *project, const ErAsset *asset, const ErTrack *track,
                           const ErTrack *audio, double start)
{
    g_autoptr(GError) error = NULL;
    const ErClip *clip = er_project_place(project, asset->id, track->id, audio ? audio->id : NULL, start, &error);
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

static void assert_linked(const ErClip *left, const ErClip *right, double duration, double source_start)
{
    g_assert_nonnull(left);
    g_assert_nonnull(right);
    g_assert_nonnull(left->linked_id);
    g_assert_cmpstr(left->linked_id, ==, right->linked_id);
    g_assert_cmpstr(left->asset_id, ==, right->asset_id);
    g_assert_cmpfloat_with_epsilon(left->duration, duration, 1e-6);
    g_assert_cmpfloat_with_epsilon(right->duration, duration, 1e-6);
    g_assert_cmpfloat_with_epsilon(left->source_start, source_start, 1e-6);
    g_assert_cmpfloat_with_epsilon(right->source_start, source_start, 1e-6);
}

static void test_track_controls(void)
{
    g_autoptr(ErProject) project = er_project_new();
    g_autoptr(GError) error = NULL;
    const ErTrack *v1 = project->video_tracks->pdata[0];
    const ErTrack *v2 = project->video_tracks->pdata[1];
    const ErTrack *a1 = project->audio_tracks->pdata[0];
    const ErTrack *a2 = project->audio_tracks->pdata[1];
    const ErTrack *v3 = er_project_add_track(project, ER_VIDEO, &error);
    g_assert_no_error(error);
    g_assert_nonnull(v3);
    g_assert_true(er_project_reorder_track(project, v3->id, 0, &error));
    g_assert_true(project->video_tracks->pdata[0] == v3);
    g_assert_true(project->video_tracks->pdata[1] == v1);
    g_assert_true(project->video_tracks->pdata[2] == v2);
    g_assert_true(er_project_set_track_flag(project, v3->id, ER_TRACK_HIDDEN, TRUE, &error));
    g_assert_true(er_project_set_track_flag(project, v3->id, ER_TRACK_LOCKED, TRUE, &error));
    g_assert_true(v3->hidden && v3->locked);
    g_assert_true(er_project_set_track_flag(project, a2->id, ER_TRACK_SOLO, TRUE, &error));
    g_assert_true(er_project_set_track_gain(project, a2->id, -18.24, &error));
    g_assert_true(er_project_track_audible(project, a2));
    g_assert_false(er_project_track_audible(project, a1));
    g_assert_cmpfloat_with_epsilon(a2->gain_db, -18.2, 1e-6);
    g_assert_true(er_project_set_track_flag(project, a2->id, ER_TRACK_MUTED, TRUE, &error));
    g_assert_false(er_project_track_audible(project, a2));
    g_assert_no_error(error);

    const ErAsset *media = make_asset(project, "picture.mp4", ER_MEDIA_VIDEO, 2);
    place(project, media, v1, a1, 0);
    g_autofree char *v1_id = g_strdup(v1->id);
    g_assert_true(er_project_remove_track(project, v1_id, &error));
    g_assert_null(er_project_track(project, v1_id));
    g_assert_cmpuint(project->clips->len, ==, 1);
    g_assert_nonnull(clip_at(project, a1, 0));
    g_assert_true(er_project_remove_track(project, v2->id, &error));
    g_assert_false(er_project_remove_track(project, v3->id, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_assert_cmpuint(project->video_tracks->len, ==, 1);

    g_autofree char *folder = g_dir_make_tmp("editroom-track-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *file = g_build_filename(folder, "track-settings.room", NULL);
    g_assert_true(er_project_save(project, file, &error));
    g_assert_no_error(error);
    g_autoptr(ErProject) loaded = er_project_load(file, &error);
    g_assert_no_error(error);
    const ErTrack *saved_video = loaded->video_tracks->pdata[0];
    const ErTrack *saved_audio = loaded->audio_tracks->pdata[1];
    g_assert_cmpstr(saved_video->id, ==, v3->id);
    g_assert_true(saved_video->hidden && saved_video->locked);
    g_assert_true(saved_audio->solo && saved_audio->muted);
    g_assert_cmpfloat_with_epsilon(saved_audio->gain_db, -18.2, 1e-6);
    g_remove(file);
    g_rmdir(folder);
}

static void test_track_update(void)
{
    g_autoptr(ErProject) project = er_project_new();
    g_autoptr(GError) error = NULL;
    const ErTrack *track = project->video_tracks->pdata[0];
    ErTrackUpdate update = {
        .fields = ER_TRACK_UPDATE_HIDDEN | ER_TRACK_UPDATE_MUTED | ER_TRACK_UPDATE_SOLO |
                  ER_TRACK_UPDATE_LOCKED | ER_TRACK_UPDATE_GAIN,
        .hidden = TRUE, .muted = TRUE, .solo = TRUE, .locked = TRUE, .gain_db = -18.246
    };
    gboolean changed = FALSE;
    g_assert_true(er_project_update_track(project, track->id, &update, &changed, &error));
    g_assert_true(changed);
    g_assert_true(track->hidden && track->muted && track->solo && track->locked);
    g_assert_cmpfloat(track->gain_db, ==, -18.246);
    g_assert_true(er_project_update_track(project, track->id, &update, &changed, &error));
    g_assert_false(changed);
    g_assert_no_error(error);

    update.fields = ER_TRACK_UPDATE_LOCKED | ER_TRACK_UPDATE_GAIN;
    update.locked = FALSE;
    update.gain_db = NAN;
    g_assert_false(er_project_update_track(project, track->id, &update, &changed, &error));
    g_assert_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL);
    g_clear_error(&error);
    g_assert_false(changed);
    g_assert_true(track->locked);
    g_assert_cmpfloat(track->gain_db, ==, -18.246);

    update.gain_db = -100;
    g_assert_true(er_project_update_track(project, track->id, &update, &changed, &error));
    g_assert_no_error(error);
    g_assert_true(changed);
    g_assert_false(track->locked);
    g_assert_true(track->hidden && track->muted && track->solo);
    g_assert_cmpfloat(track->gain_db, ==, -60);
}

static void test_sequence_update(void)
{
    g_autoptr(ErProject) project = er_project_new();
    g_autoptr(GError) error = NULL;
    gboolean changed = FALSE;
    g_assert_false(project->settings_locked);
    g_assert_true(er_project_update_sequence(project, project->width, project->height, project->fps,
                                             project->hdr, &changed, &error));
    g_assert_true(changed);
    g_assert_true(project->settings_locked);

    const double fps = er_sequence_standard_fps(59.95);
    g_assert_cmpfloat(fps, ==, 59.94);
    g_assert_cmpfloat(er_sequence_standard_fps(0), ==, 30);
    g_assert_cmpfloat(er_sequence_standard_fps(200), ==, 120);
    g_assert_true(er_project_update_sequence(project, 1280, 720, fps, TRUE, &changed, &error));
    g_assert_true(changed);
    g_assert_true(er_project_update_sequence(project, 1280, 720, fps, TRUE, &changed, &error));
    g_assert_false(changed);

    g_assert_false(er_project_update_sequence(project, 641, 480, 25, TRUE, &changed, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_false(changed);

    const ErAsset *asset = make_asset(project, "sequence.mp4", ER_MEDIA_VIDEO, 2);
    place(project, asset, project->video_tracks->pdata[0], NULL, 2200000);
    g_assert_false(er_project_update_sequence(project, 640, 480, 1000, FALSE, &changed, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_assert_false(changed);
    g_assert_cmpint(project->width, ==, 1280);
    g_assert_cmpint(project->height, ==, 720);
    g_assert_cmpfloat(project->fps, ==, 59.94);
    g_assert_true(project->hdr);
}

static void test_linked_overwrite(void)
{
    g_autoptr(ErProject) project = er_project_new();
    g_autoptr(GError) error = NULL;
    const ErTrack *v1 = project->video_tracks->pdata[0];
    const ErTrack *v2 = project->video_tracks->pdata[1];
    const ErTrack *a1 = project->audio_tracks->pdata[0];
    const ErTrack *a2 = project->audio_tracks->pdata[1];
    const ErAsset *upper = make_asset(project, "upper.mp4", ER_MEDIA_VIDEO, 5);
    const ErAsset *lower = make_asset(project, "lower.mp4", ER_MEDIA_VIDEO, 2);
    place(project, upper, v2, a2, 0);
    const ErClip *clip = place(project, lower, v1, a1, 0);
    g_autofree char *clip_id = g_strdup(clip->id);
    g_assert_true(er_project_set_track_flag(project, v2->id, ER_TRACK_LOCKED, TRUE, &error));
    g_assert_false(er_project_move_clip(project, clip_id, 1, 1, FALSE, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_assert_cmpuint(project->clips->len, ==, 4);
    assert_linked(clip_at(project, v1, 0), clip_at(project, a1, 0), 2, 0);
    assert_linked(clip_at(project, v2, 0), clip_at(project, a2, 0), 5, 0);

    g_assert_true(er_project_set_track_flag(project, v2->id, ER_TRACK_LOCKED, FALSE, &error));
    g_assert_true(er_project_move_clip(project, clip_id, 1, 1, FALSE, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(project->clips->len, ==, 6);
    g_assert_null(clip_at(project, v1, 0));
    g_assert_null(clip_at(project, a1, 0));
    const ErClip *moved = clip_at(project, v2, 1);
    g_assert_nonnull(moved);
    g_assert_cmpstr(moved->id, ==, clip_id);
    const ErClip *left = clip_at(project, v2, 0);
    const ErClip *right = clip_at(project, v2, 3);
    assert_linked(left, clip_at(project, a2, 0), 1, 0);
    assert_linked(moved, clip_at(project, a2, 1), 2, 0);
    assert_linked(right, clip_at(project, a2, 3), 2, 3);
    g_assert_cmpstr(left->linked_id, !=, right->linked_id);
}

static void test_move_with_independent_audio(void)
{
    g_autoptr(ErProject) project = er_project_new();
    g_autoptr(GError) error = NULL;
    const ErTrack *v1 = project->video_tracks->pdata[0];
    const ErTrack *v2 = project->video_tracks->pdata[1];
    const ErTrack *a1 = project->audio_tracks->pdata[0];
    const ErTrack *a2 = project->audio_tracks->pdata[1];
    const ErAsset *video = make_asset(project, "video.mp4", ER_MEDIA_VIDEO, 2);
    const ErAsset *music = make_asset(project, "music.wav", ER_MEDIA_AUDIO, 4);
    const ErClip *track_music = place(project, music, a2, NULL, 0);
    const ErClip *clip = place(project, video, v1, a1, 0);
    g_autofree char *clip_id = g_strdup(clip->id);
    g_assert_true(er_project_move_clip(project, clip_id, 1, 1, FALSE, &error));
    g_assert_no_error(error);
    g_assert_true(clip_at(project, a2, 0) == track_music);
    assert_linked(clip_at(project, v2, 1), clip_at(project, a1, 1), 2, 0);
    g_assert_true(er_project_move_clip(project, clip_id, 2, 4, TRUE, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(project->video_tracks->len, ==, 3);
    g_assert_cmpuint(project->audio_tracks->len, ==, 2);
    const ErClip *original = clip_at(project, v2, 1);
    const ErClip *copy = clip_at(project, project->video_tracks->pdata[2], 4);
    assert_linked(original, clip_at(project, a1, 1), 2, 0);
    assert_linked(copy, clip_at(project, a1, 4), 2, 0);
    g_assert_cmpstr(original->id, !=, copy->id);
    g_assert_cmpstr(original->linked_id, !=, copy->linked_id);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/tracks/controls-and-reopen", test_track_controls);
    g_test_add_func("/tracks/update-atomically", test_track_update);
    g_test_add_func("/sequence/validate-and-update", test_sequence_update);
    g_test_add_func("/tracks/linked-overwrite", test_linked_overwrite);
    g_test_add_func("/tracks/independent-audio-and-duplicate", test_move_with_independent_audio);
    return g_test_run();
}
