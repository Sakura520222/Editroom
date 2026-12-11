#include "editor.hpp"
#include "audio_analysis.hpp"
#include "media_watch.hpp"
#include "preview.hpp"
#include "scene_library.hpp"
#include "scrub_cache.hpp"
#include "source_preview.hpp"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QtConcurrentRun>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {

QString text(const char *value)
{
    return value ? QString::fromUtf8(value) : QString{};
}

QString nativePath(const QString &value)
{
    return value.isEmpty() ? QString{} : QDir::cleanPath(QDir::fromNativeSeparators(value));
}

QString pathKey(const QString &path)
{
#ifdef Q_OS_WIN
    return nativePath(path).toCaseFolded();
#else
    return nativePath(path);
#endif
}

QString localPath(const QUrl &file)
{
    return file.isLocalFile() && !file.toLocalFile().isEmpty() ? QFileInfo(file.toLocalFile()).absoluteFilePath() : QString{};
}

QString relativeUnder(const QString &root, const QString &file)
{
    const QByteArray encoded = file.toUtf8();
    const char *part = er_media_path_suffix(root.toUtf8().constData(), encoded.constData());
    QString relative = part ? QDir::fromNativeSeparators(QString::fromUtf8(part)) : QString{};
    if ((root.size() > 1 && root[1] == u':') || root.startsWith(QStringLiteral("\\\\")))
        relative.replace(u'\\', u'/');
    return relative;
}

bool sameMetadata(const ErAsset &left, const ErAsset &right)
{
    return nativePath(text(left.path)) == nativePath(text(right.path)) && left.kind == right.kind &&
        left.width == right.width && left.height == right.height && left.has_audio == right.has_audio &&
        std::abs(left.duration - right.duration) < 1e-7 && std::abs(left.fps - right.fps) < 1e-7 &&
        std::abs(left.audio_duration - right.audio_duration) < 1e-7;
}

struct Source {
    QString id;
    QString path;
    ErMediaKind kind;
};

MediaRepair probeRepair(const QUuid &document, const QList<Source> &sources, const QString &id,
                        const QString &folder, const QString &destination, bool reload)
{
    MediaRepair result;
    result.document = document;
    result.reload = reload;
    const auto probe = [&](const Source &source, const QString &path, bool required) {
        const QFileInfo before(path);
        if (!before.isFile() && !required)
            return;
        const auto modified = before.lastModified();
        const qint64 bytes = before.size();
        GError *failure = nullptr;
        std::shared_ptr<ErAsset> media(er_media_probe(path.toUtf8().constData(), &failure), AssetDeleter{});
        const CoreError error(failure);
        const QFileInfo after(path);
        if (!media || source.kind != media->kind || !after.isFile() ||
            after.size() != bytes || after.lastModified() != modified) {
            if (required)
                result.error = coreFailure(error.get(),
                    QObject::tr("The replacement has a different media type or changed while it was being checked."));
            return;
        }
        result.replacements.append({source.id, source.path, std::move(media), required});
    };

    auto selected = std::find_if(sources.cbegin(), sources.cend(), [&](const Source &entry) { return entry.id == id; });
    if (selected == sources.cend() && folder.isEmpty())
        return result;
    if (selected != sources.cend()) {
        probe(*selected, destination, true);
        if (!result.error.isEmpty() || reload)
            return result;
        if (!folder.isEmpty() && !QFileInfo(folder).isDir()) {
            const QString tail = relativeUnder(folder, selected->path);
            const QString replacement = nativePath(destination);
            if (!tail.isEmpty() && pathKey(replacement).endsWith(pathKey(u'/' + tail))) {
                const QString possibleRoot = replacement.left(replacement.size() - tail.size());
                if (QFileInfo(possibleRoot).isDir()) {
                    result.oldFolder = folder;
                    result.newFolder = nativePath(possibleRoot);
                }
            }
        }
    } else if (QFileInfo(destination).isDir()) {
        result.oldFolder = folder;
        result.newFolder = destination;
    } else {
        result.error = QObject::tr("The replacement folder is unavailable.");
        return result;
    }

    const QDir siblings = QFileInfo(destination).dir();
    for (const Source &source : sources) {
        if (source.id == id)
            continue;
        const QString tail = relativeUnder(result.oldFolder, source.path);
        if (!tail.isEmpty()) {
            const QString candidate = QDir(result.newFolder).filePath(tail);
            if (QFileInfo(candidate).isFile())
                probe(source, candidate, true);
        } else if (!id.isEmpty() && !QFileInfo(source.path).isFile()) {
            probe(source, siblings.filePath(QFileInfo(nativePath(source.path)).fileName()), false);
        }
        if (!result.error.isEmpty())
            break;
    }
    return result;
}

