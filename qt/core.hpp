#ifndef EDITROOM_QT_CORE_HPP
#define EDITROOM_QT_CORE_HPP

#include <gio/gio.h>
#include <json-glib/json-glib.h>

extern "C" {
#include "clip_time.h"
#include "captions.h"
#include "clip_grade.h"
#include "clipboard.h"
#include "format_check.h"
#include "media.h"
#include "media_library.h"
#include "mcp_server.h"
#include "placement.h"
#include "relink.h"
#include "ripple_edit.h"
#include "track_edit.h"
#include "windows_update.h"
}

#include <memory>
#include <QString>

// Keep untranslated library diagnostics out of user-facing status messages.
// The original domain, code and message remain available in Qt's warning log.
QString coreFailure(const GError *error, const QString &summary);
QString externalFailure(const QString &diagnostic, const QString &summary);

struct ProjectDeleter {
    void operator()(ErProject *project) const { er_project_free(project); }
};
struct AssetDeleter {
    void operator()(ErAsset *asset) const { er_asset_free(asset); }
};
struct MediaDeleter {
    void operator()(ErMedia *media) const { er_media_free(media); }
};
struct ErrorDeleter {
    void operator()(GError *error) const { g_error_free(error); }
};
struct ClipboardDeleter {
    void operator()(ErClipboard *clipboard) const { er_clipboard_free(clipboard); }
};

using Project = std::unique_ptr<ErProject, ProjectDeleter>;
using Asset = std::unique_ptr<ErAsset, AssetDeleter>;
using Media = std::unique_ptr<ErMedia, MediaDeleter>;
using CoreError = std::unique_ptr<GError, ErrorDeleter>;
using ClipClipboard = std::unique_ptr<ErClipboard, ClipboardDeleter>;
using ProjectSnapshot = std::shared_ptr<const ErProject>;

#endif
