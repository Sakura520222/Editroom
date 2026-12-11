#include "mcp_tools.h"

#include "captions.h"
#include "clip_effects.h"
#include "clip_grade.h"
#include "clip_time.h"
#include "media_library.h"
#include "media_notes.h"
#include "placement.h"
#include "project_internal.h"
#include "ripple_edit.h"
#include "track_edit.h"

#include <gio/gio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    TOOL_READ,
    TOOL_EDIT,
    TOOL_EDITOR_COMMAND,
    TOOL_EXPORT,
    TOOL_EXPORT_STATUS,
    TOOL_EXPORT_CANCEL,
    TOOL_FRAME,
    TOOL_LOOK_AT_MEDIA,
    TOOL_GET_TRANSCRIPT,
    TOOL_SEARCH_MEDIA,
    TOOL_IMPORT,
    TOOL_DOWNLOAD,
    TOOL_CAPTIONS,
    TOOL_ANALYZE_MEDIA,
    TOOL_AUTO_EDIT,
} ToolKind;

typedef struct {
    const char *name, *title, *description, *schema;
    ToolKind kind;
} McpTool;

struct ErMcpDeferred {
    ErMcpExportStarted started;
    JsonNode *id;
    gpointer job;
    GDestroyNotify free_job;
    ErMcpImagePoll image_poll;
    ErMcpTranscriptPoll transcript_poll;
    ErMcpImportPoll import_poll;
    ErMcpImportPoll download_poll;
    ErMcpImportPoll captions_poll;
    ErMcpImportPoll analysis_poll;
    ErMcpImportPoll auto_edit_poll;
    char *asset_id;
    char *asset_name;
    gboolean photo, library;
    double image_time; /* Timeline query or source duration. */
};

static const char *const versions[] = {"2025-06-18", "2025-03-26", "2024-11-05"};
static const char *const tints[] = {"white", "yellow", "green", "blue", "purple", "red"};
static const char *const asset_kinds[] = {"video", "audio", "image"};
static const char *const hue_ranges[] = {"master", "reds", "yellows", "greens", "cyans", "blues", "magentas"};

static const McpTool tools[] = {
    {"get_project", "Get project", "The active sequence, tracks, clips, markers, playhead, in/out range and captions.",
     "{\"type\":\"object\",\"properties\":{}}", TOOL_READ},
    {"list_media", "List media", "The active library, with asset IDs, kinds, source paths and available local scene and speech summaries.",
     "{\"type\":\"object\",\"properties\":{}}", TOOL_READ},
    {"list_looks", "List looks", "The built-in color looks that set_grade accepts, plus any .cube file by path.",
     "{\"type\":\"object\",\"properties\":{}}", TOOL_READ},
    {"import_media", "Import media", "Adds files to the library and links folders for ongoing media discovery.",
     "{\"type\":\"object\",\"properties\":{\"paths\":{\"type\":\"array\",\"minItems\":1,"
     "\"items\":{\"type\":\"string\"},\"description\":\"Absolute paths of files or folders.\"}},\"required\":[\"paths\"]}",
     TOOL_IMPORT},
    {"download_media", "Download media", "Downloads one music or sound file you found online and adds it to the library, ready for add_clip. Give the direct link to the audio file (an .mp3, .m4a or .wav), not a web page. Only for music that's free to use; say where you found it and what its licence allows, which is noted beside the file.",
     "{\"type\":\"object\",\"properties\":{"
     "\"url\":{\"type\":\"string\",\"description\":\"https link to the audio file itself.\"},"
     "\"name\":{\"type\":\"string\",\"description\":\"What to call it, like the track and artist.\"},"
     "\"source_page\":{\"type\":\"string\",\"description\":\"The page you found it on.\"},"
     "\"licence\":{\"type\":\"string\",\"description\":\"What the licence says, for example \\\"Pixabay Content License: free to use, no attribution required\\\".\"}},"
     "\"required\":[\"url\",\"source_page\",\"licence\"]}", TOOL_DOWNLOAD},
    {"set_captions", "Set captions", "Captions from what's said: a caption track above the video shows the words of each captioned clip in short phrases, timed to the speech, and follows every trim and move of those clips. Give clip_ids to caption those clips' speech (a video's sound is its linked audio clip); with none, every clip of people talking is captioned (sound from video files and voiceover tracks, not music). Set edit to replace caption text at timeline times. Also sets the captions' style. remove: true takes captions off clip_ids, or removes the caption track with none. Returns the captions.",
     "{\"type\":\"object\",\"properties\":{"
      "\"clip_ids\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}},"
      "\"edit\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"at\":{\"type\":\"number\"},\"text\":{\"type\":\"string\"}},\"required\":[\"at\",\"text\"]}},"
     "\"remove\":{\"type\":\"boolean\"},"
     "\"size\":{\"type\":\"number\",\"description\":\"28...140, relative to a 1080px frame.\"},"
     "\"position\":{\"type\":\"number\",\"description\":\"0.1...0.95 down the frame.\"},"
     "\"highlight\":{\"type\":\"boolean\",\"description\":\"The word being said lights up.\"},"
     "\"hidden\":{\"type\":\"boolean\",\"description\":\"Hide the captions without removing them.\"}}}", TOOL_CAPTIONS},
    {"get_frame", "Get frame", "The composed cut at a time, up to 640 pixels on its longer side.",
     "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
     "\"time\":{\"type\":\"number\",\"description\":\"Timeline seconds. Defaults to the playhead.\"}}}", TOOL_FRAME},
    {"look_at_media", "Look at media", "A library photo or a grid of original video frames with source times.",
     "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
     "\"asset_id\":{\"type\":\"string\",\"description\":\"An ID from list_media or the item's exact name.\"},"
     "\"frames\":{\"type\":\"integer\",\"default\":6,\"description\":\"Number of evenly spaced frames, clamped to 1–12.\"},"
     "\"times\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},"
     "\"description\":\"Source seconds. Uses up to the first 12 when supplied.\"}},"
     "\"required\":[\"asset_id\"]}", TOOL_LOOK_AT_MEDIA},
    {"analyze_media", "Analyze media", "Analyzes original media locally: tempo, beats and bar starts for audio; best source moments, brightness and detected faces for videos and photos. Analysis is cached by source identity. Optional Apple aesthetics scores are unavailable on Windows.",
     "{\"type\":\"object\",\"properties\":{"
     "\"asset_id\":{\"type\":\"string\",\"description\":\"An ID from list_media or the item's exact name.\"},"
     "\"moment_length\":{\"type\":\"number\",\"default\":2,\"exclusiveMinimum\":0,\"description\":\"Length in seconds of the best visual moments.\"}},"
     "\"required\":[\"asset_id\"]}", TOOL_ANALYZE_MEDIA},
    {"auto_edit", "Auto edit", "Builds a cut from locally analyzed media and music beats, or improves the existing picture edit without starting over. One undo restores the original edit. Waits until the complete edit is ready; cancellation leaves the project unchanged.",
     "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{}}", TOOL_AUTO_EDIT},
    {"get_transcript", "Get transcript", "Returns locally recognized sentences, pauses and optional words with source-file times.",
     "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
     "\"asset_id\":{\"type\":\"string\",\"description\":\"An ID from list_media or the item's exact name.\"},"
     "\"words\":{\"type\":\"boolean\",\"default\":false,\"description\":\"Include each recognized word with its start and end.\"}},"
     "\"required\":[\"asset_id\"]}", TOOL_GET_TRANSCRIPT},
    {"search_media", "Search media", "Searches library names and available local media indexes, including cached speech.",
     "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
     "\"shows\":{\"type\":\"string\",\"description\":\"Words describing the shot.\"},"
     "\"said\":{\"type\":\"string\",\"description\":\"Words someone says, in order.\"}}}", TOOL_SEARCH_MEDIA},
    {"add_clip", "Add clip", "Places a library item on the timeline, linking a video's accompanying audio.",
     "{\"type\":\"object\",\"properties\":{"
     "\"asset_id\":{\"type\":\"string\",\"description\":\"An ID from list_media or the item's exact name.\"},"
     "\"track\":{\"type\":\"string\",\"description\":\"V1 or A1 by default, depending on the media kind.\"},"
     "\"start\":{\"type\":\"number\",\"description\":\"Timeline seconds. Defaults to the end of the track.\"},"
     "\"source_start\":{\"type\":\"number\",\"description\":\"Source seconds. Defaults to 0.\"},"
     "\"duration\":{\"type\":\"number\",\"description\":\"Seconds. Defaults to the rest of the file or 5 for a photo.\"}},"
     "\"required\":[\"asset_id\"]}", TOOL_EDIT},
    {"split_clip", "Split clip", "Cuts a clip and unlocked linked clips at a timeline position.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"},\"at\":{\"type\":\"number\"}},\"required\":[\"clip_id\",\"at\"]}", TOOL_EDIT},
    {"delete_clips", "Delete clips", "Deletes clips and anything linked to them.",
     "{\"type\":\"object\",\"properties\":{\"clip_ids\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}},"
     "\"ripple\":{\"type\":\"boolean\",\"description\":\"Close the gap left behind (default false).\"}},"
     "\"required\":[\"clip_ids\"]}", TOOL_EDIT},
    {"duplicate_clip", "Duplicate clip", "Copies a clip (and anything linked to it) to another time.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"},"
     "\"start\":{\"type\":\"number\",\"description\":\"Timeline seconds. Defaults to the end of the clips.\"}},"
     "\"required\":[\"clip_id\"]}", TOOL_EDIT},
    {"detach_audio", "Detach audio", "Unlinks a video from its sound, so each can be moved, trimmed or deleted on its own.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"}},\"required\":[\"clip_id\"]}", TOOL_EDIT},
    {"reverse_clip", "Reverse", "Plays a clip (and its linked sound) backwards; again plays it forwards.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"}},\"required\":[\"clip_id\"]}", TOOL_EDIT},
    {"freeze_frame", "Freeze frame", "Holds one frame of a video clip: the clip is cut there, the held frame goes in, and what follows on its tracks moves along to make room.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"},"
     "\"at\":{\"type\":\"number\",\"description\":\"Timeline seconds. Defaults to the middle.\"},"
     "\"seconds\":{\"type\":\"number\",\"description\":\"Hold length. Defaults to 2.\"}},"
     "\"required\":[\"clip_id\"]}", TOOL_EDIT},
    {"set_audio", "Set level and fades", "A clip's sound level, and its fades: a sound clip's fade its sound, a video, photo, title or solid's fade its picture (in from black, out to black).",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"},"
     "\"gain_db\":{\"type\":\"number\",\"description\":\"Sound level in dB, -60...12.\"},"
     "\"fade_in\":{\"type\":\"number\",\"description\":\"Seconds.\"},"
     "\"fade_out\":{\"type\":\"number\",\"description\":\"Seconds.\"}},"
     "\"required\":[\"clip_id\"]}", TOOL_EDIT},
    {"set_transition", "Set transition", "A transition into a clip from the clip that ends where it starts on the same track.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\",\"description\":\"The later clip's id.\"},"
     "\"kind\":{\"type\":\"string\",\"enum\":[\"dissolve\",\"dipToBlack\",\"wipe\",\"none\"]},"
     "\"duration\":{\"type\":\"number\",\"description\":\"Seconds (default 0.5).\"}},"
     "\"required\":[\"clip_id\",\"kind\"]}", TOOL_EDIT},
    {"set_grade", "Color", "The Color effect (look, exposure, contrast, saturation, temperature, wheels) for video and photo clips; titles and solids have their own color. Leave out what shouldn't change.",
     "{\"type\":\"object\",\"properties\":{"
     "\"clip_ids\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}},"
     "\"clip_id\":{\"type\":\"string\",\"description\":\"A single clip, instead of clip_ids.\"},"
     "\"look\":{\"type\":\"string\",\"description\":\"A look from list_looks, or a path to a .cube file.\"},"
     "\"look_intensity\":{\"type\":\"number\",\"description\":\"0...1.\"},"
     "\"exposure\":{\"type\":\"number\",\"description\":\"Stops, -2...2.\"},"
     "\"contrast\":{\"type\":\"number\",\"description\":\"-50...50.\"},"
     "\"saturation\":{\"type\":\"number\",\"description\":\"-100...100.\"},"
     "\"temperature\":{\"type\":\"number\",\"description\":\"-50...50.\"},"
     "\"tint\":{\"type\":\"number\",\"description\":\"-50...50.\"},"
     "\"shadows_level\":{\"type\":\"number\",\"description\":\"-100...100.\"},"
     "\"midtones_level\":{\"type\":\"number\",\"description\":\"-100...100.\"},"
     "\"highlights_level\":{\"type\":\"number\",\"description\":\"-100...100.\"},"
     "\"enabled\":{\"type\":\"boolean\",\"description\":\"False disables this clip's color effect.\"}}}", TOOL_EDIT},
    {"set_speed_ramp", "Set speed ramp", "A speed ramp on a clip (and its linked sound): it plays at `around` speed, eases into `speed` for the part of the file from `from` to `to`, then eases back. For a slow-motion moment (speed 0.25, around 1), fast-normal-fast B-roll (speed 1, around 4), or ramping into a cut (`to` left out, `speed` 4: it eases up toward the clip's end). Times are seconds in the file, like source_start. The clip's length changes; clips after it on the track move to stay butted up. remove: true takes a clip's ramp away.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"},"
     "\"speed\":{\"type\":\"number\",\"description\":\"The middle speed, 0.05...100.\"},"
     "\"around\":{\"type\":\"number\",\"description\":\"The speed either side (default 1).\"},"
     "\"from\":{\"type\":\"number\",\"description\":\"Seconds in the file.\"},"
     "\"to\":{\"type\":\"number\",\"description\":\"Seconds in the file. Leave out to ramp into the cut.\"},"
     "\"ease\":{\"type\":\"number\",\"description\":\"Blend time in seconds (default 0.4).\"},"
     "\"remove\":{\"type\":\"boolean\"}},\"required\":[\"clip_id\"]}", TOOL_EDIT},
    {"note_media", "Note what's in media", "Saves what you saw in a library item after looking at it, for later edits: what happens and where (times in the file), the people, the place, the light, how steady, and its best and weakest moments. Two or three short lines. list_media hands it back as \"notes\", so it needn't be looked at again. Replaces any note it had; kept on this computer, never in the project.",
     "{\"type\":\"object\",\"properties\":{\"asset_id\":{\"type\":\"string\",\"description\":\"An ID from list_media or the item's exact name.\"},"
     "\"notes\":{\"type\":\"string\",\"description\":\"What's in it, with times, like \\\"0-3s girl in a high chair eating noodles; 3-8s close-up, laughing at the camera, best moment 5s; bright kitchen, handheld but steady.\\\"\"}},"
     "\"required\":[\"asset_id\",\"notes\"]}", TOOL_EDIT},
    {"set_effects", "Hue/saturation, levels, mask and green screen",
     "Effects on video and photos: Hue/Saturation followed by Levels, after the grade. Mask also works on solids, before transform; its shadow makes picture-in-picture. Green/blue screen reveals tracks below. Give an object to add/change one, leaving other effects unchanged; {\"remove\":true} or false removes it. One call is one undo. Voice Isolation requires Apple's audio unit and is unavailable on Windows; requests fail without changing any effects.",
     "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{\"clip_id\":{\"type\":\"string\"},"
     "\"hue_saturation\":{\"anyOf\":[{\"type\":\"object\"},{\"const\":false}],\"description\":\"remove, on, range (master/reds/yellows/greens/cyans/blues/magentas; default master), hue (-180...180), saturation (-100...100), lightness (-100...100). Each range retains its values.\"},"
     "\"levels\":{\"anyOf\":[{\"type\":\"object\"},{\"const\":false}],\"description\":\"remove, on, black (0...254), white (1...255), midtones (0...255 input position between black/white; nearer black brightens). Black/white keep the existing gamma unless midtones is supplied.\"},"
     "\"mask\":{\"anyOf\":[{\"type\":\"object\"},{\"const\":false}],\"description\":\"remove, on, x/y (centre from the frame top left), width/height (fractions), corners (0...100), feather (0...200 points at 1080 height), shadow (0...100).\"},"
     "\"green_screen\":{\"anyOf\":[{\"type\":\"object\"},{\"const\":false}],\"description\":\"remove, on, screen (green/blue), threshold (0...100, default 40), feather (0...100, default 10).\"},"
     "\"voice_isolation\":{\"anyOf\":[{\"type\":\"object\"},{\"const\":false}],\"description\":\"Unavailable on Windows: returns an explicit unsupported error, not substitute denoising.\"}},"
     "\"required\":[\"clip_id\"]}", TOOL_EDIT},
    {"set_transform", "Position, scale and zoom", "Moves and scales a video, photo or solid in the frame, for reframing (keeping a subject in a vertical crop, a picture-in-picture). With zoom, it animates over the clip between the full frame and this scale and framing: pushing in on a moment, or following the action in a screen recording. A title's place is set with set_title_style.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"},"
     "\"scale\":{\"type\":\"number\",\"description\":\"1 fits the frame; 2 is twice as big (0.05...10). With zoom, how far in it goes (default 2).\"},"
     "\"x\":{\"type\":\"number\",\"description\":\"Offset of its centre across, as a fraction of the frame's width (0 is centred, 0.5 is the right edge).\"},"
     "\"y\":{\"type\":\"number\",\"description\":\"Offset down, as a fraction of the frame's height (0 is centred, positive is lower).\"},"
     "\"focus_x\":{\"type\":\"number\",\"description\":\"Instead of x: the point to frame, across the picture (0 left edge, 0.5 centre, 1 right edge).\"},"
     "\"focus_y\":{\"type\":\"number\",\"description\":\"Instead of y: the point to frame, down the picture (0 top, 0.5 centre, 1 bottom).\"},"
     "\"zoom\":{\"type\":\"string\",\"enum\":[\"in\",\"in_out\",\"out\",\"off\"],\"description\":\"Animate between the full frame and this framing.\"},"
     "\"zoom_from\":{\"type\":\"number\",\"description\":\"Starting scale when animating zoom (default 1.0).\"},"
     "\"zoom_seconds\":{\"type\":\"number\",\"description\":\"How long each move takes (default a quarter of the clip, 0.5 to 2 seconds).\"},"
     "\"zoom_start\":{\"type\":\"number\",\"description\":\"Seconds into the clip when the move starts.\"},"
     "\"zoom_smooth\":{\"type\":\"boolean\",\"description\":\"Eased in and out (the default), or false for an even pace.\"},"
     "\"x_move\":{\"type\":\"string\",\"enum\":[\"in\",\"in_out\",\"out\",\"off\"],\"description\":\"Animate X (pan).\"},"
     "\"x_from\":{\"type\":\"number\",\"description\":\"Starting X offset when animating X.\"},"
     "\"from_focus_x\":{\"type\":\"number\",\"description\":\"Instead of x_from: starting focus point across the picture.\"},"
     "\"x_seconds\":{\"type\":\"number\",\"description\":\"Duration of the X move in seconds.\"},"
     "\"x_start\":{\"type\":\"number\",\"description\":\"Seconds into the clip when the X move starts.\"},"
     "\"x_smooth\":{\"type\":\"boolean\",\"description\":\"Eased X move (default true).\"},"
     "\"y_move\":{\"type\":\"string\",\"enum\":[\"in\",\"in_out\",\"out\",\"off\"],\"description\":\"Animate Y (tilt).\"},"
     "\"y_from\":{\"type\":\"number\",\"description\":\"Starting Y offset when animating Y.\"},"
     "\"from_focus_y\":{\"type\":\"number\",\"description\":\"Instead of y_from: starting focus point down the picture.\"},"
     "\"y_seconds\":{\"type\":\"number\",\"description\":\"Duration of the Y move in seconds.\"},"
     "\"y_start\":{\"type\":\"number\",\"description\":\"Seconds into the clip when the Y move starts.\"},"
     "\"y_smooth\":{\"type\":\"boolean\",\"description\":\"Eased Y move (default true).\"},"
     "\"reset\":{\"type\":\"boolean\",\"description\":\"Back to fitted and centred, with no zoom or position animation.\"}},"
     "\"required\":[\"clip_id\"]}", TOOL_EDIT},
    {"add_title", "Add title", "Adds a text title, typed in.",
     "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\"},"
     "\"start\":{\"type\":\"number\",\"description\":\"Default 0.\"},"
     "\"duration\":{\"type\":\"number\",\"description\":\"Default 3.\"},"
     "\"track\":{\"type\":\"string\",\"description\":\"A video track (default: one that's free there, above V1).\"}},"
     "\"required\":[\"text\"]}", TOOL_EDIT},
    {"add_solid", "Add solid", "Adds a solid color (a background, a flash, a color card).",
     "{\"type\":\"object\",\"properties\":{"
     "\"color\":{\"type\":\"string\",\"description\":\"Hex, like #1A1A1A.\"},"
     "\"start\":{\"type\":\"number\",\"description\":\"Default 0.\"},"
     "\"duration\":{\"type\":\"number\",\"description\":\"Default 3.\"},"
     "\"track\":{\"type\":\"string\",\"description\":\"A video track (default: one that's free there).\"}}}", TOOL_EDIT},
    {"set_title_style", "Set title style", "Changes a title's words, font, size, weight, color, position, outline and shadow.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"},"
     "\"text\":{\"type\":\"string\"},\"font\":{\"type\":\"string\",\"description\":\"Family name, or System.\"},"
     "\"size\":{\"type\":\"number\"},\"bold\":{\"type\":\"boolean\"},"
     "\"color\":{\"type\":\"string\",\"description\":\"Hex, like #FF4A1C.\"},"
     "\"x\":{\"type\":\"number\",\"description\":\"Horizontal center, 0...1.\"},"
     "\"y\":{\"type\":\"number\",\"description\":\"Vertical center, 0...1.\"},"
     "\"outline\":{\"type\":\"boolean\"},\"outline_color\":{\"type\":\"string\"},\"outline_width\":{\"type\":\"number\"},"
     "\"shadow\":{\"type\":\"boolean\"},\"shadow_color\":{\"type\":\"string\"},\"shadow_opacity\":{\"type\":\"number\"},"
     "\"shadow_blur\":{\"type\":\"number\"},\"shadow_distance\":{\"type\":\"number\"}},"
     "\"required\":[\"clip_id\"]}", TOOL_EDIT},
    {"set_solid_color", "Solid color", "Changes a solid's color.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"},"
     "\"color\":{\"type\":\"string\",\"description\":\"Hex, like #1A1A1A.\"}},"
     "\"required\":[\"clip_id\",\"color\"]}", TOOL_EDIT},
    {"delete_markers", "Delete markers", "Removes markers.",
     "{\"type\":\"object\",\"properties\":{\"marker_ids\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}},"
     "\"all\":{\"type\":\"boolean\",\"description\":\"Remove every marker.\"}}}", TOOL_EDIT},
    {"trim_clip", "Trim clip", "Sets the clip's start and/or end on the timeline, and trims its unlocked links.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"},\"start\":{\"type\":\"number\"},\"end\":{\"type\":\"number\"}},\"required\":[\"clip_id\"]}", TOOL_EDIT},
    {"move_clip", "Move clip", "Moves a clip and its unlocked links, optionally to another existing track of the same kind.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"},\"start\":{\"type\":\"number\"},\"track\":{\"type\":\"string\"}},\"required\":[\"clip_id\",\"start\"]}", TOOL_EDIT},
    {"set_speed", "Set speed", "Sets a clip's speed between 0.05 and 100, keeping the same footage.",
     "{\"type\":\"object\",\"properties\":{\"clip_id\":{\"type\":\"string\"},\"speed\":{\"type\":\"number\"}},\"required\":[\"clip_id\",\"speed\"]}", TOOL_EDIT},
    {"add_track", "Add track", "Adds an empty video or audio track.",
     "{\"type\":\"object\",\"properties\":{\"kind\":{\"type\":\"string\",\"enum\":[\"video\",\"audio\"]}},\"required\":[\"kind\"]}", TOOL_EDIT},
    {"set_track", "Set track", "Updates a track's switches and level.",
     "{\"type\":\"object\",\"properties\":{"
     "\"track\":{\"type\":\"string\",\"description\":\"A track such as V1 or A1 (see get_project).\"},"
     "\"hidden\":{\"type\":\"boolean\",\"description\":\"Video track visibility.\"},"
     "\"muted\":{\"type\":\"boolean\",\"description\":\"Audio track mute.\"},"
     "\"solo\":{\"type\":\"boolean\",\"description\":\"Audio track solo.\"},"
     "\"locked\":{\"type\":\"boolean\"},"
     "\"gain_db\":{\"type\":\"number\",\"description\":\"Audio track gain in dB, clamped to -60 through 12.\"}},"
     "\"required\":[\"track\"]}", TOOL_EDIT},
    {"set_sequence", "Set sequence", "Updates the sequence frame size, frame rate or dynamic range.",
     "{\"type\":\"object\",\"properties\":{"
     "\"width\":{\"type\":\"integer\",\"minimum\":16,\"maximum\":8192,\"description\":\"Supply with height.\"},"
     "\"height\":{\"type\":\"integer\",\"minimum\":16,\"maximum\":8192,\"description\":\"Supply with width.\"},"
     "\"fps\":{\"type\":\"number\",\"description\":\"Rounded to a standard frame rate.\"},"
     "\"hdr\":{\"type\":\"boolean\",\"description\":\"True for Rec.2020 HLG, false for Rec.709 SDR.\"}}}", TOOL_EDIT},
    {"playback", "Playback", "Plays, pauses or moves the playhead.",
     "{\"type\":\"object\",\"properties\":{"
     "\"action\":{\"type\":\"string\",\"enum\":[\"play\",\"pause\",\"seek\"]},"
     "\"time\":{\"type\":\"number\",\"description\":\"Timeline seconds. Required for seek.\"}},"
     "\"required\":[\"action\"]}", TOOL_EDITOR_COMMAND},
    {"history", "Undo or redo", "Undoes or redoes the last change. Each editing tool call is one change.",
     "{\"type\":\"object\",\"properties\":{"
     "\"action\":{\"type\":\"string\",\"enum\":[\"undo\",\"redo\"]}},\"required\":[\"action\"]}",
     TOOL_EDITOR_COMMAND},
    {"save_project", "Save project", "Saves the active project to its current file.",
     "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{}}", TOOL_EDITOR_COMMAND},
    {"set_marker", "Set marker", "Adds a timeline marker or updates an existing marker by ID.",
     "{\"type\":\"object\",\"properties\":{\"marker_id\":{\"type\":\"string\"},\"time\":{\"type\":\"number\"},\"name\":{\"type\":\"string\"},\"color\":{\"type\":\"string\",\"enum\":[\"white\",\"yellow\",\"green\",\"blue\",\"purple\",\"red\"]}}}", TOOL_EDIT},
    {"set_in_out", "Set in and out", "Sets the timeline's in/out range or clears it.",
     "{\"type\":\"object\",\"properties\":{\"in\":{\"type\":\"number\"},\"out\":{\"type\":\"number\"},\"clear\":{\"type\":\"boolean\"}}}", TOOL_EDIT},
    {"export", "Export",
     "Queues an export. Saves to the last export folder, beside the project, or in Videos. Existing files are preserved.",
     "{\"type\":\"object\",\"properties\":{"
     "\"name\":{\"type\":\"string\",\"description\":\"Basename, without extension; defaults to the project's export name.\"},"
     "\"format\":{\"type\":\"string\",\"enum\":[\"video\",\"audio\"],\"default\":\"video\",\"description\":\"MP4 video or WAV audio.\"},"
     "\"shape\":{\"type\":\"string\",\"enum\":[\"original\",\"vertical\",\"square\",\"portrait\"],\"default\":\"original\"},"
     "\"height\":{\"type\":\"integer\",\"minimum\":144,\"maximum\":4320,\"description\":\"Pixels; the short side for a cropped shape. Defaults to the sequence.\"},"
     "\"codec\":{\"type\":\"string\",\"enum\":[\"h264\",\"hevc\"],\"default\":\"h264\"},"
     "\"quality\":{\"type\":\"string\",\"enum\":[\"high\",\"web\"],\"default\":\"high\"},"
     "\"include_audio\":{\"type\":\"boolean\",\"default\":true},"
     "\"loudness\":{\"type\":\"number\",\"minimum\":-40,\"maximum\":-5,\"description\":\"Target in LUFS. Omit to keep the mix levels.\"},"
     "\"range_only\":{\"type\":\"boolean\",\"default\":false,\"description\":\"Export the in/out range (see set_in_out).\"},"
     "\"reframe_x\":{\"type\":\"number\",\"default\":0.5,\"description\":\"Crop centre from left (0) to right (1).\"},"
     "\"reframe_y\":{\"type\":\"number\",\"default\":0.5,\"description\":\"Crop centre from top (0) to bottom (1).\"},"
     "\"wait\":{\"type\":\"boolean\",\"default\":false,\"description\":\"Wait for the job to finish for up to about four minutes.\"}}}", TOOL_EXPORT},
    {"export_status", "Export status", "Shows queued, running and recently finished exports.",
     "{\"type\":\"object\",\"properties\":{}}", TOOL_EXPORT_STATUS},
    {"cancel_export", "Cancel export", "Requests cancellation of one waiting or running export by ID.",
     "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"string\"}},\"required\":[\"id\"]}", TOOL_EXPORT_CANCEL},
};