QVariantMap folderItem(const QString &path, bool linked, bool offline)
{
    const QString name = QFileInfo(nativePath(path)).fileName();
    return {{QStringLiteral("name"), name.isEmpty() ? nativePath(path) : name},
            {QStringLiteral("kind"), QStringLiteral("folder")}, {QStringLiteral("path"), nativePath(path)},
            {QStringLiteral("linked"), linked}, {QStringLiteral("offline"), offline}};
}

} // namespace

QVariantList EditorController::mediaFolders() const
{
    QVariantList rows;
    for (guint i = 0; i < m_project->folders->len; ++i) {
        const auto *folder = static_cast<const ErMediaFolder *>(m_project->folders->pdata[i]);
        const QString path = text(folder->path);
        rows.append(folderItem(path, true, m_unavailableFolders.contains(pathKey(path))));
    }
    return rows;
}

QVariantList EditorController::mediaEntries(const QString &folder, const QString &search) const
{
    QVariantList entries;
    const QString query = search.trimmed();
    const auto terms = sceneTerms(query);
    if (folder.isEmpty() && query.isEmpty())
        entries = mediaFolders();
    QSet<QString> children;
    for (const QVariant &value : assets()) {
        const QVariantMap asset = value.toMap();
        const QString path = asset.value(QStringLiteral("path")).toString();
        const QString name = asset.value(QStringLiteral("name")).toString();
        if (!query.isEmpty()) {
            if (name.contains(query, Qt::CaseInsensitive) ||
                (!terms.isEmpty() && sceneMatches(name, sceneEntry(path), terms, true)))
                entries.append(asset);
        } else if (folder.isEmpty()) {
            if (!er_project_linked_folder(m_project.get(), path.toUtf8().constData()))
                entries.append(asset);
        } else {
            const QString tail = relativeUnder(folder, path);
            if (tail.isEmpty())
                continue;
            const qsizetype separator = tail.indexOf(u'/');
            if (separator < 0) {
                entries.append(asset);
            } else {
                const QString child = QDir(folder).filePath(tail.left(separator));
                if (!children.contains(pathKey(child))) {
                    children.insert(pathKey(child));
                    entries.append(folderItem(child, false, m_unavailableFolders.contains(pathKey(folder))));
                }
            }
        }
    }
    std::stable_sort(entries.begin(), entries.end(), [](const QVariant &first, const QVariant &second) {
        const QVariantMap left = first.toMap(), right = second.toMap();
        const QString kind = QStringLiteral("kind");
        const bool leftFolder = left.value(kind).toString() == QStringLiteral("folder");
        const bool rightFolder = right.value(kind).toString() == QStringLiteral("folder");
        if (leftFolder != rightFolder)
            return leftFolder;
        const QString name = QStringLiteral("name");
        return QString::localeAwareCompare(left.value(name).toString(), right.value(name).toString()) < 0;
    });
    return entries;
}

quint64 EditorController::sceneIndexRevision() const { return m_scenes->revision(); }

const SceneEntry *EditorController::sceneEntry(const QString &path) const { return m_scenes->entry(path); }

QVariantMap EditorController::mediaForClip(const QString &id) const
{
    const auto *asset = er_project_asset_for_clip(m_project.get(), id.toUtf8().constData());
    if (!asset)
        return {};
    const QString path = nativePath(text(asset->path));
    const QString folder = er_project_linked_folder(m_project.get(), asset->path)
        ? QFileInfo(path).path() : QString{};
    return {{QStringLiteral("id"), text(asset->id)}, {QStringLiteral("folder"), folder}};
}

