#ifndef EDITROOM_PROJECT_H
#define EDITROOM_PROJECT_H

#include <glib.h>
#include <json-glib/json-glib.h>

typedef enum { ER_VIDEO, ER_AUDIO } ErTrackKind;
typedef enum { ER_MEDIA_VIDEO, ER_MEDIA_AUDIO, ER_MEDIA_IMAGE } ErMediaKind;
typedef enum { ER_CLIP_MEDIA, ER_CLIP_SOLID, ER_CLIP_TEXT } ErClipKind;
typedef enum {
    ER_MARKER_WHITE, ER_MARKER_YELLOW, ER_MARKER_GREEN,
    ER_MARKER_BLUE, ER_MARKER_PURPLE, ER_MARKER_RED, ER_MARKER_TINT_COUNT
} ErMarkerTint;
typedef enum {
    ER_FADE_LINEAR, ER_FADE_EASE_IN, ER_FADE_EASE_OUT, ER_FADE_SMOOTH
} ErFadeCurve;
typedef enum {
    ER_TRANSITION_NONE, ER_TRANSITION_DISSOLVE, ER_TRANSITION_DIP_TO_BLACK, ER_TRANSITION_WIPE
} ErTransitionKind;

typedef struct {
    char *id, *name;
    double time;
    ErMarkerTint tint;
    JsonObject *extra;
} ErMarker;

#define ER_TRACK_DUCK_DEFAULT_DB (-12.0)

typedef struct {
    char *id, *duck_under;
    ErTrackKind kind;
    gboolean hidden, muted, solo, locked;
    double gain_db, duck_db;
    JsonObject *extra;
} ErTrack;

typedef struct {
    char *id, *path, *relative_path, *name;
    ErMediaKind kind;
    double duration, fps;
    double audio_duration; /* Probe result, zero when the stream does not declare a duration. */
    int width, height;
    gboolean has_audio;
    JsonObject *extra;
} ErAsset;

typedef struct {
    char *id, *path, *relative_path;
    JsonObject *extra;
} ErMediaFolder;

typedef struct {
    double r, g, b, a;
} ErColor;

typedef struct {
    gboolean present, on;
    ErColor color;
    double width;
} ErTextOutline;

typedef struct {
    gboolean present, on;
    ErColor color;
    double opacity, blur, distance;
} ErTextShadow;

typedef struct {
    gboolean present, on, keep_outside;
    double x, y, width, height, rotation, feather, corners, shadow;
} ErClipMask;

typedef struct {
    gboolean present, on, blue;
    double threshold, feather;
} ErChromaKey;

typedef enum {
    ER_HUE_MASTER, ER_HUE_REDS, ER_HUE_YELLOWS, ER_HUE_GREENS,
    ER_HUE_CYANS, ER_HUE_BLUES, ER_HUE_MAGENTAS, ER_HUE_RANGE_COUNT
} ErHueRange;

typedef struct {
    gboolean present;
    double hue, saturation, lightness;
} ErHueShift;

typedef struct {
    gboolean present, on;
    ErHueShift shifts[ER_HUE_RANGE_COUNT];
} ErHueSaturation;

typedef struct {
    gboolean present, on;
    double black, white, gamma;
} ErLevelsAdjust;

typedef struct {
    char *string, *font_name;
    gboolean bold;
    double size, x, y;
    ErColor color;
    ErTextOutline outline;
    ErTextShadow shadow;
} ErTextStyle;

/* Curve points live in footage seconds, including when a clip is split or trimmed. */
typedef struct {
    double in_from, in_to, out_from, out_to;
    double start_speed, end_speed;
} ErSpeedRamp;

typedef enum {
    ER_MOTION_NONE, ER_MOTION_IN, ER_MOTION_IN_OUT, ER_MOTION_OUT
} ErTransformMode;

typedef struct {
    ErTransformMode mode;
    double from, p1, p2, p3, p4;
    gboolean smooth;
} ErTransformMotion;

typedef struct {
    double scale, x, y;
} ErTransformPose;

typedef struct {
    double scale, x, y;
    ErTransformMotion zoom, x_move, y_move;
} ErClipTransform;

typedef struct ErCaptionData ErCaptionData;
typedef struct ErColorGrade ErColorGrade;

typedef struct {
    char *id, *track_id, *asset_id, *linked_id;
    ErClipKind kind;
    ErColor color;
    ErTextStyle text;
    double start, duration, source_start, gain_db, speed;
    double fade_in, fade_out;
    gboolean freeze, reversed, has_ramp;
    gboolean captioned;
    ErSpeedRamp ramp;
    ErTransitionKind transition_in;
    double transition_duration;
    gboolean has_transform;
    ErClipTransform transform;
    ErClipMask mask;
    ErChromaKey chroma_key;
    ErTextShadow drop_shadow;
    ErHueSaturation hue_saturation;
    ErLevelsAdjust levels;
    ErFadeCurve fade_in_curve, fade_out_curve;
    ErColorGrade *grade;
    JsonObject *extra;
} ErClip;

typedef struct {
    int width, height;
    double fps;
    gboolean settings_locked, hdr; /* Swift hdr:true selects Rec.2020 HLG. */
    char *directory, *export_name, *export_dir;
    GPtrArray *video_tracks, *audio_tracks, *assets, *clips;
    GPtrArray *markers;
    GPtrArray *folders, *hidden_media; /* ErMediaFolder* and char*, respectively. */
    double in_point, out_point; /* NAN represents an unset point. */
    ErCaptionData *captions;
    JsonObject *extra, *document_extra;
} ErProject;