JsonObject *er_mcp_object(JsonNode *node)
{
    return node && JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : NULL;
}

static JsonNode *take_object(JsonObject *object)
{
    JsonNode *node = json_node_new(JSON_NODE_OBJECT);
    json_node_take_object(node, object);
    return node;
}

static JsonNode *take_array(JsonArray *array)
{
    JsonNode *node = json_node_new(JSON_NODE_ARRAY);
    json_node_take_array(node, array);
    return node;
}

const char *er_mcp_string(JsonObject *object, const char *key)
{
    JsonNode *node = object ? json_object_get_member(object, key) : NULL;
    return node && json_node_get_value_type(node) == G_TYPE_STRING ? json_node_get_string(node) : NULL;
}

static gboolean numeric(JsonNode *node)
{
    return node && (json_node_get_value_type(node) == G_TYPE_DOUBLE ||
                    json_node_get_value_type(node) == G_TYPE_INT64);
}

static double number(JsonObject *object, const char *key, double fallback)
{
    JsonNode *node = object ? json_object_get_member(object, key) : NULL;
    return numeric(node) ? json_node_get_double(node) : fallback;
}

static gboolean boolean(JsonObject *object, const char *key, gboolean fallback)
{
    JsonNode *node = object ? json_object_get_member(object, key) : NULL;
    return node && json_node_get_value_type(node) == G_TYPE_BOOLEAN ? json_node_get_boolean(node) : fallback;
}

static void time_number(JsonObject *object, const char *key, double value)
{
    json_object_set_double_member(object, key, round(value * 1000) / 1000);
}

static JsonObject *envelope(JsonNode *id)
{
    JsonObject *object = json_object_new();
    json_object_set_string_member(object, "jsonrpc", "2.0");
    json_object_set_member(object, "id", id ? json_node_copy(id) : json_node_new(JSON_NODE_NULL));
    return object;
}

JsonNode *er_mcp_error(JsonNode *id, int code, const char *message)
{
    JsonObject *response = envelope(id);
    JsonObject *error = json_object_new();
    json_object_set_int_member(error, "code", code);
    json_object_set_string_member(error, "message", message);
    json_object_set_object_member(response, "error", error);
    return take_object(response);
}

static JsonNode *success(JsonNode *id, JsonObject *result)
{
    JsonObject *object = envelope(id);
    json_object_set_object_member(object, "result", result);
    return take_object(object);
}

char *er_mcp_json(JsonNode *node, gsize *length)
{
    g_autoptr(JsonGenerator) generator = json_generator_new();
    json_generator_set_root(generator, node);
    return json_generator_to_data(generator, length);
}

gboolean er_mcp_valid_id(JsonNode *node)
{
    return !node || JSON_NODE_HOLDS_NULL(node) || numeric(node) ||
           json_node_get_value_type(node) == G_TYPE_STRING;
}

const char *er_mcp_negotiate(const char *requested)
{
    for (guint i = 0; i < G_N_ELEMENTS(versions); i++)
        if (g_strcmp0(requested, versions[i]) == 0)
            return versions[i];
    return versions[0];
}

static JsonObject *text_result(const char *text)
{
    JsonObject *result = json_object_new();
    JsonObject *content = json_object_new();
    JsonArray *items = json_array_new();
    json_object_set_string_member(content, "type", "text");
    json_object_set_string_member(content, "text", text);
    json_array_add_object_element(items, content);
    json_object_set_array_member(result, "content", items);
    return result;
}

static JsonObject *tool_failure(const char *message)
{
    JsonObject *result = text_result(message);
    json_object_set_boolean_member(result, "isError", TRUE);
    return result;
}

static JsonObject *tool_result_limited(JsonNode *data, gsize limit)
{
    g_autoptr(JsonNode) value = data;
    gsize size;
    g_autofree char *text = er_mcp_json(value, &size);
    if (limit && size > limit)
        return tool_failure("The media result is too large for the MCP connection.");
    JsonObject *result = text_result(text);
    if (JSON_NODE_HOLDS_OBJECT(value))
        json_object_set_member(result, "structuredContent", json_node_copy(value));
    return result;
}

static JsonObject *tool_result(JsonNode *data)
{
    return tool_result_limited(data, 0);
}

static JsonObject *parse_schema(const McpTool *tool)
{
    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, tool->schema, -1, NULL))
        g_error("Invalid MCP tool schema for %s", tool->name);
    return json_object_ref(json_node_get_object(json_parser_get_root(parser)));
}

static gboolean tool_available(const McpTool *tool, const ErMcpActions *actions, gboolean writable,
                               guint offline_features)
{
    if (actions && actions->draft_only) {
        switch (tool->kind) {
        case TOOL_READ:
        case TOOL_FRAME:
        case TOOL_LOOK_AT_MEDIA:
        case TOOL_SEARCH_MEDIA:
        case TOOL_ANALYZE_MEDIA:
            break;
        case TOOL_EDIT:
            if (g_str_equal(tool->name, "note_media"))
                return FALSE;
            break;
        case TOOL_EDITOR_COMMAND:
            if (!g_str_equal(tool->name, "history"))
                return FALSE;
            break;
        default:
            return FALSE;
        }
    }
    switch (tool->kind) {
    case TOOL_READ: return TRUE;
    case TOOL_EDIT: return writable;
    case TOOL_EDITOR_COMMAND:
        return actions ? actions->editor_command != NULL : (offline_features & ER_MCP_FEATURE_EDITOR_COMMAND) != 0;
    case TOOL_EXPORT: return actions ? actions->export_start && actions->export_jobs
                                     : (offline_features & ER_MCP_FEATURE_EXPORT) != 0;
    case TOOL_EXPORT_STATUS: return actions ? actions->export_jobs != NULL
                                            : (offline_features & ER_MCP_FEATURE_EXPORT) != 0;
    case TOOL_EXPORT_CANCEL: return actions ? actions->export_cancel != NULL
                                            : (offline_features & ER_MCP_FEATURE_EXPORT) != 0;
    case TOOL_FRAME:
    case TOOL_LOOK_AT_MEDIA:
        return actions ? actions->image_start && actions->image_poll && actions->image_free
                       : (offline_features & ER_MCP_FEATURE_IMAGERY) != 0;
    case TOOL_GET_TRANSCRIPT:
        return actions ? actions->transcript_start && actions->transcript_poll && actions->transcript_free
                       : (offline_features & ER_MCP_FEATURE_TRANSCRIPT) != 0;
    case TOOL_SEARCH_MEDIA:
        return actions ? actions->search_media && actions->transcript_poll && actions->transcript_free
                       : (offline_features & ER_MCP_FEATURE_TRANSCRIPT) != 0;
    case TOOL_IMPORT:
        return actions ? actions->import_start && actions->import_poll && actions->import_free
                       : (offline_features & ER_MCP_FEATURE_IMPORT) != 0;
    case TOOL_DOWNLOAD:
        return actions ? actions->download_start && actions->download_poll && actions->download_free
                       : (offline_features & ER_MCP_FEATURE_DOWNLOAD) != 0;
    case TOOL_CAPTIONS:
        return actions ? actions->captions_start && actions->captions_poll && actions->captions_free
                       : (offline_features & ER_MCP_FEATURE_CAPTIONS) != 0;
    case TOOL_ANALYZE_MEDIA:
        return actions ? actions->analysis_start && actions->analysis_poll && actions->analysis_free
                       : (offline_features & ER_MCP_FEATURE_ANALYSIS) != 0;
    case TOOL_AUTO_EDIT:
        return writable && (actions ? actions->auto_edit_start && actions->auto_edit_poll && actions->auto_edit_free
                                    : (offline_features & ER_MCP_FEATURE_AUTO_EDIT) != 0);
    }
    return FALSE;
}

static JsonArray *tool_list(const ErMcpActions *actions, gboolean writable, guint offline_features)
{
    JsonArray *list = json_array_new();
    for (guint i = 0; i < G_N_ELEMENTS(tools); i++) {
        const McpTool *tool = &tools[i];
        if (!tool_available(tool, actions, writable, offline_features))
            continue;
        JsonObject *item = json_object_new();
        JsonObject *annotations = json_object_new();
        json_object_set_string_member(item, "name", tool->name);
        json_object_set_string_member(item, "title", tool->title);
        json_object_set_string_member(item, "description", tool->description);
        json_object_set_object_member(item, "inputSchema", parse_schema(tool));
        json_object_set_boolean_member(annotations, "readOnlyHint", tool->kind != TOOL_EDIT &&
                                       tool->kind != TOOL_EDITOR_COMMAND && tool->kind != TOOL_EXPORT &&
                                        tool->kind != TOOL_EXPORT_CANCEL && tool->kind != TOOL_IMPORT &&
                                        tool->kind != TOOL_AUTO_EDIT &&
                                       tool->kind != TOOL_DOWNLOAD && tool->kind != TOOL_CAPTIONS);
        json_object_set_boolean_member(annotations, "destructiveHint", FALSE);
        json_object_set_boolean_member(annotations, "openWorldHint", FALSE);
        json_object_set_object_member(item, "annotations", annotations);
        json_array_add_object_element(list, item);
    }
    return list;
}

static gboolean same_id(const char *a, const char *b)
{
    return a && b && g_ascii_strcasecmp(a, b) == 0;
}

static char *track_label(const ErProject *project, const ErTrack *track)
{
    if (!track)
        return g_strdup("?");
    GPtrArray *tracks = track->kind == ER_VIDEO ? project->video_tracks : project->audio_tracks;
    guint index;
    return g_ptr_array_find(tracks, track, &index) ? g_strdup_printf("%c%u", track->kind == ER_VIDEO ? 'V' : 'A', index + 1)
                                                  : g_strdup("?");
}

static JsonObject *track_json(const ErProject *project, const ErTrack *track)
{
    JsonObject *value = json_object_new();
    g_autofree char *label = track_label(project, track);
    json_object_set_string_member(value, "name", label);
    json_object_set_string_member(value, "kind", track->kind == ER_VIDEO ? "video" : "audio");
    json_object_set_boolean_member(value, "locked", track->locked);
    if (track->kind == ER_VIDEO) {
        json_object_set_boolean_member(value, "hidden", track->hidden);
    } else {
        json_object_set_boolean_member(value, "muted", track->muted);
        json_object_set_boolean_member(value, "solo", track->solo);
        time_number(value, "gain_db", track->gain_db);
    }
    return value;
}

static void put_color(JsonObject *value, const char *key, ErColor color)
{
    g_autofree char *hex = g_strdup_printf("#%02X%02X%02X", (guint)round(color.r * 255),
                                          (guint)round(color.g * 255), (guint)round(color.b * 255));
    json_object_set_string_member(value, key, hex);
}

static JsonArray *motion_times(double start, double end)
{
    JsonArray *times = json_array_new();
    json_array_add_double_element(times, round(start * 1000) / 1000);
    json_array_add_double_element(times, round(end * 1000) / 1000);
    return times;
}

static void put_motion(JsonObject *value, const char *key, const ErTransformMotion *motion, gboolean zoom)
{
    if (motion->mode == ER_MOTION_NONE)
        return;
    JsonObject *state = json_object_new();
    const char *mode = motion->mode == ER_MOTION_IN ? "in" : motion->mode == ER_MOTION_OUT ? "out" : "in_out";
    json_object_set_string_member(state, "mode", mode);
    json_object_set_boolean_member(state, "smooth", motion->smooth);
    if (!zoom || motion->from != 1)
        time_number(state, "from", motion->from);
    if (motion->mode != ER_MOTION_OUT)
        json_object_set_array_member(state, "in", motion_times(motion->p1, motion->p2));
    if (motion->mode != ER_MOTION_IN)
        json_object_set_array_member(state, "out", motion_times(motion->p3, motion->p4));
    json_object_set_object_member(value, key, state);
}

static JsonObject *grade_json(const ErColorGrade *grade)
{
    JsonObject *value = json_object_new();
    if (grade->look) {
        g_autofree char *label = g_path_get_basename(grade->look);
        const gsize size = strlen(label);
        if (size > 5 && g_ascii_strcasecmp(label + size - 5, ".cube") == 0)
            label[size - 5] = '\0';
        json_object_set_string_member(value, "look", label);
        if (!g_str_equal(label, grade->look))
            json_object_set_string_member(value, "look_file", grade->look);
    }
    if (grade->look_intensity != 1)
        json_object_set_double_member(value, "look_intensity", grade->look_intensity);
    if (grade->off)
        json_object_set_boolean_member(value, "enabled", FALSE);
    const char *const keys[] = {"exposure", "contrast", "saturation", "temperature", "tint",
                                "shadows_level", "midtones_level", "highlights_level"};
    const double values[] = {grade->exposure, grade->contrast, grade->saturation, grade->temperature, grade->tint,
                             grade->levels[0], grade->levels[1], grade->levels[2]};
    for (guint i = 0; i < G_N_ELEMENTS(keys); i++)
        if (values[i] != 0)
            time_number(value, keys[i], values[i]);
    return value;
}