void EditorController::syncMediaWatch()
{
    QStringList folders, hidden;
    QHash<QString, QString> assets;
    QList<AnalysisSource> scenes;
    QSet<QString> roots;
    for (guint i = 0; i < m_project->folders->len; ++i) {
        const auto *folder = static_cast<const ErMediaFolder *>(m_project->folders->pdata[i]);
        folders.append(text(folder->path));
        roots.insert(pathKey(folders.last()));
    }
    for (guint i = 0; i < m_project->assets->len; ++i) {
        const auto *asset = static_cast<const ErAsset *>(m_project->assets->pdata[i]);
        assets.insert(text(asset->id), text(asset->path));
        if (asset->kind != ER_MEDIA_AUDIO)
            scenes.append({text(asset->path), asset->kind, asset->kind == ER_MEDIA_IMAGE ? 1.0 : asset->duration});
    }
    for (guint i = 0; i < m_project->hidden_media->len; ++i)
        hidden.append(text(static_cast<const char *>(m_project->hidden_media->pdata[i])));
    m_unavailableFolders.intersect(roots);
    m_unavailableAssets.removeIf([&](QHash<QString, QString>::iterator it) { return assets.value(it.key()) != it.value(); });
    m_mediaWatch->setSources(folders, assets, hidden);
    m_scenes->setSources(std::move(scenes));
}

void EditorController::refreshMedia()
{
    m_mediaWatch->refresh();
}

void EditorController::relinkMedia(const QString &id, const QUrl &replacement)
{
    const auto *asset = er_project_asset(m_project.get(), id.toUtf8().constData());
    if (!asset)
        return;
    const auto *folder = er_project_linked_folder(m_project.get(), asset->path);
    startMediaRepair(id, folder ? text(folder->path) : QString{}, localPath(replacement), false);
}

void EditorController::reloadMedia(const QString &id)
{
    const auto *asset = er_project_asset(m_project.get(), id.toUtf8().constData());
    if (asset)
        startMediaRepair(id, {}, text(asset->path), true);
}

void EditorController::relinkMediaFolder(const QString &path, const QUrl &folder)
{
    startMediaRepair({}, path, localPath(folder), false);
}

void EditorController::startMediaRepair(const QString &id, const QString &folder, const QString &destination, bool reload)
{
    if (m_importing || destination.isEmpty())
        return;
    QList<Source> sources;
    for (guint i = 0; i < m_project->assets->len; ++i) {
        const auto *asset = static_cast<const ErAsset *>(m_project->assets->pdata[i]);
        sources.append({text(asset->id), text(asset->path), asset->kind});
    }
    m_importing = true;
    Q_EMIT importingChanged();
    setStatus(reload ? tr("Checking media on disk…") : tr("Checking replacement media…"));
    m_mediaRepair.setFuture(QtConcurrent::run(probeRepair, m_documentToken, sources, id, folder, destination, reload));
}