ErProject *er_project_new(void);
ErProject *er_project_copy(const ErProject *project);
JsonArray *er_project_magic_history(const ErProject *project);
void er_project_set_magic_history(ErProject *project, JsonArray *entries);
/* Borrowed template. Copy the structure by value before editing its fields. */
const ErTextStyle *er_text_style_default(void);
/* Style changes are copied into the clip. An unchanged style returns FALSE without an error. */
gboolean er_project_set_solid_color(ErProject *project, const char *clip_id,
                                    const ErColor *color, GError **error);
gboolean er_project_set_text_style(ErProject *project, const char *clip_id,
                                   const ErTextStyle *style, GError **error);
void er_project_free(ErProject *project);
void er_asset_free(ErAsset *asset);

const ErAsset *er_project_asset(const ErProject *project, const char *id);
const ErTrack *er_project_track(const ErProject *project, const char *id);
const ErClip *er_project_clip(const ErProject *project, const char *id);
double er_project_duration(const ErProject *project);
gboolean er_project_track_audible(const ErProject *project, const ErTrack *track);

/* Validates the whole profile before changing it. Explicit settings disable auto-matching on import. */
gboolean er_project_update_sequence(ErProject *project, int width, int height, double fps,
                                    gboolean hdr, gboolean *changed, GError **error);
double er_sequence_standard_fps(double fps);

const ErMarker *er_project_marker(const ErProject *project, const char *id);
const ErMarker *er_project_marker_at(const ErProject *project, double time);
const ErMarker *er_project_add_marker(ErProject *project, double time);
gboolean er_project_update_marker(ErProject *project, const char *id, double time,
                                  const char *name, ErMarkerTint tint);
gboolean er_project_remove_marker(ErProject *project, const char *id);
void er_project_set_range_edge(ErProject *project, gboolean is_in, double time);
void er_project_move_range_edge(ErProject *project, gboolean is_in, double time);
void er_project_clear_range(ErProject *project);
gboolean er_project_range(const ErProject *project, double *start, double *end);
ErProject *er_project_crop(const ErProject *project, double start, double end);

/* Copies the supplied metadata and returns the asset owned by the project. */
const ErAsset *er_project_add_asset(ErProject *project, const ErAsset *asset, GError **error);
/* Adds a solid or a title. A NULL track picks the earliest fitting open video lane; an explicit
 * video track places at the requested span, overwriting only what it covers. */
const ErClip *er_project_add_solid(ErProject *project, double at, double duration,
                                   const ErColor *color, const char *track_id, GError **error);
const ErClip *er_project_add_text(ErProject *project, double at, double duration,
                                  const ErTextStyle *style, const char *track_id, GError **error);
/* Places the full source on the target track, overwriting only the covered interval.
 * For video with audio, audio_track_id can specify the linked audio track. */
const ErClip *er_project_place(ErProject *project, const char *asset_id, const char *track_id,
                              const char *audio_track_id, double start, GError **error);
gboolean er_project_split(ErProject *project, const char *clip_id, double at, GError **error);
gboolean er_project_trim(ErProject *project, const char *clip_id, double start, double end,
                         GError **error);
gboolean er_project_remove(ErProject *project, const char *clip_id, GError **error);

/* Sets the selected clip's fades; a linked clip keeps its own fade settings. */
gboolean er_project_set_fade(ErProject *project, const char *clip_id, double fade_in,
                             double fade_out, ErFadeCurve in_curve, ErFadeCurve out_curve,
                             GError **error);
/* The fade level 0...1 at a timeline time: the lower of the active fade curves. */
double er_clip_fade_gain(const ErClip *clip, double time);
/* Swift FadeCurve.apply: progress 0...1 through linear, cubic in, cubic out, or S curve. */
double er_fade_curve_apply(ErFadeCurve curve, double x);

gboolean er_project_set_transition(ErProject *project, const char *into_id, ErTransitionKind kind,
                                   double duration, GError **error);
gboolean er_project_transition_span(const ErProject *project, const char *into_id,
                                    double *start, double *end);

ErClipTransform er_clip_transform_default(void);
ErTransformMotion er_transform_starter(ErTransformMode mode, double from, double duration);
/* Time is relative to the clip's start. X and Y are fractions of the full frame; Y is down. */
ErTransformPose er_clip_transform_at(const ErClip *clip, double time);
gboolean er_project_set_transform(ErProject *project, const char *clip_id,
                                  const ErClipTransform *transform, GError **error);

ErClipMask er_clip_mask_default(void);
ErChromaKey er_chroma_key_default(void);
ErTextShadow er_clip_shadow_default(void);
gboolean er_project_set_mask(ErProject *project, const char *clip_id, const ErClipMask *mask,
                             GError **error);
gboolean er_project_set_chroma_key(ErProject *project, const char *clip_id, const ErChromaKey *key,
                                   GError **error);
gboolean er_project_set_drop_shadow(ErProject *project, const char *clip_id, const ErTextShadow *shadow,
                                    GError **error);
gboolean er_project_set_hue_saturation(ErProject *project, const char *clip_id,
                                       const ErHueSaturation *value, GError **error);
gboolean er_project_set_levels(ErProject *project, const char *clip_id,
                               const ErLevelsAdjust *value, GError **error);

ErProject *er_project_load(const char *filename, GError **error);
gboolean er_project_save(const ErProject *project, const char *filename, GError **error);
/* A recovery copy stores its original absolute project path alongside the document. */
gboolean er_project_save_recovery(const ErProject *project, const char *recovery_path,
                                  const char *origin, GError **error);
ErProject *er_project_load_recovery(const char *recovery_path, char **origin, GError **error);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(ErProject, er_project_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ErAsset, er_asset_free)

#endif