static JsonObject *clip_json(const ErProject *project, const ErClip *clip)
{
    JsonObject *value = json_object_new();
    const ErTrack *track = er_project_track(project, clip->track_id);
    const ErAsset *asset = er_project_asset(project, clip->asset_id);
    gboolean audio = track && track->kind == ER_AUDIO;
    const char *kind = clip->kind == ER_CLIP_TEXT ? "text" : clip->kind == ER_CLIP_SOLID ? "solid" :
                       audio ? "audio" : asset ? asset_kinds[asset->kind] : "video";
    const char *name = clip->kind == ER_CLIP_TEXT ? clip->text.string :
                       clip->kind == ER_CLIP_SOLID ? "Solid" : asset ? asset->name : "";
    g_autofree char *label = track_label(project, track);
    json_object_set_string_member(value, "id", clip->id);
    json_object_set_string_member(value, "name", name);
    json_object_set_string_member(value, "kind", kind);
    json_object_set_string_member(value, "track", label);
    time_number(value, "start", clip->start);
    time_number(value, "duration", clip->duration);
    time_number(value, "end", clip->start + clip->duration);
    if (asset) {
        json_object_set_string_member(value, "asset_id", asset->id);
        if (asset->kind != ER_MEDIA_IMAGE)
            time_number(value, "source_start", clip->source_start);
    }
    if (clip->kind == ER_CLIP_TEXT) {
        json_object_set_string_member(value, "text", clip->text.string);
        JsonObject *style = json_object_new();
        const char *font = clip->text.font_name;
        json_object_set_string_member(style, "font", font && *font ? font : "System");
        time_number(style, "size", clip->text.size);
        json_object_set_boolean_member(style, "bold", clip->text.bold);
        put_color(style, "color", clip->text.color);
        time_number(style, "x", clip->text.x);
        time_number(style, "y", clip->text.y);
        json_object_set_object_member(value, "style", style);
    }
    if (clip->kind == ER_CLIP_SOLID)
        put_color(value, "color", clip->color);
    if (clip->speed != 1)
        json_object_set_double_member(value, "speed", clip->speed);
    if (clip->has_ramp) {
        const ErSpeedRamp *ramp = &clip->ramp;
        JsonObject *state = json_object_new();
        json_object_set_double_member(state, "from", ramp->in_to);
        json_object_set_double_member(state, "to", ramp->out_from);
        json_object_set_double_member(state, "ease_in", ramp->in_to - ramp->in_from);
        json_object_set_double_member(state, "ease_out", ramp->out_to - ramp->out_from);
        json_object_set_double_member(state, "start_speed", ramp->start_speed);
        json_object_set_double_member(state, "end_speed", ramp->end_speed);
        json_object_set_object_member(value, "speed_ramp", state);
    }
    if (clip->freeze)
        json_object_set_boolean_member(value, "freeze_frame", TRUE);
    if (clip->reversed)
        json_object_set_boolean_member(value, "reversed", TRUE);
    if (audio || clip->gain_db != 0)
        time_number(value, "gain_db", clip->gain_db);
    if (clip->fade_in > 0)
        time_number(value, "fade_in", clip->fade_in);
    if (clip->fade_out > 0)
        time_number(value, "fade_out", clip->fade_out);
    if (clip->transition_in != ER_TRANSITION_NONE) {
        static const char *const kinds[] = {"none", "dissolve", "dipToBlack", "wipe"};
        JsonObject *state = json_object_new();
        json_object_set_string_member(state, "kind", kinds[clip->transition_in]);
        json_object_set_double_member(state, "duration", clip->transition_duration);
        json_object_set_object_member(value, "transition_in", state);
    }
    if (clip->linked_id) {
        for (guint i = 0; i < project->clips->len; i++) {
            const ErClip *other = project->clips->pdata[i];
            if (other != clip && same_id(other->linked_id, clip->linked_id)) {
                json_object_set_string_member(value, "linked_to", other->id);
                break;
            }
        }
    }
    if (clip->mask.present) {
        const ErClipMask *m = &clip->mask;
        JsonObject *effect = json_object_new();
        json_object_set_boolean_member(effect, "on", m->on);
        time_number(effect, "x", m->x);
        time_number(effect, "y", m->y);
        time_number(effect, "width", m->width);
        time_number(effect, "height", m->height);
        time_number(effect, "corners", m->corners);
        time_number(effect, "feather", m->feather);
        time_number(effect, "shadow", m->shadow);
        json_object_set_object_member(value, "mask", effect);
    }
    if (clip->has_transform) {
        const ErClipTransform *transform = &clip->transform;
        JsonObject *state = json_object_new();
        time_number(state, "scale", transform->scale);
        time_number(state, "x", transform->x);
        time_number(state, "y", transform->y);
        put_motion(state, "zoom", &transform->zoom, TRUE);
        put_motion(state, "x_move", &transform->x_move, FALSE);
        put_motion(state, "y_move", &transform->y_move, FALSE);
        json_object_set_object_member(value, "transform", state);
    }
    if (clip->hue_saturation.present) {
        JsonObject *effect = json_object_new(), *ranges = json_object_new();
        json_object_set_boolean_member(effect, "on", clip->hue_saturation.on);
        for (guint i = 0; i < ER_HUE_RANGE_COUNT; i++) {
            const ErHueShift *shift = &clip->hue_saturation.shifts[i];
            if (!shift->present || (shift->hue == 0 && shift->saturation == 0 && shift->lightness == 0))
                continue;
            JsonObject *item = json_object_new();
            json_object_set_double_member(item, "hue", shift->hue);
            json_object_set_double_member(item, "saturation", shift->saturation);
            json_object_set_double_member(item, "lightness", shift->lightness);
            json_object_set_object_member(ranges, hue_ranges[i], item);
        }
        json_object_set_object_member(effect, "ranges", ranges);
        json_object_set_object_member(value, "hue_saturation", effect);
    }
    if (clip->levels.present) {
        const ErLevelsAdjust *lv = &clip->levels;
        JsonObject *effect = json_object_new();
        json_object_set_boolean_member(effect, "on", lv->on);
        json_object_set_double_member(effect, "black", lv->black);
        json_object_set_double_member(effect, "white", lv->white);
        const double midpoint = lv->black + (lv->white - lv->black) * pow(0.5, lv->gamma);
        json_object_set_double_member(effect, "midtones", round(midpoint * 10) / 10);
        json_object_set_object_member(value, "levels", effect);
    }
    if (clip->chroma_key.present) {
        const ErChromaKey *k = &clip->chroma_key;
        JsonObject *effect = json_object_new();
        json_object_set_boolean_member(effect, "on", k->on);
        json_object_set_string_member(effect, "screen", k->blue ? "blue" : "green");
        time_number(effect, "threshold", k->threshold);
        time_number(effect, "feather", k->feather);
        json_object_set_object_member(value, "green_screen", effect);
    }
    if (clip->drop_shadow.present) {
        const ErTextShadow *s = &clip->drop_shadow;
        JsonObject *effect = json_object_new();
        json_object_set_boolean_member(effect, "on", s->on);
        put_color(effect, "color", s->color);
        time_number(effect, "opacity", s->opacity);
        time_number(effect, "blur", s->blur);
        time_number(effect, "distance", s->distance);
        json_object_set_object_member(value, "drop_shadow", effect);
    }
    if (clip->grade)
        json_object_set_object_member(value, "grade", grade_json(clip->grade));
    return value;
}

static JsonObject *marker_json(const ErMarker *marker)
{
    JsonObject *object = json_object_new();
    json_object_set_string_member(object, "id", marker->id);
    json_object_set_string_member(object, "name", marker->name);
    json_object_set_string_member(object, "color", tints[marker->tint]);
    time_number(object, "time", marker->time);
    return object;
}

static JsonNode *range_json(const ErProject *project)
{
    double start, end;
    if (!er_project_range(project, &start, &end))
        return json_node_new(JSON_NODE_NULL);
    JsonObject *range = json_object_new();
    time_number(range, "in", start);
    time_number(range, "out", end);
    return take_object(range);
}

static JsonNode *captions_json(const ErProject *project)
{
    ErCaptionStyle style;
    if (!er_project_get_caption_style(project, &style))
        return json_node_new(JSON_NODE_NULL);
    JsonObject *captions = json_object_new();
    JsonArray *clips = json_array_new();
    json_object_set_boolean_member(captions, "hidden", style.hidden);
    json_object_set_double_member(captions, "size", style.size);
    json_object_set_double_member(captions, "position", style.y);
    json_object_set_boolean_member(captions, "highlight", style.highlight);
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        const ErTrack *track = er_project_track(project, clip->track_id);
        if (track && track->kind == ER_AUDIO && clip->captioned && !clip->reversed &&
            !clip->freeze && clip->kind == ER_CLIP_MEDIA)
            json_array_add_string_element(clips, clip->id);
    }
    json_object_set_array_member(captions, "clip_ids", clips);
    /* The phrases as they show on the timeline, like Swift's captionsJSON. */
    g_autoptr(GPtrArray) layout = er_project_caption_layout(project);
    json_object_set_int_member(captions, "count", layout->len);
    JsonArray *blocks = json_array_new();
    for (guint i = 0; i < MIN(layout->len, 60); i++) {
        const ErTimelineCaption *caption = layout->pdata[i];
        JsonObject *block = json_object_new();
        time_number(block, "start", caption->start);
        time_number(block, "end", caption->end);
        json_object_set_string_member(block, "text", caption->text);
        json_array_add_object_element(blocks, block);
    }
    json_object_set_array_member(captions, "captions", blocks);
    return take_object(captions);
}

/* The full captions track for the set_captions reply; a NULL node when the track is off. */
JsonNode *er_mcp_captions_json(const ErProject *project)
{
    return captions_json(project);
}

static JsonObject *sequence_json(const ErProject *project)
{
    JsonObject *sequence = json_object_new();
    json_object_set_int_member(sequence, "width", project->width);
    json_object_set_int_member(sequence, "height", project->height);
    json_object_set_double_member(sequence, "fps", project->fps);
    json_object_set_boolean_member(sequence, "hdr", project->hdr);
    return sequence;
}

JsonNode *er_mcp_project_json(const ErMcpState *state)
{
    const ErProject *project = state->project;
    JsonObject *value = json_object_new();
    JsonObject *sequence = sequence_json(project);
    JsonArray *tracks = json_array_new();
    JsonArray *clips = json_array_new();
    JsonArray *markers = json_array_new();
    json_object_set_string_member(value, "name", state->title ? state->title : "Untitled");
    time_number(sequence, "duration", er_project_duration(project));
    json_object_set_object_member(value, "sequence", sequence);
    time_number(value, "playhead", state->time);
    for (guint i = project->video_tracks->len; i > 0; i--)
        json_array_add_object_element(tracks, track_json(project, project->video_tracks->pdata[i - 1]));
    for (guint i = 0; i < project->audio_tracks->len; i++)
        json_array_add_object_element(tracks, track_json(project, project->audio_tracks->pdata[i]));
    for (guint i = 0; i < project->clips->len; i++)
        json_array_add_object_element(clips, clip_json(project, project->clips->pdata[i]));
    for (guint i = 0; i < project->markers->len; i++)
        json_array_add_object_element(markers, marker_json(project->markers->pdata[i]));
    json_object_set_array_member(value, "tracks", tracks);
    json_object_set_array_member(value, "clips", clips);
    json_object_set_array_member(value, "markers", markers);
    json_object_set_member(value, "in_out", range_json(project));
    json_object_set_member(value, "captions", captions_json(project));
    return take_object(value);
}

static JsonObject *asset_json(const ErProject *project, const ErAsset *asset)
{
    JsonObject *item = json_object_new();
    json_object_set_string_member(item, "id", asset->id);
    json_object_set_string_member(item, "name", asset->name);
    json_object_set_string_member(item, "path", asset->path);
    json_object_set_string_member(item, "kind", asset_kinds[asset->kind]);
    if (asset->kind != ER_MEDIA_IMAGE)
        time_number(item, "duration", asset->duration);
    if (asset->kind != ER_MEDIA_AUDIO) {
        json_object_set_int_member(item, "width", asset->width);
        json_object_set_int_member(item, "height", asset->height);
    }
    if (asset->kind == ER_MEDIA_VIDEO) {
        time_number(item, "fps", asset->fps);
        json_object_set_boolean_member(item, "has_audio", asset->has_audio);
    }
    const ErMediaFolder *root = er_project_linked_folder(project, asset->path);
    if (root) {
        g_autofree char *directory = g_path_get_dirname(asset->path);
        g_autofree char *name = g_path_get_basename(root->path);
        g_autoptr(GFile) base = g_file_new_for_path(root->path);
        g_autoptr(GFile) folder = g_file_new_for_path(directory);
        g_autofree char *relative = g_file_get_relative_path(base, folder);
        g_autofree char *label = relative ? g_strconcat(name, " / ", relative, NULL) : g_strdup(name);
        json_object_set_string_member(item, "folder", label);
    }
    char *notes = er_media_notes_load(asset->path);
    if (notes)
        json_object_set_string_member(item, "notes", notes);
    g_free(notes);
    return item;
}

JsonObject *er_mcp_asset_json(const ErProject *project, const ErAsset *asset)
{
    return asset_json(project, asset);
}

static JsonNode *library_json(const ErProject *project)
{
    JsonArray *library = json_array_new();
    for (guint i = 0; i < project->assets->len; i++)
        json_array_add_object_element(library, asset_json(project, project->assets->pdata[i]));
    return take_array(library);
}

static gboolean matches_schema(JsonObject *schema, JsonNode *node);

static gboolean valid_properties(JsonObject *schema, JsonObject *arguments)
{
    JsonNode *required_node = json_object_get_member(schema, "required");
    JsonArray *required = required_node ? json_node_get_array(required_node) : NULL;
    for (guint i = 0; required && i < json_array_get_length(required); i++)
        if (!arguments || !json_object_has_member(arguments, json_array_get_string_element(required, i)))
            return FALSE;
    if (!arguments)
        return TRUE;
    JsonObject *properties = er_mcp_object(json_object_get_member(schema, "properties"));
    JsonObjectIter iterator;
    const char *key;
    JsonNode *node;
    json_object_iter_init(&iterator, arguments);
    while (json_object_iter_next(&iterator, &key, &node)) {
        JsonObject *field = properties ? er_mcp_object(json_object_get_member(properties, key)) : NULL;
        if (field ? !matches_schema(field, node) : !boolean(schema, "additionalProperties", TRUE))
            return FALSE;
    }
    return TRUE;
}

static gboolean matches_schema(JsonObject *schema, JsonNode *node)
{
    JsonNode *constant = json_object_get_member(schema, "const");
    if (constant)
        return json_node_equal(constant, node);
    JsonNode *alternatives = json_object_get_member(schema, "anyOf");
    if (alternatives) {
        JsonArray *choices = json_node_get_array(alternatives);
        for (guint i = 0; i < json_array_get_length(choices); i++)
            if (matches_schema(json_array_get_object_element(choices, i), node))
                return TRUE;
        return FALSE;
    }
    const char *type = er_mcp_string(schema, "type");
    if (!type)
        return TRUE;
    if (g_str_equal(type, "number") || g_str_equal(type, "integer")) {
        const double value = numeric(node) ? json_node_get_double(node) : NAN;
        return isfinite(value) && (!g_str_equal(type, "integer") || value == trunc(value));
    }
    if (g_str_equal(type, "boolean"))
        return json_node_get_value_type(node) == G_TYPE_BOOLEAN;
    if (g_str_equal(type, "string"))
        return json_node_get_value_type(node) == G_TYPE_STRING;
    if (g_str_equal(type, "object"))
        return JSON_NODE_HOLDS_OBJECT(node);
    if (g_str_equal(type, "array")) {
        if (!JSON_NODE_HOLDS_ARRAY(node))
            return FALSE;
        JsonObject *items = er_mcp_object(json_object_get_member(schema, "items"));
        JsonArray *array = json_node_get_array(node);
        for (guint i = 0; items && i < json_array_get_length(array); i++)
            if (!matches_schema(items, json_array_get_element(array, i)))
                return FALSE;
    }
    return TRUE;
}

static gboolean valid_arguments(const McpTool *tool, JsonObject *arguments)
{
    g_autoptr(JsonObject) schema = parse_schema(tool);
    return valid_properties(schema, arguments);
}

static JsonArray *linked_clips(const ErProject *project, const char *id)
{
    JsonArray *clips = json_array_new();
    const ErClip *selected = er_project_clip(project, id);
    for (guint i = 0; selected && i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        const ErTrack *track = er_project_track(project, clip->track_id);
        if (track && !track->locked && (clip == selected || same_id(clip->linked_id, selected->linked_id)))
            json_array_add_object_element(clips, clip_json(project, clip));
    }
    return clips;
}

static gboolean tool_error(GError **error, const char *message)
{
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, message);
    return FALSE;
}

/* Nested effect fields are checked before any mutation, including false-as-remove. */
static gboolean effect_arg(JsonObject *args, const char *name, const char *numbers,
                            const char *string_key, JsonObject **object, gboolean *remove, GError **error)
{
    JsonNode *node = json_object_get_member(args, name);
    *object = er_mcp_object(node);
    *remove = node && json_node_get_value_type(node) == G_TYPE_BOOLEAN && !json_node_get_boolean(node);
    if (!node || *remove)
        return TRUE;
    if (!*object)
        return tool_error(error, "An effect must be an object, or false to remove it.");
    JsonObjectIter iter;
    const char *key;
    JsonNode *field;
    json_object_iter_init(&iter, *object);
    while (json_object_iter_next(&iter, &key, &field)) {
        if (g_str_equal(key, "remove") || g_str_equal(key, "on")) {
            if (json_node_get_value_type(field) != G_TYPE_BOOLEAN)
                return tool_error(error, "Effect on/remove must be booleans.");
        } else if (g_strcmp0(key, string_key) == 0) {
            if (json_node_get_value_type(field) != G_TYPE_STRING)
                return tool_error(error, "Effect range/screen must be strings.");
        } else {
            g_autofree char *token = g_strdup_printf("|%s|", key);
            if (!strstr(numbers, token) || !numeric(field) || !isfinite(json_node_get_double(field)))
                return tool_error(error, "Unknown effect field or a non-finite/non-numeric effect value.");
        }
    }
    *remove = boolean(*object, "remove", FALSE);
    return TRUE;
}

static JsonNode *edit_effects(ErProject *project, const ErClip *clip, JsonObject *args,
                              gboolean *changed, GError **error)
{
    if (json_object_has_member(args, "voice_isolation")) {
        tool_error(error, "Voice Isolation requires Apple's audio unit and is not supported on Windows. "
                          "No effects were changed; ordinary denoising is not an equivalent replacement.");
        return NULL;
    }
    const ErTrack *track = er_project_track(project, clip->track_id);
    if (track->kind == ER_AUDIO || clip->kind == ER_CLIP_TEXT) {
        tool_error(error, clip->kind == ER_CLIP_TEXT
            ? "Titles have their own outline and shadow: set_title_style."
            : "Sound takes voice_isolation; the other effects are for pictures.");
        return NULL;
    }
    static const char *const names[] = {"mask", "green_screen", "hue_saturation", "levels"};
    static const char *const numbers[] = {"|x|y|width|height|corners|feather|shadow|",
        "|threshold|feather|", "|hue|saturation|lightness|", "|black|white|midtones|"};
    static const char *const strings[] = {NULL, "screen", "range", NULL};
    JsonObject *effects[4] = {0};
    gboolean remove[4] = {0}, supplied = FALSE;
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        supplied |= json_object_has_member(args, names[i]);
        if (!effect_arg(args, names[i], numbers[i], strings[i], &effects[i], &remove[i], error))
            return NULL;
    }
    if (!supplied) {
        tool_error(error, "Give hue_saturation, levels, mask or green_screen.");
        return NULL;
    }
    ErClip next = *clip;
    JsonObject *o = effects[0];
    if (remove[0]) {
        next.mask = (ErClipMask){0};
    } else if (o) {
        ErClipMask *m = &next.mask;
        if (!m->present)
            *m = er_clip_mask_default();
        m->on = boolean(o, "on", TRUE);
        m->x = CLAMP(number(o, "x", m->x), -1, 2);
        m->y = CLAMP(number(o, "y", m->y), -1, 2);
        m->width = CLAMP(number(o, "width", m->width), 0.02, 2);
        m->height = CLAMP(number(o, "height", m->height), 0.02, 2);
        m->corners = CLAMP(number(o, "corners", m->corners), 0, 100);
        m->feather = CLAMP(number(o, "feather", m->feather), 0, 200);
        m->shadow = CLAMP(number(o, "shadow", m->shadow), 0, 100);
    }
    o = effects[1];
    if (remove[1]) {
        next.chroma_key = (ErChromaKey){0};
    } else if (o) {
        if (clip->kind == ER_CLIP_SOLID) {
            tool_error(error, "A solid has no screen to take out.");
            return NULL;
        }
        ErChromaKey *k = &next.chroma_key;
        if (!k->present)
            *k = er_chroma_key_default();
        k->on = boolean(o, "on", TRUE);
        if (er_mcp_string(o, "screen"))
            k->blue = g_str_equal(er_mcp_string(o, "screen"), "blue");
        k->threshold = CLAMP(number(o, "threshold", k->threshold), 0, 100);
        k->feather = CLAMP(number(o, "feather", k->feather), 0, 100);
    }
    o = effects[2];
    if (remove[2]) {
        next.hue_saturation = (ErHueSaturation){0};
    } else if (o) {
        if (clip->kind != ER_CLIP_MEDIA) {
            tool_error(error, "Hue/Saturation is for video and photos.");
            return NULL;
        }
        ErHueSaturation *hs = &next.hue_saturation;
        hs->present = TRUE;
        hs->on = boolean(o, "on", TRUE);
        guint range = ER_HUE_MASTER;
        const char *given = er_mcp_string(o, "range");
        for (guint i = 0; given && i < G_N_ELEMENTS(hue_ranges); i++)
            if (g_ascii_strcasecmp(given, hue_ranges[i]) == 0)
                range = i;
        ErHueShift *shift = &hs->shifts[range];
        shift->hue = CLAMP(number(o, "hue", shift->hue), -180, 180);
        shift->saturation = CLAMP(number(o, "saturation", shift->saturation), -100, 100);
        shift->lightness = CLAMP(number(o, "lightness", shift->lightness), -100, 100);
        shift->present = shift->hue != 0 || shift->saturation != 0 || shift->lightness != 0;
    }
    o = effects[3];
    if (remove[3]) {
        next.levels = (ErLevelsAdjust){0};
    } else if (o) {
        if (clip->kind != ER_CLIP_MEDIA) {
            tool_error(error, "Levels is for video and photos.");
            return NULL;
        }
        ErLevelsAdjust *lv = &next.levels;
        if (!lv->present)
            *lv = (ErLevelsAdjust){.present = TRUE, .on = TRUE, .white = 255, .gamma = 1};
        lv->on = boolean(o, "on", TRUE);
        lv->black = CLAMP(number(o, "black", lv->black), 0, 254);
        lv->white = CLAMP(number(o, "white", lv->white), 1, 255);
        if (lv->white < lv->black && json_object_has_member(o, "midtones")) {
            tool_error(error, "Levels midtones needs ordered black/white points; no effects were changed.");
            return NULL;
        }
        if (lv->white <= lv->black)
            lv->white = MIN(255, lv->black + 1);
        if (json_object_has_member(o, "midtones")) {
            const double gap = MIN(2, (lv->white - lv->black) / 4);
            const double midpoint = CLAMP(number(o, "midtones", 127.5), lv->black + gap, lv->white - gap);
            const double u = (midpoint - lv->black) / MAX(lv->white - lv->black, 1e-6);
            lv->gamma = fabs(midpoint - (lv->black + lv->white) / 2) <= 0.5 ? 1
                : CLAMP(log(u) / log(0.5), 0.01, 9.99);
        }
    }
    if (!er_clip_effects_valid(&next, track->kind)) {
        tool_error(error, "Invalid effect parameters; no effects were changed.");
        return NULL;
    }
    *changed = er_project_set_mask(project, clip->id, &next.mask, NULL);
    *changed |= er_project_set_chroma_key(project, clip->id, &next.chroma_key, NULL);
    if (clip->kind == ER_CLIP_MEDIA) {
        *changed |= er_project_set_hue_saturation(project, clip->id, &next.hue_saturation, NULL);
        *changed |= er_project_set_levels(project, clip->id, &next.levels, NULL);
    }
    JsonArray *result = json_array_new();
    json_array_add_object_element(result, clip_json(project, clip));
    return take_array(result);
}