void EditorController::finishMediaRepair()
{
    const MediaRepair result = m_mediaRepair.result();
    QString message = result.error;
    if (result.document != m_documentToken)
        message = tr("The original project is no longer open.");
    Project update;
    bool changed = false;
    if (message.isEmpty()) {
        update.reset(er_project_copy(m_project.get()));
        if (!result.oldFolder.isEmpty()) {
            GError *failure = nullptr;
            changed = er_project_relink_folder(update.get(), result.oldFolder.toUtf8().constData(),
                                               result.newFolder.toUtf8().constData(), &failure);
            const CoreError error(failure);
            if (error)
                message = coreFailure(error.get(), tr("Could not relink media."));
        }
        for (const MediaReplacement &replacement : result.replacements) {
            if (!message.isEmpty())
                break;
            const QByteArray id = replacement.id.toUtf8();
            const auto *original = er_project_asset(m_project.get(), id.constData());
            const auto *asset = er_project_asset(update.get(), id.constData());
            if (!original || !asset || pathKey(text(original->path)) != pathKey(replacement.originalPath)) {
                if (replacement.required)
                    message = tr("The media changed in the project while the replacement was being checked.");
                continue;
            }
            if (sameMetadata(*asset, *replacement.media))
                continue;
            GError *failure = nullptr;
            const bool applied = er_project_relink_asset(update.get(), id.constData(), replacement.media.get(), &failure);
            const CoreError error(failure);
            if (applied)
                changed = true;
            else if (replacement.required)
                message = coreFailure(error.get(), tr("Could not relink media."));
        }
    }
    if (message.isEmpty()) {
        bool availabilityChanged = false;
        QStringList changedWaveforms;
        for (const MediaReplacement &replacement : result.replacements) {
            changedWaveforms.append(replacement.originalPath);
            if (m_scrubCache)
                m_scrubCache->invalidate(replacement.originalPath);
            const auto *relinked = er_project_asset(update.get(), replacement.id.toUtf8().constData());
            if (relinked && sameMetadata(*relinked, *replacement.media)) {
                availabilityChanged |= m_unavailableAssets.remove(replacement.id);
                if (m_sourcePreview && m_sourcePreview->active() && replacement.id == m_sourcePreview->assetId())
                    m_sourcePreview->close();
            }
        }
        m_audioAnalysis->invalidate(changedWaveforms);
        m_scenes->invalidate(changedWaveforms);
        if (changed) {
            if (result.reload) {
                commitMediaUpdate(std::move(update), false, tr("Media reloaded"));
            } else {
                m_project = std::move(update);
                commitLibraryChange(tr("Media relinked"), result.oldFolder.isEmpty());
            }
        } else if (!result.reload && result.oldFolder.isEmpty()) {
            commitLibraryChange(tr("Media path is unchanged"), true);
        } else {
            invalidatePlaybackPreview();
            invalidateScrubAudio();
            ++m_modelGeneration;
            m_previewSnapshot.reset();
            if (availabilityChanged)
                Q_EMIT modelsChanged();
            requestPreview();
            setStatus(result.reload ? tr("Media reloaded") : tr("Media path is unchanged"));
        }
        m_mediaWatch->refresh();
    } else {
        setStatus(message);
    }
    finishImportChain();
}

