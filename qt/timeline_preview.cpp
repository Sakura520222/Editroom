#include "timeline_preview.hpp"

#include "scrub_cache.hpp"
#include "timeline_preview.h"

#include <QCryptographicHash>
#include <QFile>
#include <QObject>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <cmath>

namespace {

constexpr qsizetype maxSegments = 8;

bool builtinLook(const char *look)
{
    for (auto name = er_color_grade_looks(); *name; ++name) {
        if (g_str_equal(*name, look))
            return true;
    }
    return false;
}

QSet<QString> inputPaths(const ErProject &project)
{
    QSet<QString> paths;
    for (guint i = 0; i < project.clips->len; ++i) {
        const auto *clip = static_cast<const ErClip *>(project.clips->pdata[i]);
        if (const ErAsset *asset = er_project_asset(&project, clip->asset_id); asset && asset->path)
            paths.insert(QString::fromUtf8(asset->path));
        if (clip->grade && !clip->grade->off && clip->grade->look && clip->grade->look_intensity != 0 &&
            !builtinLook(clip->grade->look)) {
            const std::unique_ptr<char, decltype(&g_free)> path(
                g_canonicalize_filename(clip->grade->look, project.directory), g_free);
            paths.insert(QString::fromUtf8(path.get()));
        }
    }
    return paths;
}

QByteArray sceneKey(const ErProject &project, GCancellable *cancel)
{
    QTemporaryDir temporary;
    if (!temporary.isValid())
        return {};
    QFile document(temporary.filePath(QStringLiteral("sequence.room")));
    // The C serializer continues to cover all effect and caption settings.
    // Only annotations and the requested playback range are independent of the render.
    ErProject scene = project;
    const std::unique_ptr<GPtrArray, decltype(&g_ptr_array_unref)> noMarkers(g_ptr_array_new(), g_ptr_array_unref);
    scene.markers = noMarkers.get();
    er_project_clear_range(&scene);
    if (!er_project_save(&scene, document.fileName().toUtf8().constData(), nullptr) ||
        g_cancellable_is_cancelled(cancel) || !document.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash digest(QCryptographicHash::Sha256);
    if (project.directory)
        digest.addData(QByteArrayView(project.directory));
    digest.addData(QByteArrayView("\0", 1));
    return digest.addData(&document) ? digest.result() : QByteArray{};
}

} // namespace

RenderedTimelinePreview::Input RenderedTimelinePreview::stamp(const QString &path, GCancellable *cancel)
{
    Input result;
    result.path = path;
    const std::unique_ptr<GFile, decltype(&g_object_unref)> file(g_file_new_for_path(path.toUtf8().constData()),
                                                               g_object_unref);
    const std::unique_ptr<GFileInfo, decltype(&g_object_unref)> info(
        g_file_query_info(file.get(), "standard::type,standard::size,id::file,id::filesystem,"
                          "time::modified,time::modified-usec", G_FILE_QUERY_INFO_NONE, cancel, nullptr),
        g_object_unref);
    if (!info || g_file_info_get_file_type(info.get()) != G_FILE_TYPE_REGULAR)
        return result;
    result.size = g_file_info_get_size(info.get());
    result.seconds = g_file_info_get_attribute_uint64(info.get(), G_FILE_ATTRIBUTE_TIME_MODIFIED);
    result.micros = g_file_info_get_attribute_uint32(info.get(), G_FILE_ATTRIBUTE_TIME_MODIFIED_USEC);
    if (const char *id = g_file_info_get_attribute_string(info.get(), G_FILE_ATTRIBUTE_ID_FILE); id && *id) {
        result.identity = QString::fromUtf8(g_file_info_get_attribute_string(info.get(), G_FILE_ATTRIBUTE_ID_FILESYSTEM))
            + QChar::Null + QString::fromUtf8(id);
    }
    return result;
}

TimelinePreviewResult RenderedTimelinePreview::render(ProjectSnapshot project,
    const QHash<QString, QString> &proxies, double firstTime, double lastTime, GCancellable *cancel,
    std::shared_ptr<const RenderedTimelinePreview> previous)
{
    if (g_cancellable_is_cancelled(cancel))
        return {};
    const quint64 total = er_timeline_preview_frame_count(project.get());
    if (!total)
        return {{}, QObject::tr("This sequence cannot be rendered for preview.")};
    if (!std::isfinite(firstTime) || !std::isfinite(lastTime) || lastTime <= firstTime)
        return {{}, QObject::tr("The playback preview range is invalid.")};

    auto preview = std::make_shared<RenderedTimelinePreview>();
    const quint64 first = quint64(std::clamp(std::floor(firstTime * project->fps + 1e-7), 0.0, double(total - 1)));
    const quint64 last = quint64(std::clamp(std::round(lastTime * project->fps), double(first + 1), double(total)));
    preview->sceneKey_ = sceneKey(*project, cancel);
    auto inputs = inputPaths(*project).values();
    std::sort(inputs.begin(), inputs.end());
    for (const QString &path : inputs) {
        if (g_cancellable_is_cancelled(cancel))
            return {};
        preview->inputs_.append(stamp(path, cancel));
    }

    const std::unique_ptr<GHashTable, decltype(&g_hash_table_unref)> paths(
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free), g_hash_table_unref);
    for (auto it = proxies.cbegin(); it != proxies.cend() && !g_cancellable_is_cancelled(cancel); ++it) {
        const QByteArray id = it.key().toUtf8();
        const ErAsset *asset = er_project_asset(project.get(), id.constData());
        if (asset && asset->path && QtScrubCache::matchesSource(QString::fromUtf8(asset->path), it.value())) {
            auto input = stamp(it.value(), cancel);
            if (input.size < 0)
                continue;
            preview->proxyInputs_.insert(QString::fromUtf8(asset->id), input);
            g_hash_table_insert(paths.get(), g_strdup(asset->id), g_strdup(it.value().toUtf8().constData()));
        }
    }