static gboolean same_point(double first, double second)
{
    return first == second || (isnan(first) && isnan(second));
}

static gboolean timeline_point(const ErProject *project, double time)
{
    return time >= 0 && time <= (G_MAXINT32 - 2.0) / project->fps;
}

static const ErAsset *library_asset(const ErProject *project, const char *selector);

/* Swift colorArg: a six-digit hex color like #FF4A1C. 1 given, 0 absent, -1 invalid. */
static int color_arg(JsonObject *args, const char *key, ErColor *color, GError **error)
{
    const char *text = er_mcp_string(args, key);
    if (!text)
        return 0;
    const char *hex = *text == '#' ? text + 1 : text;
    if (strlen(hex) != 6) {
        tool_error(error, "Colors are hex, like #FF4A1C.");
        return -1;
    }
    guint64 value = 0;
    for (guint i = 0; i < 6; i++) {
        if (!g_ascii_isxdigit(hex[i])) {
            tool_error(error, "Colors are hex, like #FF4A1C.");
            return -1;
        }
        const int digit = g_ascii_xdigit_value(hex[i]);
        value = value * 16 + (guint64)digit;
    }
    *color = (ErColor){(value >> 16 & 255) / 255.0, (value >> 8 & 255) / 255.0, (value & 255) / 255.0, 1};
    return 1;
}

/* Swift freeTrack: the lane has no clip overlapping [start, start + length). */
static gboolean lane_busy(const ErProject *project, const ErTrack *track, double start, double length)
{
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (same_id(clip->track_id, track->id) &&
            clip->start < start + length - 1e-6 && clip->start + clip->duration > start + 1e-6)
            return TRUE;
    }
    return FALSE;
}

static char *clip_display_name(const ErProject *project, const ErClip *clip)
{
    const ErAsset *asset = er_project_asset(project, clip->asset_id);
    if (clip->kind == ER_CLIP_TEXT)
        return g_strdup(clip->text.string);
    if (clip->kind == ER_CLIP_SOLID)
        return g_strdup("Solid");
    return g_strdup(asset && asset->name ? asset->name : "");
}

/* Reads "in", "in_out", "out" or "off". 1 given, 0 absent, -1 invalid. */
static int motion_mode_arg(JsonObject *args, const char *key, const char *label,
                           ErTransformMode *mode, GError **error)
{
    const char *value = er_mcp_string(args, key);
    if (!value)
        return 0;
    if (g_strcmp0(value, "in") == 0)
        *mode = ER_MOTION_IN;
    else if (g_strcmp0(value, "in_out") == 0)
        *mode = ER_MOTION_IN_OUT;
    else if (g_strcmp0(value, "out") == 0)
        *mode = ER_MOTION_OUT;
    else if (g_strcmp0(value, "off") == 0)
        *mode = ER_MOTION_NONE;
    else {
        g_autofree char *message = g_strdup_printf("%s is in, in_out, out or off.", label);
        tool_error(error, message);
        return -1;
    }
    return 1;
}

/* Kept within a clip `length` long and in order, like Swift's ZoomMove.fit. */
static void fit_motion_points(ErTransformMotion *motion, double length)
{
    motion->p1 = CLAMP(motion->p1, 0, length);
    motion->p2 = CLAMP(motion->p2, motion->p1, length);
    motion->p3 = CLAMP(motion->p3, motion->p2, length);
    motion->p4 = CLAMP(motion->p4, motion->p3, length);
}

static double starter_span(const ErTransformMotion *motion)
{
    return motion->p2 - motion->p1 > 0 ? motion->p2 - motion->p1 : motion->p4 - motion->p3;
}

/* Swift's per-mode point layout: in, out, or in-and-out with an optional start. */
static void layout_motion(ErTransformMotion *motion, ErTransformMode mode, double start,
                          gboolean has_start, double span, double length)
{
    motion->mode = mode;
    switch (mode) {
    case ER_MOTION_IN:
        motion->p1 = has_start ? start : 0;
        motion->p2 = motion->p1 + span;
        motion->p3 = length;
        motion->p4 = length;
        break;
    case ER_MOTION_OUT:
        motion->p1 = 0;
        motion->p2 = 0;
        motion->p3 = has_start ? start : length - span;
        motion->p4 = motion->p3 + span;
        break;
    case ER_MOTION_IN_OUT:
        motion->p1 = has_start ? start : 0;
        motion->p2 = motion->p1 + span;
        motion->p3 = MAX(motion->p2, length - span);
        motion->p4 = length;
        break;
    default:
        break;
    }
    fit_motion_points(motion, length);
}

/* Swift parseAxisMove: explicit or implied mode, from/focus start, span and easing. */
static int parse_axis_move(JsonObject *args, const char *prefix, const char *focus_key,
                           ErTransformMotion *motion, double scale, double length, GError **error)
{
    g_autofree char *mode_key = g_strdup_printf("%s_move", prefix);
    g_autofree char *label = g_strdup_printf("%s_move", prefix);
    g_autofree char *from_key = g_strdup_printf("%s_from", prefix);
    g_autofree char *smooth_key = g_strdup_printf("%s_smooth", prefix);
    g_autofree char *seconds_key = g_strdup_printf("%s_seconds", prefix);
    g_autofree char *start_key = g_strdup_printf("%s_start", prefix);
    ErTransformMode mode = ER_MOTION_NONE;
    const int given = motion_mode_arg(args, mode_key, label, &mode, error);
    if (given < 0)
        return -1;
    const double focus = number(args, focus_key, NAN);
    double from_val = NAN;
    if (isfinite(focus))
        from_val = CLAMP(-(CLAMP(focus, 0, 1) - 0.5) * scale, -5, 5);
    else if (json_object_has_member(args, from_key))
        from_val = CLAMP(number(args, from_key, 0), -5, 5);
    const gboolean has_from = isfinite(from_val);
    const gboolean has_smooth = json_object_has_member(args, smooth_key);
    const gboolean has_seconds = json_object_has_member(args, seconds_key);
    const gboolean has_start = json_object_has_member(args, start_key);
    /* An explicit from with no existing move implies a full-clip "in" move. */
    const char *mode_text = given ? er_mcp_string(args, mode_key)
        : (has_from && motion->mode == ER_MOTION_NONE ? "in" : NULL);
    if (mode_text) {
        if (g_strcmp0(mode_text, "off") == 0) {
            motion->mode = ER_MOTION_NONE;
            return 1;
        }
        mode = g_strcmp0(mode_text, "in_out") == 0 ? ER_MOTION_IN_OUT
            : g_strcmp0(mode_text, "out") == 0 ? ER_MOTION_OUT : ER_MOTION_IN;
        const double from = has_from ? from_val : (motion->mode ? motion->from : 0);
        *motion = er_transform_starter(mode, from, length);
        const double default_span = !given && mode == ER_MOTION_IN ? length : starter_span(motion);
        const double span = has_seconds
            ? CLAMP(number(args, seconds_key, 0.05), 0.05, mode == ER_MOTION_IN_OUT ? length / 2 : length)
            : default_span;
        layout_motion(motion, mode, number(args, start_key, 0), has_start, span, length);
        motion->smooth = has_smooth ? boolean(args, smooth_key, TRUE) : TRUE;
        return 1;
    }
    if (motion->mode == ER_MOTION_NONE)
        return 1;
    if (has_from)
        motion->from = from_val;
    if (has_smooth)
        motion->smooth = boolean(args, smooth_key, TRUE);
    if (has_seconds || has_start) {
        const double span = has_seconds
            ? CLAMP(number(args, seconds_key, 0.05), 0.05,
                    motion->mode == ER_MOTION_IN_OUT ? length / 2 : length)
            : (motion->mode == ER_MOTION_OUT ? motion->p4 - motion->p3 : motion->p2 - motion->p1);
        layout_motion(motion, motion->mode, number(args, start_key, motion->p1), has_start,
                      span, length);
    }
    return 1;
}

/* Swift trackArg: an existing, unlocked "V1"/"A1" label of the requested kind. */
static const ErTrack *track_arg(const ErProject *project, const char *requested, ErTrackKind kind,
                                GError **error)
{
    g_autofree char *label = g_ascii_strup(requested ? requested : "", -1);
    g_strstrip(label);
    const char letter = kind == ER_VIDEO ? 'V' : 'A';
    char *end = NULL;
    const guint64 ordinal = label[0] == letter && g_ascii_isdigit(label[1])
        ? g_ascii_strtoull(label + 1, &end, 10) : 0;
    GPtrArray *tracks = kind == ER_VIDEO ? project->video_tracks : project->audio_tracks;
    if (label[0] != letter) {
        g_autofree char *message = g_strdup_printf("%s isn't a%s track (%c1, %c2…).", label,
                                                   kind == ER_VIDEO ? "video" : "n audio", letter, letter);
        tool_error(error, message);
        return NULL;
    }
    if (ordinal < 1 || ordinal > tracks->len || !end || *end) {
        g_autofree char *message = g_strdup_printf("There's no %s; there are %u. add_track adds one.",
                                                   label, tracks->len);
        tool_error(error, message);
        return NULL;
    }
    const ErTrack *track = tracks->pdata[ordinal - 1];
    if (track->locked) {
        g_autofree char *message = g_strdup_printf("%s is locked.", label);
        tool_error(error, message);
        return NULL;
    }
    return track;
}

static JsonNode *edit_sequence(ErProject *project, JsonObject *args, gboolean *changed, GError **error)
{
    const double width = number(args, "width", NAN);
    const double height = number(args, "height", NAN);
    const double fps = number(args, "fps", NAN);
    const gboolean hdr = boolean(args, "hdr", project->hdr);
    const gboolean has_width = isfinite(width), has_height = isfinite(height);
    if ((has_width && (width < 16 || width > 8192)) ||
        (has_height && (height < 16 || height > 8192))) {
        tool_error(error, "Width and height are 16–8192.");
        return NULL;
    }
    const gboolean has_size = has_width && has_height;
    if ((has_size || isfinite(fps) || hdr != project->hdr) &&
        !er_project_update_sequence(project, has_size ? (int)width : project->width,
                                    has_size ? (int)height : project->height,
                                    isfinite(fps) ? er_sequence_standard_fps(fps) : project->fps,
                                    hdr, changed, error))
        return NULL;
    return take_object(sequence_json(project));
}

static JsonNode *edit_track(ErProject *project, JsonObject *args, gboolean *changed, GError **error)
{
    const char *requested = er_mcp_string(args, "track");
    g_autofree char *label = g_ascii_strup(requested, -1);
    g_strstrip(label);
    GPtrArray *tracks = label[0] == 'V' ? project->video_tracks : project->audio_tracks;
    char *end = NULL;
    guint64 ordinal = (label[0] == 'V' || label[0] == 'A') && g_ascii_isdigit(label[1])
                      ? g_ascii_strtoull(label + 1, &end, 10) : 0;
    if (ordinal < 1 || ordinal > tracks->len || !end || *end) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "There's no %s.", requested);
        return NULL;
    }

    ErTrackUpdate update = {0};
    if (json_object_has_member(args, "hidden")) {
        update.fields |= ER_TRACK_UPDATE_HIDDEN;
        update.hidden = boolean(args, "hidden", FALSE);
    }
    if (json_object_has_member(args, "muted")) {
        update.fields |= ER_TRACK_UPDATE_MUTED;
        update.muted = boolean(args, "muted", FALSE);
    }
    if (json_object_has_member(args, "solo")) {
        update.fields |= ER_TRACK_UPDATE_SOLO;
        update.solo = boolean(args, "solo", FALSE);
    }
    if (json_object_has_member(args, "locked")) {
        update.fields |= ER_TRACK_UPDATE_LOCKED;
        update.locked = boolean(args, "locked", FALSE);
    }
    if (json_object_has_member(args, "gain_db")) {
        update.fields |= ER_TRACK_UPDATE_GAIN;
        update.gain_db = number(args, "gain_db", 0);
    }
    if (!update.fields) {
        tool_error(error, "Give hidden, muted, solo, locked or gain_db.");
        return NULL;
    }

    const ErTrack *track = tracks->pdata[ordinal - 1];
    if (!er_project_update_track(project, track->id, &update, changed, error))
        return NULL;
    JsonObject *result = json_object_new();
    json_object_set_string_member(result, "track", label);
    json_object_set_boolean_member(result, "hidden", track->hidden);
    json_object_set_boolean_member(result, "muted", track->muted);
    json_object_set_boolean_member(result, "solo", track->solo);
    json_object_set_boolean_member(result, "locked", track->locked);
    time_number(result, "gain_db", track->gain_db);
    return take_object(result);
}