void EditorController::applyMediaChanges()
{
    if (!m_foreground)
        return;
    const auto changes = m_mediaWatch->pendingChanges();
    if (changes.isEmpty()) {
        prepareScrubAudio();
        return;
    }
    if (m_audioScrubbing)
        invalidateScrubAudio();
    if (m_importing || m_scrubbing)
        return;
    using Kind = QtMediaChange::Kind;
    if (m_playing) {
        if ((m_renderedPlayback || m_renderCancel) && std::any_of(changes.cbegin(), changes.cend(), [this](const auto &change) {
                return change.kind == Kind::FolderMoved || change.kind == Kind::FolderMissing ||
                    (!change.assetId.isEmpty() &&
                     er_project_asset_clip_count(m_project.get(), change.assetId.toUtf8().constData()) != 0);
            })) {
            const bool restart = m_playbackProxiesEnabled && bool(m_renderedPlayback);
            invalidatePlaybackPreview();
            if (restart) {
                ++m_modelGeneration;
                m_previewSnapshot.reset();
                requestPreview();
            }
        }
        return;
    }
    Project update(er_project_copy(m_project.get()));
    bool changed = false;
    bool refreshPreview = false;
    QStringList changedWaveforms;
    const auto unavailableBefore = m_unavailableAssets;
    const auto foldersBefore = m_unavailableFolders;
    for (const QtMediaChange &change : changes) {
        if (change.kind == Kind::FolderMoved) {
            changed |= er_project_relink_folder(update.get(), change.oldPath.toUtf8().constData(),
                                                change.path.toUtf8().constData(), nullptr);
        } else if (change.kind == Kind::FolderMissing) {
            m_unavailableFolders.insert(pathKey(change.oldPath));
        } else if (change.kind == Kind::FolderAvailable) {
            m_unavailableFolders.remove(pathKey(change.path));
        }
    }
    for (const QtMediaChange &change : changes) {
        if (m_sourcePreview && m_sourcePreview->active() &&
            ((!change.assetId.isEmpty() && change.assetId == m_sourcePreview->assetId()) ||
             (change.kind == Kind::FolderMoved &&
              !relativeUnder(change.oldPath, m_sourcePreview->assetPath()).isEmpty()))) {
            m_sourcePreview->close();
        }
        if (change.kind == Kind::Added && change.media) {
            const QByteArray path = change.path.toUtf8();
            if (!er_project_linked_folder(update.get(), path.constData()) ||
                er_project_path_hidden(update.get(), path.constData()))
                continue;
            const guint before = update->assets->len;
            er_project_add_asset(update.get(), change.media.get(), nullptr);
            if (before != update->assets->len) {
                changed = true;
            }
        } else if (!change.assetId.isEmpty()) {
            const QByteArray id = change.assetId.toUtf8();
            const auto *asset = er_project_asset(update.get(), id.constData());
            if (!asset)
                continue;
            const QString actual = text(asset->path);
            if (pathKey(actual) != pathKey(change.oldPath) && pathKey(actual) != pathKey(change.path))
                continue;
            refreshPreview = true;
            changedWaveforms.append(actual);
            if (m_scrubCache)
                m_scrubCache->invalidate(change.oldPath);
            if (!change.media) {
                m_unavailableAssets.insert(change.assetId, actual);
            } else if (sameMetadata(*asset, *change.media)) {
                m_unavailableAssets.remove(change.assetId);
            } else if (er_project_relink_asset(update.get(), id.constData(), change.media.get(), nullptr)) {
                m_unavailableAssets.remove(change.assetId);
                changed = true;
            } else {
                m_unavailableAssets.insert(change.assetId, actual);
            }
        }
    }
    m_mediaWatch->acknowledge(changes);
    m_audioAnalysis->invalidate(changedWaveforms);
    m_scenes->invalidate(changedWaveforms);
    if (changed) {
        commitMediaUpdate(std::move(update), false, tr("Media updated from disk"));
    } else {
        if (m_unavailableAssets != unavailableBefore || m_unavailableFolders != foldersBefore)
            Q_EMIT modelsChanged();
        if (refreshPreview) {
            invalidatePlaybackPreview();
            if (m_hasFrame && m_unavailableAssets != unavailableBefore) {
                m_preview->setFrame({});
                m_hasFrame = m_proxyFrame = m_renderedFrame = false;
                Q_EMIT previewChanged();
            }
            ++m_modelGeneration;
            m_previewSnapshot.reset();
            requestPreview();
        }
    }
    prepareScrubAudio();
}

int EditorController::mediaUses(const QString &id, const QString &folder) const
{
    if (!id.isEmpty())
        return int(er_project_asset_clip_count(m_project.get(), id.toUtf8().constData()));
    int uses = 0;
    for (guint i = 0; i < m_project->assets->len; ++i) {
        const auto *asset = static_cast<const ErAsset *>(m_project->assets->pdata[i]);
        if (!relativeUnder(folder, text(asset->path)).isEmpty())
            uses += int(er_project_asset_clip_count(m_project.get(), asset->id));
    }
    return uses;
}

void EditorController::removeMedia(const QString &id, const QString &folder)
{
    if (m_importing || (id.isEmpty() && folder.isEmpty()))
        return;
    mutate(tr("Media removed from project"), [&](GError **error) {
        return id.isEmpty() ? er_project_remove_media_folder(m_project.get(), folder.toUtf8().constData(), error)
                            : er_project_remove_asset(m_project.get(), id.toUtf8().constData(), error);
    });
}

void EditorController::revealMedia(const QString &path) const
{
    const QFileInfo file(nativePath(path));
    if (file.isFile()) {
#ifdef Q_OS_WIN
        QProcess::startDetached(QStringLiteral("explorer.exe"),
            {QStringLiteral("/select,"), QDir::toNativeSeparators(file.absoluteFilePath())});
        return;
#elif defined(Q_OS_MACOS)
        QProcess::startDetached(QStringLiteral("/usr/bin/open"), {QStringLiteral("-R"), file.absoluteFilePath()});
        return;
#endif
    }
    const QString directory = file.isDir() ? file.absoluteFilePath() : file.absolutePath();
    if (QFileInfo(directory).isDir())
        QDesktopServices::openUrl(QUrl::fromLocalFile(directory));
}