    const auto identified = [](const Input &input) { return input.size >= 0 && !input.identity.isEmpty(); };
    QList<Segment> reused;
    if (previous && !preview->sceneKey_.isEmpty() && preview->sceneKey_ == previous->sceneKey_ &&
        preview->inputs_ == previous->inputs_ && preview->proxyInputs_ == previous->proxyInputs_ &&
        std::all_of(preview->inputs_.cbegin(), preview->inputs_.cend(), identified) &&
        std::all_of(preview->proxyInputs_.cbegin(), preview->proxyInputs_.cend(), identified)) {
        for (const Segment &part : previous->segments_) {
            if (part.end <= first || part.first >= last)
                continue;
            const QByteArray path = part.file.path.toUtf8();
            const ErTimelinePreviewChunk chunk{path.constData(), part.first, part.end - part.first, part.fingerprint.constData()};
            if (!identified(part.file) || stamp(part.file.path, cancel) != part.file ||
                !er_timeline_preview_is_valid(project.get(), &chunk, cancel, nullptr)) {
                reused.clear();
                break;
            }
            reused.append(part);
        }
        if (!reused.isEmpty() && reused.size() + (first < reused.first().first) + (last > reused.last().end) > maxSegments)
            reused.clear();
    }
    // Reuse the covering files intact. Nested requests do not need an extra video,
    // while expansion renders only the uncovered prefix and suffix.
    const auto appendPart = [&](quint64 begin, quint64 end) -> QString {
        auto folder = std::make_shared<QTemporaryDir>();
        if (!folder->isValid())
            return QObject::tr("Could not create the temporary playback preview directory.");
        const QString file = folder->filePath(QStringLiteral("timeline.mp4"));
        const QByteArray path = file.toUtf8();
        const QByteArray fingerprint = QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
        const ErTimelinePreviewChunk chunk{path.constData(), begin, end - begin, fingerprint.constData()};
        GError *failure = nullptr;
        if (!er_timeline_preview_render(project.get(), paths.get(), &chunk, cancel, &failure)) {
            const CoreError error(failure);
            return error ? QString::fromUtf8(error->message) : QObject::tr("Could not render the playback preview.");
        }
        preview->segments_.append({std::move(folder), stamp(file, cancel), fingerprint, begin, end});
        return {};
    };

    if (g_cancellable_is_cancelled(cancel))
        return {};
    const quint64 prefixEnd = reused.isEmpty() ? last : reused.first().first;
    if (first < prefixEnd) {
        if (const QString error = appendPart(first, prefixEnd); !error.isEmpty())
            return {{}, error};
    }
    preview->segments_.append(reused);
    if (!reused.isEmpty() && reused.last().end < last) {
        if (const QString error = appendPart(reused.last().end, last); !error.isEmpty())
            return {{}, error};
    }
    preview->firstFrame_ = first;
    preview->endFrame_ = last;

    QList<QByteArray> encodedPaths;
    QList<ErTimelinePreviewChunk> chunks;
    for (const Segment &segment : preview->segments_)
        encodedPaths.append(segment.file.path.toUtf8());
    for (qsizetype i = 0; i < preview->segments_.size(); ++i) {
        const Segment &segment = preview->segments_[i];
        chunks.append({encodedPaths[i].constData(), segment.first, segment.end - segment.first,
                       segment.fingerprint.constData()});
    }
    GError *failure = nullptr;
    preview->project_.reset(er_timeline_preview_playback_project(project.get(), chunks.constData(),
        size_t(chunks.size()), cancel, &failure));
    const CoreError error(failure);
    if (!preview->project_)
        return {{}, error ? QString::fromUtf8(error->message) : QObject::tr("Could not open the rendered preview.")};
    if (!preview->sourcesCurrent(cancel) ||
        !std::all_of(preview->proxyInputs_.cbegin(), preview->proxyInputs_.cend(), [&](const Input &input) {
            return stamp(input.path, cancel) == input;
        }))
        return {{}, QObject::tr("The source media changed while the playback preview was rendering.")};
    return {std::move(preview), {}};
}

const ErProject *RenderedTimelinePreview::project() const { return project_.get(); }

bool RenderedTimelinePreview::covers(double start, double end) const
{
    if (!project_ || !std::isfinite(start) || !std::isfinite(end))
        return false;
    const double first = std::floor(start * project_->fps + 1e-7);
    const double last = std::round(end * project_->fps);
    return first >= double(firstFrame_) && last <= double(endFrame_) && first < last;
}

bool RenderedTimelinePreview::sourcesCurrent(GCancellable *cancel) const
{
    return !g_cancellable_is_cancelled(cancel) &&
        std::all_of(inputs_.cbegin(), inputs_.cend(), [&](const Input &old) { return stamp(old.path, cancel) == old; }) &&
        std::all_of(segments_.cbegin(), segments_.cend(), [&](const Segment &part) {
            return part.file.size >= 0 && stamp(part.file.path, cancel) == part.file;
        }) &&
        !g_cancellable_is_cancelled(cancel);
}