static JsonNode *edit_project(const McpTool *tool, ErProject *project, const ErProject *before,
                              JsonObject *args, gboolean *changed, GError **error)
{
    const char *name = tool->name;
    if (g_str_equal(name, "set_sequence"))
        return edit_sequence(project, args, changed, error);
    if (g_str_equal(name, "set_track"))
        return edit_track(project, args, changed, error);
    if (g_str_equal(name, "add_track")) {
        const char *kind = er_mcp_string(args, "kind");
        if (g_strcmp0(kind, "video") != 0 && g_strcmp0(kind, "audio") != 0) {
            tool_error(error, "kind must be video or audio.");
            return NULL;
        }
        const ErTrack *track = er_project_add_track(project, g_str_equal(kind, "video") ? ER_VIDEO : ER_AUDIO, error);
        if (!track)
            return NULL;
        *changed = TRUE;
        return take_object(track_json(project, track));
    }
    if (g_str_equal(name, "set_in_out")) {
        if (boolean(args, "clear", FALSE)) {
            er_project_clear_range(project);
        } else {
            double in = number(args, "in", NAN), out = number(args, "out", NAN);
            if (isnan(in) && isnan(out)) {
                tool_error(error, "Give in and/or out, or clear: true.");
                return NULL;
            }
            if (!isnan(in))
                in = round(MAX(0, in) * project->fps) / project->fps;
            if (!isnan(out))
                out = round(MAX(0, out) * project->fps) / project->fps;
            if ((!isnan(in) && !timeline_point(project, in)) || (!isnan(out) && !timeline_point(project, out))) {
                tool_error(error, "The range is outside the available timeline.");
                return NULL;
            }
            if (out <= in) {
                tool_error(error, "out has to be after in.");
                return NULL;
            }
            if (!isnan(in))
                er_project_set_range_edge(project, TRUE, in);
            if (!isnan(out))
                er_project_set_range_edge(project, FALSE, out);
        }
        *changed = !same_point(project->in_point, before->in_point) || !same_point(project->out_point, before->out_point);
        return range_json(project);
    }
    if (g_str_equal(name, "set_marker")) {
        const char *id = er_mcp_string(args, "marker_id");
        const ErMarker *marker = id ? er_project_marker(project, id) : NULL;
        if (id && !marker) {
            tool_error(error, "No marker has that id.");
            return NULL;
        }
        double at = number(args, "time", marker ? marker->time : NAN);
        const char *text = er_mcp_string(args, "name");
        const char *color = er_mcp_string(args, "color");
        ErMarkerTint tint = marker ? marker->tint : ER_MARKER_YELLOW;
        if (color) {
            guint i = 0;
            while (i < G_N_ELEMENTS(tints) && !g_str_equal(color, tints[i]))
                i++;
            if (i == G_N_ELEMENTS(tints)) {
                tool_error(error, "Unknown marker color.");
                return NULL;
            }
            tint = (ErMarkerTint)i;
        }
        if (!timeline_point(project, at) || (text && !g_utf8_validate(text, -1, NULL))) {
            tool_error(error, "A valid marker time and UTF-8 name are required.");
            return NULL;
        }
        if (!marker)
            marker = er_project_add_marker(project, at);
        *changed = project->markers->len != before->markers->len;
        *changed |= er_project_update_marker(project, marker->id, at, text ? text : marker->name, tint);
        return take_object(marker_json(marker));
    }

    if (g_str_equal(name, "add_clip")) {
        const char *selector = er_mcp_string(args, "asset_id");
        const ErAsset *asset = library_asset(project, selector);
        if (!asset) {
            g_autofree char *message = g_strdup_printf("No library item with id %s. list_media has them.",
                                                       selector ? selector : "");
            tool_error(error, message);
            return NULL;
        }
        const gboolean audio_only = asset->kind == ER_MEDIA_AUDIO;
        const char *requested = er_mcp_string(args, "track");
        const ErTrack *track = track_arg(project, requested ? requested
                                          : audio_only ? "A1" : "V1",
                                         audio_only ? ER_AUDIO : ER_VIDEO, error);
        if (!track)
            return NULL;
        double start = number(args, "start", NAN);
        if (!isfinite(start)) {
            start = 0;
            for (guint i = 0; i < project->clips->len; i++) {
                const ErClip *clip = project->clips->pdata[i];
                if (same_id(clip->track_id, track->id))
                    start = MAX(start, clip->start + clip->duration);
            }
        }
        start = MAX(0, start);
        const double source = MAX(0, number(args, "source_start", 0));
        if (asset->kind != ER_MEDIA_IMAGE && source >= asset->duration - 0.05) {
            char seconds[64];
            g_ascii_formatd(seconds, sizeof(seconds), "%.3f", asset->duration);
            g_autofree char *message = g_strdup_printf("source_start is past the end of %s (%ss).",
                                                       asset->name ? asset->name : "this media", seconds);
            tool_error(error, message);
            return NULL;
        }
        const double rest = asset->kind == ER_MEDIA_IMAGE ? 5 : asset->duration - source;
        double length = number(args, "duration", NAN);
        if (!isfinite(length))
            length = rest;
        length = MIN(length, asset->kind == ER_MEDIA_IMAGE ? 3600 : rest);
        /* Swift snapsFrame: start and length land on the frame grid. */
        start = round(start * project->fps) / project->fps;
        length = MAX(round(length * project->fps) / project->fps, 1 / project->fps);
        /* A video's linked sound goes on the first audio lane free at that span. */
        const char *audio_track = NULL;
        if (track->kind == ER_VIDEO && asset->has_audio) {
            const ErTrack *free_lane = NULL, *first_audio = NULL;
            const double last = start + length;
            for (guint i = 0; i < project->audio_tracks->len; i++) {
                const ErTrack *candidate = project->audio_tracks->pdata[i];
                if (!first_audio)
                    first_audio = candidate;
                if (candidate->locked || free_lane)
                    continue;
                gboolean busy = FALSE;
                for (guint n = 0; n < project->clips->len && !busy; n++) {
                    const ErClip *clip = project->clips->pdata[n];
                    busy = same_id(clip->track_id, candidate->id) &&
                        clip->start < last - 1e-6 && clip->start + clip->duration > start + 1e-6;
                }
                if (!busy)
                    free_lane = candidate;
            }
            if (first_audio)
                audio_track = (free_lane ? free_lane : first_audio)->id;
        }
        const ErClip *placed = er_project_place_span(project, asset->id, track->id, audio_track, start,
                                                     asset->kind == ER_MEDIA_IMAGE ? 0 : source, length, error);
        if (!placed)
            return NULL;
        *changed = TRUE;
        JsonObject *result = json_object_new();
        JsonArray *added = json_array_new();
        const ErClip *partner = NULL;
        if (placed->linked_id)
            for (guint i = 0; i < project->clips->len && !partner; i++) {
                const ErClip *clip = project->clips->pdata[i];
                if (clip != placed && same_id(clip->linked_id, placed->linked_id))
                    partner = clip;
            }
        for (guint i = 0; i < (partner ? 2 : 1); i++) {
            const ErClip *clip = i ? partner : placed; /* The placed clip first, then its linked partner. */
            JsonObject *item = json_object_new();
            g_autofree char *label = track_label(project, er_project_track(project, clip->track_id));
            json_object_set_string_member(item, "id", clip->id);
            json_object_set_string_member(item, "track", label);
            time_number(item, "start", clip->start);
            time_number(item, "end", clip->start + clip->duration);
            json_array_add_object_element(added, item);
        }
        json_object_set_array_member(result, "added", added);
        return take_object(result);
    }

    /* Swift clipArg: an existing clip on an unlocked track. */
    const ErClip *edit_clip = er_mcp_string(args, "clip_id")
        ? er_project_clip(project, er_mcp_string(args, "clip_id")) : NULL;
    if (g_str_equal(name, "duplicate_clip") || g_str_equal(name, "detach_audio") ||
        g_str_equal(name, "reverse_clip") || g_str_equal(name, "freeze_frame") ||
        g_str_equal(name, "set_audio") || g_str_equal(name, "set_transition") ||
        g_str_equal(name, "set_title_style") || g_str_equal(name, "set_solid_color") ||
        g_str_equal(name, "set_speed_ramp") || g_str_equal(name, "set_transform") ||
        g_str_equal(name, "set_effects")) {
        if (!edit_clip) {
            g_autofree char *message = g_strdup_printf("No clip with id %s. get_project has them.",
                                                       er_mcp_string(args, "clip_id") ? er_mcp_string(args, "clip_id") : "");
            tool_error(error, message);
            return NULL;
        }
        if (er_project_track(project, edit_clip->track_id)->locked) {
            tool_error(error, "That clip is on a locked track.");
            return NULL;
        }
    }
    if (g_str_equal(name, "delete_clips")) {
        JsonNode *node = json_object_get_member(args, "clip_ids");
        JsonArray *ids = node && JSON_NODE_HOLDS_ARRAY(node) ? json_node_get_array(node) : NULL;
        const guint count = ids ? json_array_get_length(ids) : 0;
        if (!count) {
            tool_error(error, "Give the clip_ids to delete.");
            return NULL;
        }
        for (guint i = 0; i < count; i++) {
            JsonNode *item = json_array_get_element(ids, i);
            if (!item || json_node_get_value_type(item) != G_TYPE_STRING) {
                tool_error(error, "Each clip id must be a string.");
                return NULL;
            }
            if (!er_project_clip(project, json_node_get_string(item))) {
                g_autofree char *message = g_strdup_printf("No clip with id %s. get_project has them.",
                                                           json_node_get_string(item));
                tool_error(error, message);
                return NULL;
            }
        }
        /* Swift deletes the clips' whole unlocked link groups. */
        g_autoptr(GHashTable) gone = g_hash_table_new(NULL, NULL);
        for (guint i = 0; i < project->clips->len; i++) {
            const ErClip *clip = project->clips->pdata[i];
            gboolean requested = FALSE;
            for (guint n = 0; n < count && !requested; n++) {
                JsonNode *item = json_array_get_element(ids, n);
                requested = json_node_get_value_type(item) == G_TYPE_STRING &&
                    same_id(clip->id, json_node_get_string(item));
            }
            if (!requested)
                continue;
            for (guint n = 0; n < project->clips->len; n++) {
                const ErClip *part = project->clips->pdata[n];
                const ErTrack *track = er_project_track(project, part->track_id);
                if ((part == clip || same_id(part->linked_id, clip->linked_id)) && track && !track->locked)
                    g_hash_table_add(gone, (gpointer)part);
            }
        }
        const guint removed = g_hash_table_size(gone);
        if (!removed) {
            tool_error(error, "Nothing to delete (locked tracks?).");
            return NULL;
        }
        const gboolean ripple = boolean(args, "ripple", FALSE);
        g_autoptr(GHashTable) deleted_links = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
        for (guint i = 0; i < count; i++) {
            const char *id = json_node_get_string(json_array_get_element(ids, i));
            const ErClip *clip = er_project_clip(project, id);
            if (!clip)
                continue;
            g_autofree char *link = clip->linked_id ? g_ascii_strdown(clip->linked_id, -1) : NULL;
            if (link && g_hash_table_contains(deleted_links, link))
                continue;
            g_autoptr(GError) failure = NULL;
            if (ripple ? !er_project_ripple_delete(project, id, &failure)
                       : !er_project_remove(project, id, &failure)) {
                if (failure)
                    g_propagate_error(error, g_steal_pointer(&failure));
                else
                    tool_error(error, "The clip could not be deleted.");
                return NULL;
            }
            if (link)
                g_hash_table_add(deleted_links, g_steal_pointer(&link));
        }
        *changed = TRUE;
        JsonObject *result = json_object_new();
        json_object_set_int_member(result, "deleted", removed);
        return take_object(result);
    }
    if (g_str_equal(name, "duplicate_clip")) {
        const ErTrack *track = er_project_track(project, edit_clip->track_id);
        GPtrArray *lanes = track->kind == ER_AUDIO ? project->audio_tracks : project->video_tracks;
        guint index;
        g_ptr_array_find(lanes, track, &index);
        double group_end = edit_clip->start + edit_clip->duration;
        double group_start = edit_clip->start;
        for (guint i = 0; i < project->clips->len; i++) {
            const ErClip *part = project->clips->pdata[i];
            const ErTrack *lane = er_project_track(project, part->track_id);
            if (lane && !lane->locked && part != edit_clip &&
                same_id(part->linked_id, edit_clip->linked_id)) {
                group_end = MAX(group_end, part->start + part->duration);
                group_start = MIN(group_start, part->start);
            }
        }
        double at = number(args, "start", NAN);
        if (!isfinite(at))
            at = group_end;
        at = MAX(round(MAX(0, at) * project->fps) / project->fps, 0);
        if (!er_project_move_clip(project, edit_clip->id, index, at + edit_clip->start - group_start,
                                  TRUE, error))
            return NULL;
        *changed = TRUE;
        /* The requested clip's own lane first, then its linked partner. */
        const ErTrackKind lane = er_project_track(project, edit_clip->track_id)->kind;
        JsonArray *copies = json_array_new();
        for (guint pass = 0; pass < 2; pass++) {
            for (guint i = 0; i < project->clips->len; i++) {
                const ErClip *part = project->clips->pdata[i];
                const ErTrack *part_lane = er_project_track(project, part->track_id);
                if (er_project_clip(before, part->id))
                    continue;
                if ((pass == 0) != (part_lane && part_lane->kind == lane))
                    continue;
                json_array_add_object_element(copies, clip_json(project, part));
            }
        }
        return take_array(copies);
    }
    if (g_str_equal(name, "detach_audio")) {
        if (!edit_clip->linked_id) {
            tool_error(error, "That clip isn't linked to anything.");
            return NULL;
        }
        /* Answer with the clips as they read after the unlink. */
        g_autoptr(GPtrArray) ids = g_ptr_array_new_with_free_func(g_free);
        for (guint i = 0; i < project->clips->len; i++) {
            const ErClip *part = project->clips->pdata[i];
            if (part == edit_clip || same_id(part->linked_id, edit_clip->linked_id))
                g_ptr_array_add(ids, g_strdup(part->id));
        }
        er_project_detach_audio(project, edit_clip->id);
        *changed = TRUE;
        JsonArray *group = json_array_new();
        for (guint i = 0; i < ids->len; i++) {
            const ErClip *part = er_project_clip(project, g_ptr_array_index(ids, i));
            if (part)
                json_array_add_object_element(group, clip_json(project, part));
        }
        return take_array(group);
    }
    if (g_str_equal(name, "reverse_clip")) {
        const ErAsset *asset = edit_clip->kind == ER_CLIP_MEDIA
            ? er_project_asset(project, edit_clip->asset_id) : NULL;
        if (edit_clip->kind != ER_CLIP_MEDIA || !asset || asset->kind == ER_MEDIA_IMAGE) {
            tool_error(error, "Only video and sound from a file can be reversed.");
            return NULL;
        }
        g_autoptr(GError) failure = NULL;
        if (!er_project_reverse_clip(project, edit_clip->id, &failure) && failure) {
            g_propagate_error(error, g_steal_pointer(&failure));
            return NULL;
        }
        *changed = TRUE;
        return take_array(linked_clips(project, edit_clip->id));
    }
    if (g_str_equal(name, "freeze_frame")) {
        const ErAsset *asset = er_project_asset(project, edit_clip->asset_id);
        const ErTrack *track = er_project_track(project, edit_clip->track_id);
        if (edit_clip->freeze || track->kind != ER_VIDEO || !asset || asset->kind != ER_MEDIA_VIDEO) {
            tool_error(error, "Freeze frames are made from a video clip.");
            return NULL;
        }
        double at = number(args, "at", NAN);
        if (!isfinite(at))
            at = edit_clip->start + edit_clip->duration / 2;
        at = round(at * project->fps) / project->fps;
        if (at <= edit_clip->start || at >= edit_clip->start + edit_clip->duration) {
            char from[64], to[64];
            g_ascii_formatd(from, sizeof(from), "%.3f", edit_clip->start);
            g_ascii_formatd(to, sizeof(to), "%.3f", edit_clip->start + edit_clip->duration);
            g_autofree char *message = g_strdup_printf("at has to be inside the clip (%s…%s).", from, to);
            tool_error(error, message);
            return NULL;
        }
        const double hold = MAX(number(args, "seconds", 2), 1 / project->fps);
        g_autofree char *made = er_project_insert_freeze(project, edit_clip->id, at, hold, error);
        if (!made)
            return NULL;
        *changed = TRUE;
        JsonArray *array = json_array_new();
        const ErClip *frozen = er_project_clip(project, made);
        if (frozen)
            json_array_add_object_element(array, clip_json(project, frozen));
        return take_array(array);
    }
    if (g_str_equal(name, "set_audio")) {
        const double gain = number(args, "gain_db", NAN);
        const double fade_in = number(args, "fade_in", NAN);
        const double fade_out = number(args, "fade_out", NAN);
        if (!isfinite(gain) && !isfinite(fade_in) && !isfinite(fade_out)) {
            tool_error(error, "Give gain_db, fade_in or fade_out.");
            return NULL;
        }
        *changed = FALSE;
        if (isfinite(gain)) {
            const double clamped = CLAMP(gain, -60, 12);
            if (clamped != edit_clip->gain_db) {
                ((ErClip *)edit_clip)->gain_db = clamped;
                *changed = TRUE;
            }
        }
        const double in = isfinite(fade_in) ? MAX(0, MIN(fade_in, edit_clip->duration)) : edit_clip->fade_in;
        const double out = isfinite(fade_out) ? MAX(0, MIN(fade_out, edit_clip->duration)) : edit_clip->fade_out;
        if (in != edit_clip->fade_in || out != edit_clip->fade_out) {
            if (!er_project_set_fade(project, edit_clip->id, in, out, edit_clip->fade_in_curve,
                                     edit_clip->fade_out_curve, error))
                return NULL;
            *changed = TRUE;
        }
        JsonArray *array = json_array_new();
        json_array_add_object_element(array, clip_json(project, edit_clip));
        return take_array(array);
    }
    if (g_str_equal(name, "set_transition")) {
        const char *kind_name = er_mcp_string(args, "kind");
        ErTransitionKind kind = ER_TRANSITION_NONE;
        if (g_strcmp0(kind_name, "dissolve") == 0)
            kind = ER_TRANSITION_DISSOLVE;
        else if (g_strcmp0(kind_name, "dipToBlack") == 0)
            kind = ER_TRANSITION_DIP_TO_BLACK;
        else if (g_strcmp0(kind_name, "wipe") == 0)
            kind = ER_TRANSITION_WIPE;
        else if (g_strcmp0(kind_name, "none") != 0) {
            tool_error(error, "kind is dissolve, dipToBlack, wipe or none.");
            return NULL;
        }
        const ErTrack *track = er_project_track(project, edit_clip->track_id);
        if (kind != ER_TRANSITION_NONE) {
            if (track->kind != ER_VIDEO) {
                tool_error(error, "Transitions belong to video clips.");
                return NULL;
            }
            gboolean adjacent = FALSE;
            for (guint i = 0; i < project->clips->len && !adjacent; i++) {
                const ErClip *part = project->clips->pdata[i];
                adjacent = part != edit_clip && same_id(part->track_id, edit_clip->track_id) &&
                    fabs(part->start + part->duration - edit_clip->start) < 1e-3;
            }
            if (!adjacent) {
                tool_error(error, "Nothing ends where this clip starts on its track, so there's nothing to transition from.");
                return NULL;
            }
        }
        const double duration = MAX(number(args, "duration", 0.5), 0.04);
        g_autoptr(GError) failure = NULL;
        const gboolean applied = er_project_set_transition(project, edit_clip->id, kind,
                                                           kind ? duration : 0, &failure);
        if (!applied && failure) {
            g_propagate_error(error, g_steal_pointer(&failure));
            return NULL;
        }
        *changed = applied;
        JsonArray *array = json_array_new();
        json_array_add_object_element(array, clip_json(project, edit_clip));
        return take_array(array);
    }

    if (g_str_equal(name, "add_title")) {
        const char *words = er_mcp_string(args, "text");
        g_autofree char *trimmed = words ? g_strstrip(g_strdup(words)) : NULL;
        if (!trimmed || !*trimmed) {
            tool_error(error, "The title needs some text.");
            return NULL;
        }
        double start = round(MAX(0, number(args, "start", 0)) * project->fps) / project->fps;
        double length = MAX(round(MAX(0.2, number(args, "duration", 3)) * project->fps) / project->fps, 0.2);
        const char *track_id = NULL;
        const char *requested = er_mcp_string(args, "track");
        if (requested) {
            const ErTrack *track = track_arg(project, requested, ER_VIDEO, error);
            if (!track)
                return NULL;
            track_id = track->id;
        } else {
            /* Above the picture: the first video track (not V1) that's free there. */
            for (guint i = 1; i < project->video_tracks->len && !track_id; i++) {
                const ErTrack *candidate = project->video_tracks->pdata[i];
                if (!candidate->locked && !lane_busy(project, candidate, start, length))
                    track_id = candidate->id;
            }
            if (!track_id) {
                const ErTrack *track = er_project_add_track(project, ER_VIDEO, error);
                if (!track)
                    return NULL;
                track_id = track->id;
            }
        }
        const ErClip *clip = er_project_add_text(project, start, length, NULL, track_id, error);
        if (!clip)
            return NULL;
        ErTextStyle style = clip->text;
        style.string = trimmed; /* set_text_style copies the strings. */
        if (!er_project_set_text_style(project, clip->id, &style, error))
            return NULL;
        clip = er_project_clip(project, clip->id);
        *changed = TRUE;
        JsonObject *result = json_object_new();
        JsonObject *added = json_object_new();
        g_autofree char *label = track_label(project, er_project_track(project, clip->track_id));
        json_object_set_string_member(added, "id", clip->id);
        json_object_set_string_member(added, "track", label);
        time_number(added, "start", clip->start);
        time_number(added, "end", clip->start + clip->duration);
        json_object_set_object_member(result, "added", added);
        return take_object(result);
    }
    if (g_str_equal(name, "add_solid")) {
        ErColor color = {0, 0, 0, 1};
        const int parsed = color_arg(args, "color", &color, error);
        if (parsed < 0)
            return NULL;
        double start = round(MAX(0, number(args, "start", 0)) * project->fps) / project->fps;
        double length = round(MAX(MAX(1 / project->fps, number(args, "duration", 3)), 0.0)
                              * project->fps) / project->fps;
        length = MAX(length, 1 / project->fps);
        const char *track_id = NULL;
        const char *requested = er_mcp_string(args, "track");
        if (requested) {
            const ErTrack *track = track_arg(project, requested, ER_VIDEO, error);
            if (!track)
                return NULL;
            track_id = track->id;
        } else {
            for (guint i = 0; i < project->video_tracks->len && !track_id; i++) {
                const ErTrack *candidate = project->video_tracks->pdata[i];
                if (!candidate->locked && !lane_busy(project, candidate, start, length))
                    track_id = candidate->id;
            }
            if (!track_id) {
                const ErTrack *track = er_project_add_track(project, ER_VIDEO, error);
                if (!track)
                    return NULL;
                track_id = track->id;
            }
        }
        const ErClip *clip = er_project_add_solid(project, start, length, &color, track_id, error);
        if (!clip)
            return NULL;
        *changed = TRUE;
        JsonArray *added = json_array_new();
        json_array_add_object_element(added, clip_json(project, clip));
        return take_array(added);
    }
    if (g_str_equal(name, "set_title_style")) {
        if (edit_clip->kind != ER_CLIP_TEXT) {
            tool_error(error, "That clip isn't a title.");
            return NULL;
        }
        g_autoptr(GError) failure = NULL;
        ErTextStyle style = edit_clip->text;
        g_autofree char *words = NULL;
        const char *given = er_mcp_string(args, "text");
        if (given)
            words = g_strdup(given);
        g_autofree char *font = NULL;
        const char *requested_font = er_mcp_string(args, "font");
        if (requested_font) {
            g_autofree char *trimmed_font = g_strstrip(g_strdup(requested_font));
            font = g_strdup(!*trimmed_font || g_ascii_strcasecmp(trimmed_font, "system") == 0
                ? "" : trimmed_font);
        }
        ErColor color = {0};
        const int parsed_color = color_arg(args, "color", &color, &failure);
        if (parsed_color < 0) {
            g_propagate_error(error, g_steal_pointer(&failure));
            return NULL;
        }
        const double size = number(args, "size", NAN);
        const gboolean has_bold = args && json_object_has_member(args, "bold") &&
            json_node_get_value_type(json_object_get_member(args, "bold")) == G_TYPE_BOOLEAN;
        const double x = number(args, "x", NAN), y = number(args, "y", NAN);
        gboolean outline_set = json_object_has_member(args, "outline") ||
            json_object_has_member(args, "outline_color") || json_object_has_member(args, "outline_width");
        gboolean shadow_set = json_object_has_member(args, "shadow") ||
            json_object_has_member(args, "shadow_color") || json_object_has_member(args, "shadow_opacity") ||
            json_object_has_member(args, "shadow_blur") || json_object_has_member(args, "shadow_distance");
        ErColor outline_color = {0}, shadow_color = {0};
        int parsed_outline = 0, parsed_shadow = 0;
        if (json_object_has_member(args, "outline_color")) {
            parsed_outline = color_arg(args, "outline_color", &outline_color, &failure);
            if (parsed_outline < 0) {
                g_propagate_error(error, g_steal_pointer(&failure));
                return NULL;
            }
        }
        if (json_object_has_member(args, "shadow_color")) {
            parsed_shadow = color_arg(args, "shadow_color", &shadow_color, &failure);
            if (parsed_shadow < 0) {
                g_propagate_error(error, g_steal_pointer(&failure));
                return NULL;
            }
        }
        if (!words && !font && !parsed_color && !isfinite(size) && !has_bold && !isfinite(x) &&
            !isfinite(y) && !outline_set && !shadow_set) {
            tool_error(error, "Give at least one of text, font, size, bold, color, x, y, outline…, shadow….");
            return NULL;
        }
        if (words)
            style.string = words;
        if (font)
            style.font_name = font;
        if (parsed_color)
            style.color = color;
        if (isfinite(size))
            style.size = CLAMP(size, 12, 600);
        if (has_bold)
            style.bold = boolean(args, "bold", FALSE);
        if (isfinite(x))
            style.x = CLAMP(x, 0, 1);
        if (isfinite(y))
            style.y = CLAMP(y, 0, 1);
        if (outline_set) {
            if (!style.outline.present)
                style.outline = (ErTextOutline){TRUE, TRUE, {0, 0, 0, 1}, 6};
            style.outline.present = TRUE;
            style.outline.on = boolean(args, "outline", TRUE);
            if (parsed_outline)
                style.outline.color = outline_color;
            const double width = number(args, "outline_width", NAN);
            if (isfinite(width))
                style.outline.width = CLAMP(width, 1, 40);
        }
        if (shadow_set) {
            if (!style.shadow.present)
                style.shadow = (ErTextShadow){TRUE, TRUE, {0, 0, 0, 1}, 0.6, 14, 5};
            style.shadow.present = TRUE;
            style.shadow.on = boolean(args, "shadow", TRUE);
            if (parsed_shadow)
                style.shadow.color = shadow_color;
            const double opacity = number(args, "shadow_opacity", NAN);
            if (isfinite(opacity))
                style.shadow.opacity = CLAMP(opacity, 0, 1);
            const double blur = number(args, "shadow_blur", NAN);
            if (isfinite(blur))
                style.shadow.blur = CLAMP(blur, 0, 60);
            const double distance = number(args, "shadow_distance", NAN);
            if (isfinite(distance))
                style.shadow.distance = CLAMP(distance, 0, 60);
        }
        const gboolean applied = er_project_set_text_style(project, edit_clip->id, &style, &failure);
        if (!applied && failure) {
            g_propagate_error(error, g_steal_pointer(&failure));
            return NULL;
        }
        *changed = applied;
        JsonArray *array = json_array_new();
        json_array_add_object_element(array, clip_json(project, edit_clip));
        return take_array(array);
    }
    if (g_str_equal(name, "set_solid_color")) {
        if (edit_clip->kind != ER_CLIP_SOLID) {
            tool_error(error, "That clip isn't a solid.");
            return NULL;
        }
        ErColor color = {0};
        if (color_arg(args, "color", &color, error) <= 0) {
            if (!*error)
                tool_error(error, "color is needed, like #000000.");
            return NULL;
        }
        if (!er_project_set_solid_color(project, edit_clip->id, &color, error))
            return NULL;
        *changed = TRUE;
        JsonArray *array = json_array_new();
        json_array_add_object_element(array, clip_json(project, edit_clip));
        return take_array(array);
    }
    if (g_str_equal(name, "delete_markers")) {
        const gboolean all = boolean(args, "all", FALSE);
        JsonNode *node = json_object_get_member(args, "marker_ids");
        JsonArray *ids = node && JSON_NODE_HOLDS_ARRAY(node) ? json_node_get_array(node) : NULL;
        const guint count = ids ? json_array_get_length(ids) : 0;
        if (all ? project->markers->len == 0 : count == 0) {
            tool_error(error, "Give marker_ids, or all: true.");
            return NULL;
        }
        *changed = FALSE;
        if (all) {
            while (project->markers->len)
                *changed |= er_project_remove_marker(project,
                    ((const ErMarker *)project->markers->pdata[project->markers->len - 1])->id);
        } else {
            for (guint i = 0; i < count; i++) {
                JsonNode *item = json_array_get_element(ids, i);
                if (item && json_node_get_value_type(item) == G_TYPE_STRING)
                    *changed |= er_project_remove_marker(project, json_node_get_string(item));
            }
        }
        JsonObject *result = json_object_new();
        json_object_set_int_member(result, "markers_left", project->markers->len);
        return take_object(result);
    }

    if (g_str_equal(name, "set_grade")) {
        JsonNode *many = json_object_get_member(args, "clip_ids");
        JsonArray *ids = many && JSON_NODE_HOLDS_ARRAY(many) ? json_node_get_array(many) : NULL;
        const char *single = er_mcp_string(args, "clip_id");
        const guint count = ids ? json_array_get_length(ids) : (single ? 1 : 0);
        static const char *const knobs[] = {"look_intensity", "exposure", "contrast", "saturation",
            "temperature", "tint", "shadows_level", "midtones_level", "highlights_level", "enabled"};
        gboolean touched = json_object_has_member(args, "look");
        for (guint i = 0; i < G_N_ELEMENTS(knobs); i++)
            touched |= json_object_has_member(args, knobs[i]);
        if (!count || !touched) {
            tool_error(error, "Nothing to change: give clip_ids and at least one setting.");
            return NULL;
        }
        for (guint i = 0; i < count; i++) {
            const char *id = ids ? json_array_get_string_element(ids, i) : single;
            const ErClip *clip = id ? er_project_clip(project, id) : NULL;
            if (!id || !clip) {
                g_autofree char *message = g_strdup_printf("No clip with id %s.", id ? id : "");
                tool_error(error, message);
                return NULL;
            }
            const ErTrack *grade_lane = er_project_track(project, clip->track_id);
            if (grade_lane && grade_lane->kind == ER_AUDIO) {
                g_autofree char *name = clip_display_name(project, clip);
                g_autofree char *message = g_strdup_printf("%s is sound; it has no color.", name);
                tool_error(error, message);
                return NULL;
            }
            if (clip->kind != ER_CLIP_MEDIA) {
                g_autofree char *name = clip_display_name(project, clip);
                g_autofree char *message = g_strdup_printf(clip->kind == ER_CLIP_TEXT
                    ? "%s is a title: its color, outline and shadow are set with set_title_style, not graded."
                    : "%s is a solid: its color is set with set_solid_color, not graded.", name);
                tool_error(error, message);
                return NULL;
            }
        }
        /* The look resolves once and applies to every clip. */
        g_autofree char *look_value = NULL;
        gboolean look_clear = FALSE;
        g_autoptr(GError) failure = NULL;
        if (json_object_has_member(args, "look")) {
            const char *given = er_mcp_string(args, "look");
            if (given && g_ascii_strcasecmp(given, "none") == 0) {
                look_clear = TRUE;
            } else {
                gboolean builtin = FALSE;
                for (const char *const *names = er_color_grade_looks(); names && *names; names++)
                    builtin |= g_strcmp0(*names, given) == 0;
                if (builtin) {
                    look_value = g_strdup(given);
                } else {
                    g_autofree char *path =
                        given[0] == '~' && (given[1] == '\0' || given[1] == '/' || given[1] == '\\')
                        ? g_build_filename(g_get_home_dir(), given + 1, NULL) : g_strdup(given);
                    const gsize length = strlen(path);
                    if (length < 5 || g_ascii_strcasecmp(path + length - 5, ".cube") != 0) {
                        g_autofree char *message = g_strdup_printf(
                            "No look called %s. list_looks has the built-in ones.", given ? given : "");
                        tool_error(error, message);
                        return NULL;
                    }
                    if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
                        g_autofree char *message = g_strdup_printf("No file at %s.", path);
                        tool_error(error, message);
                        return NULL;
                    }
                    g_autoptr(ErGradeLut) lut = er_grade_lut_load(path, NULL);
                    if (!lut) {
                        g_autofree char *base = g_path_get_basename(path);
                        g_autofree char *message = g_strdup_printf(
                            "%s isn't a 3D .cube LUT Editroom can read (it needs a LUT_3D_SIZE line and "
                            "that many³ rows of three numbers).", base);
                        tool_error(error, message);
                        return NULL;
                    }
                    look_value = g_steal_pointer(&path);
                }
            }
        }
        gboolean applied_any = FALSE;
        for (guint i = 0; i < count; i++) {
            const char *id = ids ? json_array_get_string_element(ids, i) : single;
            const ErClip *clip = er_project_clip(project, id);
            if (!clip)
                continue;
            ErColorGrade grade = clip->grade ? *clip->grade : er_color_grade_default();
            g_autofree char *look = g_strdup(look_clear ? NULL : (look_value ? look_value : grade.look));
            grade.look = look;
            if (json_object_has_member(args, "look_intensity"))
                grade.look_intensity = CLAMP(number(args, "look_intensity", 1), 0, 1);
            if (json_object_has_member(args, "exposure"))
                grade.exposure = CLAMP(number(args, "exposure", 0), -2, 2);
            if (json_object_has_member(args, "contrast"))
                grade.contrast = CLAMP(number(args, "contrast", 0), -50, 50);
            if (json_object_has_member(args, "saturation"))
                grade.saturation = CLAMP(number(args, "saturation", 0), -100, 100);
            if (json_object_has_member(args, "temperature"))
                grade.temperature = CLAMP(number(args, "temperature", 0), -50, 50);
            if (json_object_has_member(args, "tint"))
                grade.tint = CLAMP(number(args, "tint", 0), -50, 50);
            if (json_object_has_member(args, "shadows_level"))
                grade.levels[0] = CLAMP(number(args, "shadows_level", 0), -100, 100);
            if (json_object_has_member(args, "midtones_level"))
                grade.levels[1] = CLAMP(number(args, "midtones_level", 0), -100, 100);
            if (json_object_has_member(args, "highlights_level"))
                grade.levels[2] = CLAMP(number(args, "highlights_level", 0), -100, 100);
            if (json_object_has_member(args, "enabled"))
                grade.off = !boolean(args, "enabled", TRUE);
            /* Swift keeps a fully neutral grade out of the clip. */
            const ErColorGrade neutral = er_color_grade_default();
            gboolean is_neutral = grade.look == NULL && grade.look_intensity == neutral.look_intensity &&
                grade.exposure == 0 && grade.contrast == 0 && grade.saturation == 0 &&
                grade.temperature == 0 && grade.tint == 0 && !grade.off;
            for (guint n = 0; is_neutral && n < 3; n++)
                is_neutral = grade.levels[n] == 0 && grade.wheels[n].x == 0 && grade.wheels[n].y == 0;
            const gboolean applied = er_project_set_grade(project, id, is_neutral ? NULL : &grade, &failure);
            if (!applied && failure) {
                g_propagate_error(error, g_steal_pointer(&failure));
                return NULL;
            }
            applied_any |= applied;
        }
        *changed = applied_any;
        JsonArray *graded = json_array_new();
        for (guint i = 0; i < count; i++) {
            const char *id = ids ? json_array_get_string_element(ids, i) : single;
            const ErClip *clip = er_project_clip(project, id);
            if (clip)
                json_array_add_object_element(graded, clip_json(project, clip));
        }
        return take_array(graded);
    }
    if (g_str_equal(name, "set_speed_ramp")) {
        const ErAsset *asset = edit_clip->kind == ER_CLIP_MEDIA
            ? er_project_asset(project, edit_clip->asset_id) : NULL;
        if (edit_clip->kind != ER_CLIP_MEDIA || !asset || asset->kind == ER_MEDIA_IMAGE) {
            tool_error(error, "Only video and sound clips have a speed.");
            return NULL;
        }
        g_autoptr(GError) failure = NULL;
        if (boolean(args, "remove", FALSE)) {
            const double speed = edit_clip->speed;
            const gboolean applied = er_project_set_ramp(project, edit_clip->id, speed, NULL,
                                                         speed, speed, &failure);
            if (!applied && failure) {
                g_propagate_error(error, g_steal_pointer(&failure));
                return NULL;
            }
            *changed = applied;
            return take_array(linked_clips(project, edit_clip->id));
        }
        const double speed = CLAMP(number(args, "speed", NAN), 0.05, 100);
        if (!isfinite(speed)) {
            tool_error(error, "speed is needed (or remove: true).");
            return NULL;
        }
        const double s0 = edit_clip->source_start;
        const double length = MAX(er_clip_source_length(edit_clip), 1e-6);
        const double s1 = s0 + length;
        const double ease = MAX(0.04, number(args, "ease", 0.4));
        const double around = CLAMP(number(args, "around", 1), 0.05, 100);
        double from = number(args, "from", NAN), to = number(args, "to", NAN);
        if (isfinite(from))
            from = MIN(MAX(from, s0), s1);
        if (isfinite(to))
            to = MIN(MAX(to, isfinite(from) ? from : s0), s1);
        if (!isfinite(from) && !isfinite(to)) {
            tool_error(error, "Give from and/or to (seconds in the file); for one speed throughout, use set_speed.");
            return NULL;
        }
        double points[4] = {0, 0, 1, 1};
        if (isfinite(from) && from > s0 + 1e-3) {
            points[0] = CLAMP((from - ease - s0) / length, 0, 1);
            points[1] = CLAMP((from - s0) / length, 0, 1);
        }
        if (isfinite(to) && to < s1 - 1e-3) {
            points[2] = CLAMP((to - s0) / length, 0, 1);
            points[3] = CLAMP((to + ease - s0) / length, 0, 1);
        }
        if (points[1] - points[0] < 0.001 && points[3] - points[2] < 0.001) {
            char start_text[64], end_text[64];
            g_ascii_formatd(start_text, sizeof(start_text), "%.2f", s0);
            g_ascii_formatd(end_text, sizeof(end_text), "%.2f", s1);
            g_autofree char *message = g_strdup_printf(
                "That ramp would sit outside the clip: from and to should be inside its part of the file "
                "(%s–%ss).", start_text, end_text);
            tool_error(error, message);
            return NULL;
        }
        const gboolean applied = er_project_set_ramp(project, edit_clip->id, speed, points,
                                                     around, around, &failure);
        if (!applied && failure) {
            g_propagate_error(error, g_steal_pointer(&failure));
            return NULL;
        }
        *changed = applied;
        return take_array(linked_clips(project, edit_clip->id));
    }

    if (g_str_equal(name, "note_media")) {
        const char *selector = er_mcp_string(args, "asset_id");
        const ErAsset *asset = library_asset(project, selector);
        if (!asset) {
            g_autofree char *message = g_strdup_printf("No library item with id %s. list_media has them.",
                                                       selector ? selector : "");
            tool_error(error, message);
            return NULL;
        }
        const char *notes = er_mcp_string(args, "notes");
        g_autofree char *trimmed = notes ? g_strstrip(g_strdup(notes)) : NULL;
        if (!trimmed || !*trimmed) {
            tool_error(error, "Give notes: what's in it, with times.");
            return NULL;
        }
        if (!er_media_notes_save(asset->path, trimmed, NULL, error))
            return NULL;
        *changed = FALSE;
        JsonObject *result = json_object_new();
        json_object_set_boolean_member(result, "saved", TRUE);
        g_autofree char *message = g_strdup_printf("Saved. list_media will show it with %s.",
                                                   asset->name ? asset->name : "this item");
        json_object_set_string_member(result, "note", message);
        return take_object(result);
    }
    if (g_str_equal(name, "set_effects"))
        return edit_effects(project, edit_clip, args, changed, error);
    if (g_str_equal(name, "set_transform")) {
        if (edit_clip->kind == ER_CLIP_TEXT) {
            tool_error(error, "Titles are placed with set_title_style.");
            return NULL;
        }
        const gboolean sound_only = edit_clip->kind == ER_CLIP_MEDIA
            ? er_project_track(project, edit_clip->track_id)->kind == ER_AUDIO
            : er_project_asset(project, edit_clip->asset_id)
                  && er_project_asset(project, edit_clip->asset_id)->kind == ER_MEDIA_AUDIO;
        if (sound_only) {
            tool_error(error, "Sound has no picture to move.");
            return NULL;
        }
        ErClipTransform tf = boolean(args, "reset", FALSE)
            ? er_clip_transform_default()
            : (edit_clip->has_transform ? edit_clip->transform : er_clip_transform_default());
        if (json_object_has_member(args, "scale"))
            tf.scale = CLAMP(number(args, "scale", 1), 0.05, 10);
        if (json_object_has_member(args, "x"))
            tf.x = CLAMP(number(args, "x", 0), -5, 5);
        if (json_object_has_member(args, "y"))
            tf.y = CLAMP(number(args, "y", 0), -5, 5);
        const double length = edit_clip->duration;
        ErTransformMode zoom_mode = ER_MOTION_NONE;
        const int zoom_given = motion_mode_arg(args, "zoom", "zoom", &zoom_mode, error);
        if (zoom_given < 0)
            return NULL;
        if (zoom_given) {
            if (zoom_mode == ER_MOTION_NONE) {
                tf.zoom.mode = ER_MOTION_NONE;
            } else {
                if (!json_object_has_member(args, "scale") && tf.scale <= 1.01)
                    tf.scale = 2;
                tf.zoom = er_transform_starter(zoom_mode, 1.0, length);
                const double span = json_object_has_member(args, "zoom_seconds")
                    ? CLAMP(number(args, "zoom_seconds", 0.05), 0.05,
                            zoom_mode == ER_MOTION_IN_OUT ? length / 2 : length)
                    : starter_span(&tf.zoom);
                layout_motion(&tf.zoom, zoom_mode, number(args, "zoom_start", 0),
                              json_object_has_member(args, "zoom_start"), span, length);
                tf.zoom.smooth = boolean(args, "zoom_smooth", TRUE);
                if (json_object_has_member(args, "zoom_from")) {
                    const double clamped = CLAMP(number(args, "zoom_from", 1), 0.05, 10);
                    tf.zoom.from = fabs(clamped - 1) < 1e-4 ? 1 : clamped;
                }
                fit_motion_points(&tf.zoom, length);
            }
        } else {
            if (tf.zoom.mode) {
                if (json_object_has_member(args, "zoom_smooth"))
                    tf.zoom.smooth = boolean(args, "zoom_smooth", TRUE);
                if (json_object_has_member(args, "zoom_from")) {
                    const double clamped = CLAMP(number(args, "zoom_from", 1), 0.05, 10);
                    tf.zoom.from = fabs(clamped - 1) < 1e-4 ? 1 : clamped;
                }
            }
        }
        /* A point to frame: the picture moves so that point sits centred. */
        if (json_object_has_member(args, "focus_x"))
            tf.x = CLAMP(-(CLAMP(number(args, "focus_x", 0.5), 0, 1) - 0.5) * tf.scale, -5, 5);
        if (json_object_has_member(args, "focus_y"))
            tf.y = CLAMP(-(CLAMP(number(args, "focus_y", 0.5), 0, 1) - 0.5) * tf.scale, -5, 5);
        if (parse_axis_move(args, "x", "from_focus_x", &tf.x_move, tf.scale, length, error) < 0)
            return NULL;
        if (parse_axis_move(args, "y", "from_focus_y", &tf.y_move, tf.scale, length, error) < 0)
            return NULL;
        /* Swift clampOffsets: keep the framed picture covering the frame when zoomed in. */
        if (tf.scale > 1.001) {
            const double margin = (tf.scale - 1) / 2;
            tf.x = CLAMP(tf.x, -margin, margin);
            tf.y = CLAMP(tf.y, -margin, margin);
            tf.x_move.from = CLAMP(tf.x_move.from, -margin, margin);
            tf.y_move.from = CLAMP(tf.y_move.from, -margin, margin);
        }
        const gboolean identity_tf = tf.scale == 1 && tf.x == 0 && tf.y == 0 &&
            tf.zoom.mode == ER_MOTION_NONE && tf.x_move.mode == ER_MOTION_NONE &&
            tf.y_move.mode == ER_MOTION_NONE;
        g_autoptr(GError) failure = NULL;
        const gboolean applied = er_project_set_transform(project, edit_clip->id,
            identity_tf ? NULL : &tf, &failure);
        if (!applied && failure) {
            g_propagate_error(error, g_steal_pointer(&failure));
            return NULL;
        }
        *changed = applied;
        JsonArray *array = json_array_new();
        json_array_add_object_element(array, clip_json(project, edit_clip));
        return take_array(array);
    }

    const char *id = er_mcp_string(args, "clip_id");
    const ErClip *clip = er_project_clip(project, id);
    if (!clip) {
        tool_error(error, "No clip has that id.");
        return NULL;
    }
    if (g_str_equal(name, "split_clip")) {
        double at = round(number(args, "at", NAN) * project->fps) / project->fps;
        if (!er_project_split(project, id, at, error))
            return NULL;
        JsonObject *result = json_object_new();
        JsonArray *right = json_array_new();
        for (guint i = 0; i < project->clips->len; i++) {
            const ErClip *piece = project->clips->pdata[i];
            if (!er_project_clip(before, piece->id))
                json_array_add_object_element(right, clip_json(project, piece));
        }
        json_object_set_array_member(result, "left", linked_clips(project, id));
        json_object_set_array_member(result, "right", right);
        *changed = TRUE;
        return take_object(result);
    }
    if (g_str_equal(name, "trim_clip")) {
        double start = number(args, "start", clip->start);
        double end = number(args, "end", clip->start + clip->duration);
        if (start != clip->start || end != clip->start + clip->duration) {
            if (!er_project_trim(project, id, start, end, error))
                return NULL;
            *changed = TRUE;
        }
    } else if (g_str_equal(name, "set_speed")) {
        double speed = number(args, "speed", NAN);
        if (speed != clip->speed) {
            if (!er_project_set_speed(project, id, speed, error))
                return NULL;
            *changed = TRUE;
        }
    } else if (g_str_equal(name, "move_clip")) {
        const ErTrack *track = er_project_track(project, clip->track_id);
        GPtrArray *tracks = track->kind == ER_VIDEO ? project->video_tracks : project->audio_tracks;
        guint source;
        g_ptr_array_find(tracks, track, &source);
        guint index = source;
        const char *target = er_mcp_string(args, "track");
        if (target) {
            char *end = NULL;
            guint64 ordinal = g_ascii_isdigit(target[0]) || !target[0] ? 0 : g_ascii_strtoull(target + 1, &end, 10);
            char letter = track->kind == ER_VIDEO ? 'V' : 'A';
            if (g_ascii_toupper(target[0]) != letter || !end || *end || ordinal < 1 || ordinal > tracks->len) {
                tool_error(error, "track must name an existing track of the same kind.");
                return NULL;
            }
            index = (guint)ordinal - 1;
        }
        double start = number(args, "start", NAN);
        if (!timeline_point(project, start)) {
            tool_error(error, "The requested start is outside the timeline.");
            return NULL;
        }
        if (index != source || start != clip->start) {
            if (!er_project_move_clip(project, id, index, start, FALSE, error))
                return NULL;
            *changed = TRUE;
        }
    }
    return take_array(linked_clips(project, id));
}

