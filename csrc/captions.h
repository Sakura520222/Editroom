#ifndef EDITROOM_CAPTIONS_H
#define EDITROOM_CAPTIONS_H

#include "project.h"

typedef struct {
    double size, y;
    gboolean hidden, highlight, outline;
    ErColor text_color, highlight_color, outline_color;
} ErCaptionStyle;

typedef struct {
    double start, end; /* Seconds in the original source. */
    char *text;
} ErCaptionCue;

typedef struct {
    double start, end;
    guint start_byte, end_byte;
} ErCaptionWordSpan;

typedef struct {
    double start, end;
    char *text;
    GArray *word_spans; /* ErCaptionWordSpan. Empty for an imported subtitle cue. */
    char *asset_id;
    GArray *source_starts; /* double: original words covered by this block, in order. */
} ErTimelineCaption;

/* A video selection resolves to its unlocked linked sound. */
const ErAsset *er_project_caption_asset(const ErProject *project, const char *clip_id);
gboolean er_project_clip_has_captions(const ErProject *project, const char *clip_id);
gboolean er_project_import_srt(ErProject *project, const char *clip_id, const char *filename, GError **error);
gboolean er_project_import_caption_words(ErProject *project, const char *clip_id, const char *filename, GError **error);
gboolean er_project_set_captioned(ErProject *project, const char *clip_id, gboolean enabled, GError **error);
gboolean er_project_remove_caption_track(ErProject *project);

gboolean er_project_get_caption_style(const ErProject *project, ErCaptionStyle *style);
gboolean er_project_set_caption_style(ErProject *project, const ErCaptionStyle *style, GError **error);
const GPtrArray *er_project_caption_cues(const ErProject *project, const char *asset_id);
const char *er_project_caption_cue_text(const ErProject *project, const char *asset_id,
                                       const ErCaptionCue *cue);
gboolean er_project_set_caption_cue_text(ErProject *project, const char *asset_id,
                                         double source_start, const char *text, GError **error);
GPtrArray *er_project_caption_layout(const ErProject *project);
/* Includes hidden captions so text can be corrected without revealing the track. */
GPtrArray *er_project_caption_edit_layout(const ErProject *project);
/* Uses the block's captured source-word identity; the caller owns the edit transaction. */
gboolean er_project_set_caption_block_text(ErProject *project, const ErTimelineCaption *block,
                                           const char *text, GError **error);

#endif