static int option(JsonObject *args, const char *key, const char *const *choices, guint count)
{
    const char *value = er_mcp_string(args, key);
    if (!value)
        return 0;
    for (guint i = 0; i < count; i++)
        if (g_str_equal(value, choices[i]))
            return (int)i;
    return -1;
}

static gboolean parse_export(JsonObject *args, ErMcpExportRequest *request, GError **error)
{
    static const char *const formats[] = {"video", "audio"};
    static const char *const shapes[] = {"original", "vertical", "square", "portrait"};
    static const char *const codecs[] = {"h264", "hevc"};
    static const char *const qualities[] = {"high", "web"};
    const int format = option(args, "format", formats, G_N_ELEMENTS(formats));
    const int shape = option(args, "shape", shapes, G_N_ELEMENTS(shapes));
    const int codec = option(args, "codec", codecs, G_N_ELEMENTS(codecs));
    const int quality = option(args, "quality", qualities, G_N_ELEMENTS(qualities));
    if (format < 0 || shape < 0 || codec < 0 || quality < 0) {
        tool_error(error, "Export format, shape, codec, or quality does not match its input schema.");
        return FALSE;
    }
    const double height = number(args, "height", 0);
    if (args && json_object_has_member(args, "height") && (height < 144 || height > 4320)) {
        tool_error(error, "height is 144…4320.");
        return FALSE;
    }
    const double loudness = number(args, "loudness", NAN);
    if (isfinite(loudness) && (loudness < -40 || loudness > -5)) {
        tool_error(error, "loudness is a LUFS target, -40…-5 (like -14).");
        return FALSE;
    }
    const gboolean include_audio = format == 1 || boolean(args, "include_audio", TRUE);
    *request = (ErMcpExportRequest){
        .options = {
            .format = format == 1 ? ER_EXPORT_WAV : codec == 1 ? ER_EXPORT_HEVC : ER_EXPORT_H264,
            .quality = quality == 1 ? ER_EXPORT_WEB : ER_EXPORT_HIGH,
            .include_audio = include_audio,
            .shape = (ErExportShape)shape,
            .height = (int)height,
            .has_reframe = TRUE,
            .center_x = CLAMP(number(args, "reframe_x", 0.5), 0, 1),
            .center_y = CLAMP(number(args, "reframe_y", 0.5), 0, 1),
            .normalize_loudness = include_audio && isfinite(loudness),
            .target_lufs = isfinite(loudness) ? loudness : 0,
        },
        .name = er_mcp_string(args, "name"),
        .range_only = boolean(args, "range_only", FALSE),
    };
    return TRUE;
}

static gboolean has_audio_clip(const ErProject *project)
{
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        const ErTrack *track = er_project_track(project, clip->track_id);
        if (track && track->kind == ER_AUDIO)
            return TRUE;
    }
    return FALSE;
}

static JsonObject *export_result(const ErMcpExportStarted *started, const char *status)
{
    JsonObject *data = json_object_new();
    g_autofree char *size = started->width > 0 && started->height > 0
        ? g_strdup_printf("%d×%d", started->width, started->height) : g_strdup("audio");
    json_object_set_string_member(data, "id", started->id);
    json_object_set_string_member(data, "file", started->file);
    json_object_set_string_member(data, "size", size);
    json_object_set_string_member(data, "status", status);
    return data;
}

void er_mcp_deferred_free(ErMcpDeferred *deferred)
{
    if (deferred) {
        if (deferred->job)
            deferred->free_job(deferred->job);
        g_free(deferred->asset_id);
        g_free(deferred->asset_name);
        g_free(deferred->started.id);
        g_free(deferred->started.file);
        g_clear_pointer(&deferred->id, json_node_unref);
        g_free(deferred);
    }
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC(ErMcpDeferred, er_mcp_deferred_free)

static const ErAsset *library_asset(const ErProject *project, const char *selector)
{
    for (guint i = 0; i < project->assets->len; i++) {
        const ErAsset *asset = project->assets->pdata[i];
        if (same_id(asset->id, selector) || g_strcmp0(asset->name, selector) == 0)
            return asset;
    }
    return NULL;
}

static JsonObject *unknown_asset(const char *selector)
{
    g_autofree char *message = g_strdup_printf("No library item with id %s. list_media has them.", selector);
    return tool_failure(message);
}

static int compare_time(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void image_source_times(ErMcpImageRequest *request, JsonObject *args)
{
    if (request->asset->kind != ER_MEDIA_VIDEO)
        return;
    const double duration = request->asset->duration;
    JsonNode *node = json_object_get_member(args, "times");
    JsonArray *times = node ? json_node_get_array(node) : NULL;
    request->count = times ? MIN(json_array_get_length(times), ER_MCP_MAX_IMAGE_TIMES) : 0;
    if (request->count) {
        const double last = MAX(0, duration - 0.05);
        for (guint i = 0; i < request->count; i++)
            request->times[i] = CLAMP(json_array_get_double_element(times, i), 0, last);
        qsort(request->times, request->count, sizeof(double), compare_time);
        return;
    }
    request->count = (guint)CLAMP(number(args, "frames", 6), 1, ER_MCP_MAX_IMAGE_TIMES);
    for (guint i = 0; i < request->count; i++)
        request->times[i] = (i + 0.5) * duration / request->count;
}

static JsonObject *queue_image(const ErMcpActions *actions, gpointer user, const ErMcpState *state,
                               ToolKind kind, JsonNode *id, JsonObject *args, ErMcpDeferred **deferred)
{
    ErMcpImageRequest request = {0};
    if (kind == TOOL_FRAME) {
        if (!state->project->clips->len)
            return tool_failure("The timeline is empty.");
        request.time = number(args, "time", state->time);
    } else {
        const char *selector = er_mcp_string(args, "asset_id");
        request.asset = library_asset(state->project, selector);
        if (!request.asset)
            return unknown_asset(selector);
        if (request.asset->kind == ER_MEDIA_AUDIO)
            return tool_failure("This library item is sound only.");
        if (request.asset->kind == ER_MEDIA_VIDEO &&
            (!isfinite(request.asset->duration) || request.asset->duration <= 0))
            return tool_failure("This video has no frames to sample.");
        image_source_times(&request, args);
    }
    if (!deferred)
        return tool_failure("Image requests are unavailable while other tool responses are pending.");

    g_autoptr(GError) error = NULL;
    gpointer job = actions->image_start(user, state, &request, &error);
    if (!job)
        return tool_failure(error ? error->message : "Could not start the image request.");
    ErMcpDeferred *reply = g_new0(ErMcpDeferred, 1);
    reply->id = json_node_copy(id);
    reply->job = job;
    reply->image_poll = actions->image_poll;
    reply->free_job = actions->image_free;
    if (request.asset) {
        reply->asset_name = g_strdup(request.asset->name ? request.asset->name : "Media");
        reply->photo = request.asset->kind == ER_MEDIA_IMAGE;
        reply->image_time = request.asset->duration;
    } else {
        reply->image_time = request.time;
    }
    *deferred = reply;
    return NULL;
}

static char *image_description(const ErMcpDeferred *deferred, const ErMcpImageResult *result)
{
    if (deferred->photo)
        return g_strdup_printf("%s, a photo.", deferred->asset_name);
    char seconds[384];
    g_ascii_formatd(seconds, sizeof(seconds), "%.3f", deferred->image_time);
    char *end = seconds + strlen(seconds);
    while (end > seconds + 1 && end[-1] == '0' && end[-2] != '.')
        *--end = '\0';
    if (!deferred->asset_name)
        return g_strdup_printf("Frame at %ss.", seconds);
    GString *description = g_string_new(deferred->asset_name);
    g_string_append_printf(description, ", %ss long. Frames at ", seconds);
    for (guint i = 0; i < result->count; i++) {
        g_ascii_formatd(seconds, sizeof(seconds), "%.1f", result->times[i]);
        g_string_append_printf(description, "%s%ss", i ? ", " : "", seconds);
    }
    g_string_append(description, ", left to right, top to bottom.");
    return g_string_free(description, FALSE);
}

static JsonObject *image_result(const ErMcpDeferred *deferred, const ErMcpImageResult *image)
{
    gsize length;
    const guint8 *bytes = g_bytes_get_data(image->image, &length);
    g_autofree char *encoded = g_base64_encode(bytes, length);
    g_autofree char *description = image_description(deferred, image);
    JsonArray *content = json_array_new();
    JsonObject *object = json_object_new();
    json_object_set_string_member(object, "type", "image");
    json_object_set_string_member(object, "data", encoded);
    json_object_set_string_member(object, "mimeType", deferred->asset_name ? "image/jpeg" : "image/png");
    json_array_add_object_element(content, object);
    JsonObject *text = json_object_new();
    json_object_set_string_member(text, "type", "text");
    json_object_set_string_member(text, "text", description);
    json_array_add_object_element(content, text);
    JsonObject *result = json_object_new();
    json_object_set_array_member(result, "content", content);
    json_object_set_boolean_member(result, "isError", FALSE);
    return result;
}

static JsonNode *poll_image(const ErMcpDeferred *deferred, gboolean timed_out)
{
    g_autoptr(GError) error = NULL;
    ErMcpImageResult image = {0};
    const gboolean ready = deferred->image_poll(deferred->job, &image, &error);
    g_autoptr(GBytes) owned_image = image.image;
    if (error)
        return success(deferred->id, tool_failure(error->message));
    if (!ready)
        return timed_out ? success(deferred->id, tool_failure("The image request timed out.")) : NULL;
    /* The base64 response must fit comfortably inside the transport's 32 MiB limit. */
    const gboolean requires_times = deferred->asset_name && !deferred->photo;
    if (!owned_image || !g_bytes_get_size(owned_image) || g_bytes_get_size(owned_image) > 8u * 1024u * 1024u ||
        image.count > ER_MCP_MAX_IMAGE_TIMES || requires_times != (image.count > 0))
        return success(deferred->id, tool_failure("The image result is empty or invalid."));
    for (guint i = 0; i < image.count; i++)
        if (!isfinite(image.times[i]))
            return success(deferred->id, tool_failure("The image result contains an invalid frame time."));
    return success(deferred->id, image_result(deferred, &image));
}

static JsonObject *transcript_status(const char *asset_id, const char *status, const char *note)
{
    JsonObject *data = json_object_new();
    json_object_set_string_member(data, "asset_id", asset_id);
    json_object_set_string_member(data, "status", status);
    json_object_set_string_member(data, "note", note);
    return tool_result(take_object(data));
}

static char *trim_search(const char *value)
{
    const char *first = value ? value : "";
    while (*first && g_unichar_isspace(g_utf8_get_char(first)))
        first = g_utf8_next_char(first);
    const char *last = first + strlen(first);
    while (last > first) {
        const char *previous = g_utf8_find_prev_char(first, last);
        if (!g_unichar_isspace(g_utf8_get_char(previous)))
            break;
        last = previous;
    }
    return g_strndup(first, last - first);
}

static JsonObject *queue_speech(const ErMcpActions *actions, gpointer user, const ErMcpState *state,
                                ToolKind kind, JsonNode *id, JsonObject *args, ErMcpDeferred **deferred)
{
    const ErAsset *asset = NULL;
    g_autofree char *shows = NULL, *said = NULL;
    if (kind == TOOL_GET_TRANSCRIPT) {
        const char *selector = er_mcp_string(args, "asset_id");
        asset = library_asset(state->project, selector);
        if (!asset)
            return unknown_asset(selector);
        if (asset->kind == ER_MEDIA_IMAGE || (asset->kind != ER_MEDIA_AUDIO && !asset->has_audio)) {
            g_autofree char *note = g_strdup_printf("%s has no sound.", asset->name ? asset->name : "This media");
            return transcript_status(asset->id, "no_sound", note);
        }
    } else {
        shows = trim_search(er_mcp_string(args, "shows"));
        said = trim_search(er_mcp_string(args, "said"));
        if (!*shows && !*said)
            return tool_failure("Give shows and/or said.");
    }
    if (!deferred)
        return tool_failure("Speech requests are unavailable while other tool responses are pending.");
    g_autoptr(GError) error = NULL;
    gpointer job = asset ? actions->transcript_start(user, state, asset, boolean(args, "words", FALSE), &error)
                         : actions->search_media(user, state, shows, said, &error);
    if (!job)
        return tool_failure(error ? error->message : "Could not start the media request.");
    ErMcpDeferred *reply = g_new0(ErMcpDeferred, 1);
    reply->id = json_node_copy(id);
    reply->job = job;
    reply->transcript_poll = actions->transcript_poll;
    reply->free_job = actions->transcript_free;
    if (asset)
        reply->asset_id = g_strdup(asset->id);
    *deferred = reply;
    return NULL;
}

static JsonNode *poll_speech(const ErMcpDeferred *deferred, gboolean timed_out)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(JsonNode) payload = NULL;
    const gboolean complete = deferred->transcript_poll(deferred->job, &payload, &error);
    if (error)
        return success(deferred->id, tool_failure(error->message));
    if (!complete) {
        if (!timed_out)
            return NULL;
        JsonObject *result = deferred->asset_id
            ? transcript_status(deferred->asset_id, "failed", "Couldn't finish recognizing speech in time.")
            : tool_failure(deferred->library ? "The library index lookup timed out." : "The media search timed out.");
        return success(deferred->id, result);
    }
    JsonObject *object = er_mcp_object(payload);
    if (!object)
        return success(deferred->id, tool_failure("The media request returned an invalid result."));
    if (deferred->library) {
        JsonNode *library = json_object_get_member(object, "library");
        if (!library || !JSON_NODE_HOLDS_ARRAY(library))
            return success(deferred->id, tool_failure("The library index returned an invalid result."));
        return success(deferred->id, tool_result_limited(json_node_copy(library), 8u * 1024u * 1024u));
    }
    /* Text and structured JSON both travel on the wire under the 32 MiB response cap. */
    return success(deferred->id, tool_result_limited(g_steal_pointer(&payload), 8u * 1024u * 1024u));
}

static JsonObject *queue_analysis(const ErMcpActions *actions, gpointer user, const ErMcpState *state,
                                  JsonNode *id, JsonObject *args, ErMcpDeferred **deferred)
{
    const char *selector = er_mcp_string(args, "asset_id");
    const ErAsset *asset = library_asset(state->project, selector);
    if (!asset)
        return unknown_asset(selector);
    const double length = number(args, "moment_length", 2);
    if (!isfinite(length) || length <= 0)
        return tool_failure("moment_length must be a finite, positive number of seconds.");
    if (!deferred)
        return tool_failure("Media analysis is unavailable while other tool responses are pending.");
    g_autoptr(GError) error = NULL;
    gpointer job = actions->analysis_start(user, state, asset, length, &error);
    if (!job)
        return tool_failure(error ? error->message : "Could not start media analysis.");
    ErMcpDeferred *reply = g_new0(ErMcpDeferred, 1);
    reply->id = json_node_copy(id);
    reply->job = job;
    reply->analysis_poll = actions->analysis_poll;
    reply->free_job = actions->analysis_free;
    *deferred = reply;
    return NULL;
}

static JsonNode *poll_analysis(const ErMcpDeferred *deferred, gboolean timed_out)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(JsonNode) payload = NULL;
    const gboolean complete = deferred->analysis_poll(deferred->job, &payload, &error);
    if (error)
        return success(deferred->id, tool_failure(error->message));
    if (!complete)
        return timed_out ? success(deferred->id, tool_failure("The media analysis timed out.")) : NULL;
    if (!er_mcp_object(payload))
        return success(deferred->id, tool_failure("The media analysis returned an invalid result."));
    return success(deferred->id, tool_result_limited(g_steal_pointer(&payload), 8u * 1024u * 1024u));
}

static JsonObject *queue_auto_edit(const ErMcpActions *actions, gpointer user, const ErMcpState *state,
                                   JsonNode *id, ErMcpDeferred **deferred)
{
    if (!state->editable)
        return tool_failure("Wait for the current import to finish.");
    if (!deferred)
        return tool_failure("Auto edit is unavailable while other tool responses are pending.");
    g_autoptr(GError) error = NULL;
    gpointer job = actions->auto_edit_start(user, state, &error);
    if (!job)
        return tool_failure(error ? error->message : "Could not start auto edit.");
    ErMcpDeferred *reply = g_new0(ErMcpDeferred, 1);
    reply->id = json_node_copy(id);
    reply->job = job;
    reply->auto_edit_poll = actions->auto_edit_poll;
    reply->free_job = actions->auto_edit_free;
    *deferred = reply;
    return NULL;
}

static JsonNode *poll_auto_edit(const ErMcpDeferred *deferred, gboolean timed_out)
{
    if (timed_out)
        return success(deferred->id, tool_failure("The auto edit timed out; no edits were applied."));
    g_autoptr(GError) error = NULL;
    g_autoptr(JsonNode) payload = NULL;
    const gboolean complete = deferred->auto_edit_poll(deferred->job, &payload, &error);
    if (error)
        return success(deferred->id, tool_failure(error->message));
    if (!complete)
        return NULL;
    if (!er_mcp_object(payload))
        return success(deferred->id, tool_failure("The auto edit returned an invalid result."));
    return success(deferred->id, tool_result_limited(g_steal_pointer(&payload), 8u * 1024u * 1024u));
}

static JsonNode *poll_import(const ErMcpDeferred *deferred, gboolean timed_out)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(JsonNode) payload = NULL;
    const gboolean complete = deferred->import_poll(deferred->job, &payload, &error);
    if (error)
        return success(deferred->id, tool_failure(error->message));
    if (!complete)
        return timed_out ? success(deferred->id, tool_failure("The import timed out.")) : NULL;
    if (!er_mcp_object(payload))
        return success(deferred->id, tool_failure("The import returned an invalid result."));
    return success(deferred->id, tool_result_limited(g_steal_pointer(&payload), 8u * 1024u * 1024u));
}

static JsonNode *poll_download(const ErMcpDeferred *deferred, gboolean timed_out)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(JsonNode) payload = NULL;
    const gboolean complete = deferred->download_poll(deferred->job, &payload, &error);
    if (error)
        return success(deferred->id, tool_failure(error->message));
    if (!complete)
        return timed_out ? success(deferred->id, tool_failure("The download timed out.")) : NULL;
    if (!er_mcp_object(payload))
        return success(deferred->id, tool_failure("The download returned an invalid result."));
    return success(deferred->id, tool_result_limited(g_steal_pointer(&payload), 8u * 1024u * 1024u));
}

static JsonNode *poll_captions(const ErMcpDeferred *deferred, gboolean timed_out)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(JsonNode) payload = NULL;
    const gboolean complete = deferred->captions_poll(deferred->job, &payload, &error);
    if (error)
        return success(deferred->id, tool_failure(error->message));
    if (!complete)
        return timed_out ? success(deferred->id, tool_failure("The captions timed out.")) : NULL;
    if (!er_mcp_object(payload))
        return success(deferred->id, tool_failure("The captions returned an invalid result."));
    return success(deferred->id, tool_result_limited(g_steal_pointer(&payload), 8u * 1024u * 1024u));
}

/* Swift set_captions: clip ids must exist; remove and style apply on the target clips. */
static JsonObject *queue_captions(const ErMcpActions *actions, gpointer user, const ErMcpState *state,
                                  JsonNode *id, JsonObject *args, ErMcpDeferred **deferred)
{
    JsonNode *edits_node = args ? json_object_get_member(args, "edit") : NULL;
    JsonArray *edits = edits_node && JSON_NODE_HOLDS_ARRAY(edits_node) ? json_node_get_array(edits_node) : NULL;
    for (guint i = 0; edits && i < json_array_get_length(edits); i++) {
        JsonObject *edit = er_mcp_object(json_array_get_element(edits, i));
        JsonNode *at = edit ? json_object_get_member(edit, "at") : NULL;
        JsonNode *text = edit ? json_object_get_member(edit, "text") : NULL;
        if (!numeric(at) || !isfinite(json_node_get_double(at)) || !text ||
            json_node_get_value_type(text) != G_TYPE_STRING)
            return tool_failure("Each edit needs at (timeline seconds) and text.");
    }
    JsonNode *node = args ? json_object_get_member(args, "clip_ids") : NULL;
    JsonArray *ids = node && JSON_NODE_HOLDS_ARRAY(node) ? json_node_get_array(node) : NULL;
    const guint count = ids ? json_array_get_length(ids) : 0;
    g_autoptr(GPtrArray) given = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < count; i++) {
        JsonNode *item = json_array_get_element(ids, i);
        if (!item || json_node_get_value_type(item) != G_TYPE_STRING)
            return tool_failure("clip_ids aren't clip ids from get_project.");
        const char *clip = json_node_get_string(item);
        if (!er_project_clip(state->project, clip))
            return tool_failure("clip_ids aren't clip ids from get_project.");
        g_ptr_array_add(given, g_strdup(clip));
    }
    g_ptr_array_add(given, NULL);
    const char *const *vector = (const char *const *)given->pdata;
    if (!deferred)
        return tool_failure("Caption requests are unavailable while other tool responses are pending.");
    ErMcpCaptionsRequest request = {vector, edits, boolean(args, "remove", FALSE),
        number(args, "size", NAN), number(args, "position", NAN),
        args && json_object_has_member(args, "highlight"), boolean(args, "highlight", TRUE),
        args && json_object_has_member(args, "hidden"), boolean(args, "hidden", FALSE)};
    g_autoptr(GError) error = NULL;
    gpointer job = actions->captions_start(user, state, &request, &error);
    if (!job)
        return tool_failure(error ? error->message : "Could not start the captions.");
    ErMcpDeferred *reply = g_new0(ErMcpDeferred, 1);
    reply->id = json_node_copy(id);
    reply->job = job;
    reply->captions_poll = actions->captions_poll;
    reply->free_job = actions->captions_free;
    *deferred = reply;
    return NULL;
}

/* Swift download_media: an https link, noted source page and licence.
 * Plain http is accepted on loopback hosts so local end-to-end tests can serve the file. */
static JsonObject *queue_download(const ErMcpActions *actions, gpointer user, const ErMcpState *state,
                                  JsonNode *id, JsonObject *args, ErMcpDeferred **deferred)
{
    const char *url = er_mcp_string(args, "url");
    gboolean acceptable = url && g_str_has_prefix(url, "https://");
    if (url && !acceptable && g_str_has_prefix(url, "http://")) {
        const char *host = url + strlen("http://");
        while (*host == '/')
            host++;
        const char *end = host;
        while (*end && *end != '/' && *end != ':' && *end != '?')
            end++;
        const gsize length = end - host;
        acceptable = (length == 9 && g_ascii_strncasecmp(host, "localhost", 9) == 0)
            || (length == 9 && memcmp(host, "127.0.0.1", 9) == 0)
            || (length == 4 && g_ascii_strncasecmp(host, "[::1]", 4) == 0);
    }
    if (!acceptable)
        return tool_failure("Use an https link to the audio file.");
    if (!deferred)
        return tool_failure("Download requests are unavailable while other tool responses are pending.");
    ErMcpDownloadRequest request = {url, er_mcp_string(args, "name"),
        er_mcp_string(args, "source_page"), er_mcp_string(args, "licence")};
    g_autoptr(GError) error = NULL;
    gpointer job = actions->download_start(user, state, &request, &error);
    if (!job)
        return tool_failure(error ? error->message : "Could not start the download.");
    ErMcpDeferred *reply = g_new0(ErMcpDeferred, 1);
    reply->id = json_node_copy(id);
    reply->job = job;
    reply->download_poll = actions->download_poll;
    reply->free_job = actions->download_free;
    *deferred = reply;
    return NULL;
}

/* Swift import_media: every path must exist; folders join the linked library. */
static JsonObject *queue_import(const ErMcpActions *actions, gpointer user, const ErMcpState *state,
                                JsonNode *id, JsonObject *args, ErMcpDeferred **deferred)
{
    JsonNode *node = args ? json_object_get_member(args, "paths") : NULL;
    JsonArray *paths = node && JSON_NODE_HOLDS_ARRAY(node) ? json_node_get_array(node) : NULL;
    const guint count = paths ? json_array_get_length(paths) : 0;
    if (!count)
        return tool_failure("Give at least one absolute path.");
    g_autoptr(GPtrArray) vector = g_ptr_array_new_full(count + 1, g_free);
    g_autoptr(GString) missing = g_string_new(NULL);
    for (guint i = 0; i < count; i++) {
        JsonNode *item = json_array_get_element(paths, i);
        if (!item || json_node_get_value_type(item) != G_TYPE_STRING)
            return tool_failure("Each path must be a string.");
        const char *path = json_node_get_string(item);
        g_autofree char *expanded = path[0] == '~' && (path[1] == '\0' || path[1] == '/' || path[1] == '\\')
            ? g_build_filename(g_get_home_dir(), path + 1, NULL) : g_strdup(path);
        if (!g_file_test(expanded, G_FILE_TEST_EXISTS))
            g_string_append_printf(missing, "%s%s", missing->len ? ", " : "", expanded);
        else
            g_ptr_array_add(vector, g_steal_pointer(&expanded));
    }
    if (missing->len) {
        g_autofree char *message = g_strdup_printf("No file at %s", missing->str);
        return tool_failure(message);
    }
    if (!deferred)
        return tool_failure("Import requests are unavailable while other tool responses are pending.");
    g_ptr_array_add(vector, NULL);
    g_autoptr(GError) error = NULL;
    gpointer job = actions->import_start(user, state, (const char *const *)vector->pdata, &error);
    if (!job)
        return tool_failure(error ? error->message : "Could not start the import.");
    ErMcpDeferred *reply = g_new0(ErMcpDeferred, 1);
    reply->id = json_node_copy(id);
    reply->job = job;
    reply->import_poll = actions->import_poll;
    reply->free_job = actions->import_free;
    *deferred = reply;
    return NULL;
}

static JsonObject *queue_export(const ErMcpActions *actions, gpointer user, const ErMcpState *state,
                                JsonNode *id, JsonObject *args, ErMcpDeferred **deferred)
{
    g_autoptr(GError) error = NULL;
    ErMcpExportRequest request = {0};
    if (!state->project->clips->len)
        return tool_failure("The timeline is empty.");
    if (!parse_export(args, &request, &error))
        return tool_failure(error->message);
    double start, end;
    if (request.range_only && (!er_project_range(state->project, &start, &end) ||
                               start >= er_project_duration(state->project)))
        return tool_failure("There's no in/out range; set_in_out sets one.");
    if (request.options.format == ER_EXPORT_WAV && !has_audio_clip(state->project))
        return tool_failure("There's no sound on the timeline.");
    const gboolean wait = boolean(args, "wait", FALSE);
    if (wait && !deferred)
        return tool_failure("Waiting for an export is unavailable. Omit wait and use export_status.");
    g_autoptr(ErMcpDeferred) reply = g_new0(ErMcpDeferred, 1);
    if (!actions->export_start(user, state, &request, &reply->started, &error))
        return tool_failure(error ? error->message : "The export could not be queued.");
    if (!reply->started.id || !*reply->started.id || !reply->started.file || !*reply->started.file)
        return tool_failure("Editroom did not return the queued export.");
    if (wait) {
        reply->id = json_node_copy(id);
        *deferred = g_steal_pointer(&reply);
        return NULL;
    }
    return tool_result(take_object(export_result(&reply->started, "started")));
}

static void add_loudness(JsonObject *data, const ErMcpExportJob *job)
{
    if (!job->has_loudness || !isfinite(job->loudness_lufs) || !isfinite(job->true_peak_dbtp))
        return;
    json_object_set_double_member(data, "loudness_lufs", round(job->loudness_lufs * 10) / 10);
    json_object_set_double_member(data, "true_peak_dbtp", round(job->true_peak_dbtp * 10) / 10);
    if (isfinite(job->target_lufs) && fabs(job->loudness_lufs - job->target_lufs) > 1) {
        g_autofree char *note = g_strdup_printf(
            "The target was %.0f LUFS; the sound is too quiet or too short to reach it.", job->target_lufs);
        json_object_set_string_member(data, "note", note);
    }
}

static const char *export_status_name(ErMcpExportState state)
{
    switch (state) {
    case ER_MCP_EXPORT_WAITING: return "waiting";
    case ER_MCP_EXPORT_RUNNING: return "running";
    case ER_MCP_EXPORT_DONE: return "done";
    case ER_MCP_EXPORT_FAILED: return "failed";
    case ER_MCP_EXPORT_CANCELLED: return "cancelled";
    }
    return "unknown";
}

static void append_export_status(const ErMcpExportJob *job, gpointer data)
{
    JsonObject *item = json_object_new();
    const char *status = export_status_name(job->state);
    g_autofree char *failure = job->state == ER_MCP_EXPORT_FAILED && job->message && *job->message
        ? g_strdup_printf("%s: %s", status, job->message) : NULL;
    json_object_set_string_member(item, "id", job->id);
    json_object_set_string_member(item, "file", job->file);
    json_object_set_string_member(item, "status", failure ? failure : status);
    if (job->state == ER_MCP_EXPORT_RUNNING && job->has_progress && isfinite(job->progress))
        json_object_set_double_member(item, "progress", round(CLAMP(job->progress, 0, 1) * 100) / 100);
    if (job->state == ER_MCP_EXPORT_DONE)
        add_loudness(item, job);
    json_array_add_object_element(data, item);
}

static JsonObject *export_status(const ErMcpActions *actions, gpointer user)
{
    JsonObject *report = json_object_new();
    JsonArray *jobs = json_array_new();
    actions->export_jobs(user, append_export_status, jobs);
    if (!json_array_get_length(jobs))
        json_object_set_string_member(report, "note", "Nothing exporting, and nothing finished recently.");
    json_object_set_array_member(report, "exports", jobs);
    return tool_result(take_object(report));
}

static JsonObject *cancel_export(const ErMcpActions *actions, gpointer user, JsonObject *args)
{
    const char *id = er_mcp_string(args, "id");
    if (!id || !*id)
        return tool_failure("An export job ID is required.");
    g_autoptr(GError) error = NULL;
    if (!actions->export_cancel(user, id, &error))
        return tool_failure(error ? error->message : "The export is not waiting or running.");
    JsonObject *data = json_object_new();
    json_object_set_string_member(data, "id", id);
    json_object_set_boolean_member(data, "cancel_requested", TRUE);
    return tool_result(take_object(data));
}

typedef struct {
    const ErMcpDeferred *deferred;
    gboolean found;
    JsonObject *result;
} ExportQuery;

static void query_export(const ErMcpExportJob *job, gpointer user)
{
    ExportQuery *query = user;
    if (query->found || g_strcmp0(job->id, query->deferred->started.id) != 0)
        return;
    query->found = TRUE;
    if (job->state == ER_MCP_EXPORT_FAILED) {
        g_autofree char *message = job->message && *job->message
            ? g_strdup_printf("The export failed: %s", job->message) : g_strdup("The export failed.");
        query->result = tool_failure(message);
    } else if (job->state == ER_MCP_EXPORT_DONE || job->state == ER_MCP_EXPORT_CANCELLED) {
        JsonObject *data = export_result(&query->deferred->started, export_status_name(job->state));
        if (job->state == ER_MCP_EXPORT_DONE)
            add_loudness(data, job);
        query->result = tool_result(take_object(data));
    }
}

JsonNode *er_mcp_deferred_poll(const ErMcpActions *actions, gpointer user, const ErMcpDeferred *deferred,
                               gboolean timed_out)
{
    if (deferred->image_poll)
        return poll_image(deferred, timed_out);
    if (deferred->transcript_poll)
        return poll_speech(deferred, timed_out);
    if (deferred->import_poll)
        return poll_import(deferred, timed_out);
    if (deferred->download_poll)
        return poll_download(deferred, timed_out);
    if (deferred->captions_poll)
        return poll_captions(deferred, timed_out);
    if (deferred->analysis_poll)
        return poll_analysis(deferred, timed_out);
    if (deferred->auto_edit_poll)
        return poll_auto_edit(deferred, timed_out);
    ExportQuery query = {.deferred = deferred};
    actions->export_jobs(user, query_export, &query);
    if (query.result)
        return success(deferred->id, query.result);
    if (query.found && !timed_out)
        return NULL;
    JsonObject *data = export_result(&deferred->started, "still exporting; export_status says when it's done");
    return success(deferred->id, tool_result(take_object(data)));
}

guint er_mcp_reply_timeout(JsonObject *request)
{
    if (g_strcmp0(er_mcp_string(request, "jsonrpc"), "2.0") != 0 ||
        g_strcmp0(er_mcp_string(request, "method"), "tools/call") != 0)
        return 0;
    JsonNode *id = json_object_get_member(request, "id");
    JsonObject *params = er_mcp_object(json_object_get_member(request, "params"));
    if (!id || !er_mcp_valid_id(id) || !params)
        return 0;
    const char *name = er_mcp_string(params, "name");
    if (g_strcmp0(name, "get_transcript") == 0)
        return 90;
    if (g_strcmp0(name, "search_media") == 0 || g_strcmp0(name, "list_media") == 0)
        return 30;
    if (g_strcmp0(name, "import_media") == 0)
        return 240;
    if (g_strcmp0(name, "download_media") == 0)
        return 240;
    if (g_strcmp0(name, "set_captions") == 0)
        return 240;
    if (g_strcmp0(name, "analyze_media") == 0)
        return 240;
    if (g_strcmp0(name, "auto_edit") == 0)
        return 240;
    if (g_strcmp0(name, "get_frame") == 0 || g_strcmp0(name, "look_at_media") == 0)
        return 240;
    const gboolean waiting_export = g_strcmp0(name, "export") == 0 &&
        boolean(er_mcp_object(json_object_get_member(params, "arguments")), "wait", FALSE);
    return waiting_export ? 240 : 0;
}

static JsonObject *run_editor_command(const ErMcpActions *actions, gpointer user, const ErMcpState *state,
                                      const char *name, JsonObject *args)
{
    const char *action = er_mcp_string(args, "action");
    ErMcpCommand command = {0};
    if (g_str_equal(name, "save_project")) {
        command.kind = ER_MCP_CMD_SAVE;
    } else if (g_str_equal(name, "history")) {
        if (g_str_equal(action, "undo"))
            command.kind = ER_MCP_CMD_UNDO;
        else if (g_str_equal(action, "redo"))
            command.kind = ER_MCP_CMD_REDO;
        else
            return tool_failure("action is undo or redo.");
    } else if (g_str_equal(action, "play")) {
        command.kind = ER_MCP_CMD_PLAY;
    } else if (g_str_equal(action, "pause")) {
        command.kind = ER_MCP_CMD_PAUSE;
    } else if (g_str_equal(action, "seek")) {
        const double time = number(args, "time", NAN);
        if (!isfinite(time))
            return tool_failure("time is needed, in seconds.");
        command.kind = ER_MCP_CMD_SEEK;
        command.time = MAX(0, time);
    } else {
        return tool_failure("action is play, pause or seek.");
    }

    g_autoptr(JsonNode) result = NULL;
    g_autoptr(GError) error = NULL;
    if (!actions->editor_command(user, state, &command, &result, &error))
        return tool_failure(error ? error->message : "The editor command could not be completed.");
    if (!result || json_node_get_value_type(result) != G_TYPE_STRING)
        return tool_failure("The editor command returned no text.");
    return text_result(json_node_get_string(result));
}

static JsonObject *call_tool(const ErMcpActions *actions, gpointer user, JsonNode *id, JsonObject *params,
                             ErMcpDeferred **deferred)
{
    const char *name = er_mcp_string(params, "name");
    JsonNode *arguments = params ? json_object_get_member(params, "arguments") : NULL;
    JsonObject *args = er_mcp_object(arguments);
    const McpTool *tool = NULL;
    for (guint i = 0; i < G_N_ELEMENTS(tools); i++)
        if (g_strcmp0(name, tools[i].name) == 0) {
            tool = &tools[i];
            break;
        }
    if (!tool || !tool_available(tool, actions, actions && actions->commit, FALSE))
        return tool_failure("Unknown or unavailable Editroom tool.");
    if ((arguments && !args) || !valid_arguments(tool, args))
        return tool_failure("Tool arguments do not match its input schema.");
    if (actions && actions->draft_only && g_str_equal(name, "set_grade")) {
        const char *look = er_mcp_string(args, "look");
        const char *extension = look ? strrchr(look, '.') : NULL;
        if (extension && g_ascii_strcasecmp(extension, ".cube") == 0)
            return tool_failure("Magic drafts use built-in looks. Apply local LUT files in the editor.");
    }
    if (tool->kind == TOOL_EXPORT_STATUS)
        return export_status(actions, user);
    if (tool->kind == TOOL_EXPORT_CANCEL)
        return cancel_export(actions, user, args);
    ErMcpState state = {0};
    if (!actions || !actions->state || !actions->state(user, &state) || !state.project)
        return tool_failure("Editroom has no active project.");
    if (g_str_equal(name, "get_project"))
        return tool_result(er_mcp_project_json(&state));
    if (g_str_equal(name, "list_media")) {
        g_autoptr(JsonNode) library = library_json(state.project);
        if (!actions->library_start || !actions->transcript_poll || !actions->transcript_free || !deferred)
            return tool_result(g_steal_pointer(&library));
        g_autoptr(GError) error = NULL;
        gpointer job = actions->library_start(user, &state, library, &error);
        if (!job)
            return tool_failure(error ? error->message : "Could not start the library index lookup.");
        ErMcpDeferred *reply = g_new0(ErMcpDeferred, 1);
        reply->id = json_node_copy(id);
        reply->job = job;
        reply->transcript_poll = actions->transcript_poll;
        reply->free_job = actions->transcript_free;
        reply->library = TRUE;
        *deferred = reply;
        return NULL;
    }
    if (tool->kind == TOOL_READ && g_str_equal(name, "list_looks")) {
        JsonArray *looks = json_array_new();
        for (const char *const *names = er_color_grade_looks(); names && *names; names++)
            json_array_add_string_element(looks, *names);
        return tool_result(take_array(looks));
    }
    if (tool->kind == TOOL_FRAME || tool->kind == TOOL_LOOK_AT_MEDIA)
        return queue_image(actions, user, &state, tool->kind, id, args, deferred);
    if (tool->kind == TOOL_GET_TRANSCRIPT || tool->kind == TOOL_SEARCH_MEDIA)
        return queue_speech(actions, user, &state, tool->kind, id, args, deferred);
    if (tool->kind == TOOL_IMPORT)
        return queue_import(actions, user, &state, id, args, deferred);
    if (tool->kind == TOOL_DOWNLOAD)
        return queue_download(actions, user, &state, id, args, deferred);
    if (tool->kind == TOOL_CAPTIONS)
        return queue_captions(actions, user, &state, id, args, deferred);
    if (tool->kind == TOOL_ANALYZE_MEDIA)
        return queue_analysis(actions, user, &state, id, args, deferred);
    if (tool->kind == TOOL_AUTO_EDIT)
        return queue_auto_edit(actions, user, &state, id, deferred);
    if (tool->kind == TOOL_EDITOR_COMMAND)
        return run_editor_command(actions, user, &state, name, args);
    if (!state.editable) {
        return tool_failure(tool->kind == TOOL_EXPORT
            ? "Editroom cannot start an export while its current operation is active."
            : "Editroom cannot edit the project while its current operation is active.");
    }
    if (tool->kind == TOOL_EXPORT)
        return queue_export(actions, user, &state, id, args, deferred);
    g_autoptr(ErProject) edited = er_project_copy(state.project);
    g_autoptr(GError) error = NULL;
    gboolean changed = FALSE;
    JsonNode *result = edit_project(tool, edited, state.project, args, &changed, &error);
    if (!result)
        return tool_failure(error ? error->message : "The edit could not be applied.");
    if (changed) {
        /* Keep the editor's project address. The swap gives commit the original
           document and discards partial edits automatically on failure. */
        ErProject before = *state.project;
        *state.project = *edited;
        *edited = before;
        actions->commit(user, &state, g_steal_pointer(&edited), tool->title);
    }
    return tool_result(result);
}

JsonNode *er_mcp_handle_deferred(const ErMcpActions *actions, gpointer user, JsonObject *request,
                                 gboolean writable, guint offline_features, ErMcpDeferred **deferred)
{
    if (deferred)
        *deferred = NULL;
    JsonNode *id = json_object_get_member(request, "id");
    const char *method = er_mcp_string(request, "method");
    JsonNode *parameters = json_object_get_member(request, "params");
    JsonObject *params = er_mcp_object(parameters);
    if (g_strcmp0(er_mcp_string(request, "jsonrpc"), "2.0") != 0 || !method || !er_mcp_valid_id(id))
        return er_mcp_error(NULL, -32600, "Invalid Request");
    if (!id)
        return NULL;
    if (parameters && !params)
        return er_mcp_error(id, -32602, "Invalid params");
    if (g_str_equal(method, "tools/call")) {
        JsonObject *result = call_tool(actions, user, id, params, deferred);
        return result ? success(id, result) : NULL;
    }

    JsonObject *result = json_object_new();
    if (g_str_equal(method, "initialize")) {
        JsonObject *capabilities = json_object_new();
        JsonObject *tool_capabilities = json_object_new();
        JsonObject *server = json_object_new();
        json_object_set_boolean_member(tool_capabilities, "listChanged", FALSE);
        json_object_set_object_member(capabilities, "tools", tool_capabilities);
        json_object_set_string_member(server, "name", "editroom");
        json_object_set_string_member(server, "title", "Editroom");
        json_object_set_string_member(server, "version", "1.0");
        json_object_set_string_member(result, "protocolVersion", er_mcp_negotiate(er_mcp_string(params, "protocolVersion")));
        json_object_set_object_member(result, "capabilities", capabilities);
        json_object_set_object_member(result, "serverInfo", server);
        json_object_set_string_member(result, "instructions", actions && actions->draft_only
            ? "This is a private Magic draft. Inspect the library and timeline, then edit the draft with tools. The user reviews before applying. All times are in seconds."
            : "Inspect the active Editroom project before editing. All timeline times are in seconds.");
    } else if (g_str_equal(method, "tools/list")) {
        json_object_set_array_member(result, "tools", tool_list(actions, writable, offline_features));
    } else if (g_str_equal(method, "resources/list")) {
        json_object_set_array_member(result, "resources", json_array_new());
    } else if (g_str_equal(method, "resources/templates/list")) {
        json_object_set_array_member(result, "resourceTemplates", json_array_new());
    } else if (g_str_equal(method, "prompts/list")) {
        json_object_set_array_member(result, "prompts", json_array_new());
    } else if (!g_str_equal(method, "ping")) {
        json_object_unref(result);
        return er_mcp_error(id, -32601, "Method not found");
    }
    return success(id, result);
}

JsonNode *er_mcp_handle(const ErMcpActions *actions, gpointer user, JsonObject *request, gboolean writable)
{
    return er_mcp_handle_deferred(actions, user, request, writable, FALSE, NULL);
}
