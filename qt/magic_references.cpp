#include "magic_references.hpp"

extern "C" {
#include "media_library.h"
#include "project_internal.h"
}

#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <utility>

namespace {
using namespace Qt::StringLiterals;

struct Reference {
    QString name;
    QJsonObject data;
    bool suggest = true;
};

struct Folder {
    QString name;
    QJsonArray all, direct;
};

QString text(const char *s) { return QString::fromUtf8(s ? s : ""); }

QJsonObject clipReference(const ErClip &clip)
{
    return {{u"kind"_s, u"clip"_s}, {u"clip_id"_s, text(clip.id)}, {u"asset_id"_s, text(clip.asset_id)},
            {u"track_id"_s, text(clip.track_id)}, {u"start"_s, clip.start}, {u"end"_s, clip.start + clip.duration}};
}

QString uniqueLabel(const QString &name, QHash<QString, int> &seen)
{
    const int count = ++seen[name.toCaseFolded()];
    return count == 1 ? name : name + u'·' + QString::number(count);
}

QList<Reference> references(const ErProject &project, bool directOnly)
{
    QList<Reference> result{{u"@playhead"_s, {{u"kind"_s, u"playhead"_s}}},
                            {u"@selected"_s, {{u"kind"_s, u"selected"_s}}},
                            {u"@in-out"_s, {{u"kind"_s, u"range"_s}}}};
    QMap<QString, Folder> folders;
    for (guint i = 0; i < project.assets->len; ++i) {
        const auto &asset = *static_cast<const ErAsset *>(project.assets->pdata[i]);
        const auto name = text(asset.name);
        if (!name.isEmpty()) {
            const QJsonObject data{{u"kind"_s, u"asset"_s}, {u"asset_id"_s, text(asset.id)}, {u"name"_s, name}};
            for (const auto &alias : {name, QFileInfo(name).completeBaseName()}) {
                if (alias.isEmpty())
                    continue;
                result.append({u"@"_s + alias, data, false});
                result.append({u"@media:"_s + alias, data, alias == name});
                if (alias == name && QFileInfo(name).completeBaseName() == name)
                    break;
            }
        }
        const auto *root = er_project_linked_folder(&project, asset.path);
        if (!root)
            continue;
        auto path = QDir::fromNativeSeparators(text(root->path));
        auto &folder = folders[path];
        folder.name = QFileInfo(path).fileName();
        if (folder.name.isEmpty())
            folder.name = path;
        const auto relative = QDir::fromNativeSeparators(text(er_media_path_suffix(root->path, asset.path)));
        const auto parts = relative.split(u'/', Qt::SkipEmptyParts);
        for (qsizetype part = 0; part < parts.size(); ++part) {
            auto &entry = folders[path];
            entry.all.append(text(asset.id));
            if (part == parts.size() - 1) {
                entry.direct.append(text(asset.id));
            } else {
                if (!path.endsWith(u'/'))
                    path += u'/';
                path += parts[part];
                folders[path].name = parts[part];
            }
        }
    }
    QHash<QString, int> folderNames, folderLabels;
    for (const auto &entry : std::as_const(folders))
        ++folderNames[entry.name.toCaseFolded()];
    for (auto it = folders.cbegin(); it != folders.cend(); ++it) {
        const auto &entry = it.value();
        const auto path = QFileInfo(it.key());
        const auto label = uniqueLabel(folderNames[entry.name.toCaseFolded()] > 1
            ? QFileInfo(path.path()).fileName() + u" / "_s + entry.name : entry.name, folderLabels);
        const auto addFolder = [&](bool only, bool explicitOnly) {
            result.append({u"@folder:"_s + label + (explicitOnly ? u":only"_s : QString{}),
                {{u"kind"_s, u"folder"_s}, {u"name"_s, label}, {u"direct"_s, only},
                 {u"asset_ids"_s, only ? entry.direct : entry.all}},
                !explicitOnly || entry.direct.size() < entry.all.size()});
        };
        addFolder(directOnly, false);
        addFolder(true, true);
    }

    QList<const ErClip *> clips;
    QSet<QString> videoLinks;
    QHash<QString, guint> trackOrder;
    for (guint i = 0; i < project.video_tracks->len; ++i)
        trackOrder.insert(text(static_cast<const ErTrack *>(project.video_tracks->pdata[i])->id), project.video_tracks->len - i);
    for (guint i = 0; i < project.audio_tracks->len; ++i)
        trackOrder.insert(text(static_cast<const ErTrack *>(project.audio_tracks->pdata[i])->id), project.video_tracks->len + i + 1);
    for (guint i = 0; i < project.clips->len; ++i) {
        const auto *clip = static_cast<const ErClip *>(project.clips->pdata[i]);
        clips.append(clip);
        const auto *track = er_project_track(&project, clip->track_id);
        if (clip->linked_id && track && track->kind == ER_VIDEO)
            videoLinks.insert(text(clip->linked_id));
    }
    std::stable_sort(clips.begin(), clips.end(), [&](const ErClip *a, const ErClip *b) {
        return a->start == b->start ? trackOrder.value(text(a->track_id)) < trackOrder.value(text(b->track_id))
                                   : a->start < b->start;
    });
    QHash<QString, int> clipNames;
    for (const auto *clip : clips) {
        const auto *track = er_project_track(&project, clip->track_id);
        if (track && track->kind == ER_AUDIO && videoLinks.contains(text(clip->linked_id)))
            continue;
        const auto *asset = er_project_asset(&project, clip->asset_id);
        auto name = asset ? text(asset->name) : clip->kind == ER_CLIP_TEXT ? text(clip->text.string).trimmed() : u"Color"_s;
        if (clip->kind == ER_CLIP_TEXT && name.size() > 24)
            name = name.left(22).trimmed() + u'…';
        if (!name.isEmpty()) {
            const auto label = uniqueLabel(name, clipNames);
            result.append({u"@clip:"_s + label, clipReference(*clip)});
        }
    }
    QList<const ErMarker *> markers;
    for (guint i = 0; i < project.markers->len; ++i)
        markers.append(static_cast<const ErMarker *>(project.markers->pdata[i]));
    std::stable_sort(markers.begin(), markers.end(), [](const ErMarker *a, const ErMarker *b) { return a->time < b->time; });
    QHash<QString, int> markerNames;
    for (const auto *marker : markers) {
        const auto name = text(marker->name).trimmed();
        if (name.isEmpty())
            continue;
        const auto label = uniqueLabel(name, markerNames);
        const QJsonObject data{{u"kind"_s, u"marker"_s}, {u"marker_id"_s, text(marker->id)}, {u"seconds"_s, marker->time}};
        result.append({u"@marker:"_s + label, data});
        result.append({u"@"_s + label, data, false});
    }
    return result;
}

bool wordChar(QChar c) { return c.isLetterOrNumber() || c.isMark() || c == u'_'; }

bool endsName(QStringView request, qsizetype end)
{
    return end == request.size() || (!wordChar(request[end]) && request[end] != u'·' &&
                                    !request.mid(end).startsWith(u":only", Qt::CaseInsensitive));
}

constexpr auto clockPattern = uR"((?:[0-9]{1,2}:[0-9]{2}:[0-9]{2}[;:][0-9]{2}|(?:[0-9]{1,2}:)?[0-9]{1,3}:[0-9]{2}(?:\.[0-9]+)?))";
constexpr auto secondsPattern = uR"([0-9]+(?:\.[0-9]+)?\s*(?:seconds?|secs?|s)\b)";

double clockSeconds(QString time, double fps)
{
    if (!time.contains(u':')) {
        time.remove(QRegularExpression(u"[a-z\\s]+"_s, QRegularExpression::CaseInsensitiveOption));
        return time.toDouble();
    }
    const auto fields = time.replace(u';', u':').split(u':');
    const qsizetype secondsEnd = std::min<qsizetype>(3, fields.size());
    double value = 0;
    for (qsizetype i = 0; i < secondsEnd; ++i)
        value = value * 60 + fields[i].toDouble();
    return fields.size() == 4 ? value + fields[3].toDouble() / std::max(1.0, fps) : value;
}
} // namespace

QStringList magicReferenceChoices(const ErProject &project, const QString &prefix)
{
    QStringList result;
    for (const auto &reference : references(project, false))
        if (reference.suggest && reference.name.startsWith(prefix, Qt::CaseInsensitive))
            result.append(reference.name);
    result.removeDuplicates();
    return result;
}

QJsonArray magicReferences(const ErProject &project, const QString &request, double playhead, const QString &selectedClip)
{
    const auto normalized = QString(request).replace(u'-', u' ').replace(u"sub folder"_s, u"subfolder"_s);
    static const QRegularExpression direct(u"directly in|top level|only (?:in )?(?:this|the) folder|"
                                           u"just (?:in )?(?:this|the) folder|(?:exclude|skip|ignore|without|no|not the) subfolder"_s,
                                           QRegularExpression::CaseInsensitiveOption);
    auto pool = references(project, direct.match(normalized).hasMatch());
    std::stable_sort(pool.begin(), pool.end(), [](const Reference &a, const Reference &b) { return a.name.size() > b.name.size(); });
    static const QRegularExpression clock(u"@"_s + QString(clockPattern) + u"(?![0-9:])"_s);
    QJsonArray result;
    for (qsizetype at = request.indexOf(u'@'); at >= 0; at = request.indexOf(u'@', at + 1)) {
        if (at > 0 && wordChar(request[at - 1]))
            continue;
        const auto rest = QStringView(request).mid(at);
        const auto found = std::find_if(pool.begin(), pool.end(), [&](const auto &ref) {
            return rest.startsWith(ref.name, Qt::CaseInsensitive) && endsName(rest, ref.name.size());
        });
        auto length = found == pool.end() ? 0 : found->name.size();
        auto data = found == pool.end() ? QJsonObject{} : found->data;
        if (!length) {
            const auto m = clock.match(request, at, QRegularExpression::NormalMatch, QRegularExpression::AnchorAtOffsetMatchOption);
            if (!m.hasMatch() || !endsName(rest, m.capturedLength()))
                continue;
            length = m.capturedLength();
            data = {{u"kind"_s, u"time"_s}, {u"seconds"_s, clockSeconds(m.captured().mid(1), project.fps)}};
        } else if (found->name == u"@playhead") {
            data.insert(u"seconds"_s, playhead);
        } else if (found->name == u"@in-out") {
            double first, last;
            if (er_project_range(&project, &first, &last)) {
                data.insert(u"start"_s, first);
                data.insert(u"end"_s, last);
            } else {
                data.insert(u"available"_s, false);
            }
        } else if (found->name == u"@selected") {
            QJsonArray selection;
            if (const auto *clip = er_project_clip(&project, selectedClip.toUtf8().constData())) {
                selection.append(clipReference(*clip));
                for (guint i = 0; clip->linked_id && i < project.clips->len; ++i) {
                    const auto *linked = static_cast<const ErClip *>(project.clips->pdata[i]);
                    if (linked != clip && g_strcmp0(linked->linked_id, clip->linked_id) == 0)
                        selection.append(clipReference(*linked));
                }
            }
            data.insert(u"clips"_s, selection);
        }
        data.insert(u"reference"_s, rest.first(length).toString());
        result.append(data);
        at += length - 1;
    }
    const auto clockText = QString(clockPattern), secondsText = QString(secondsPattern);
    const auto time = u"("_s + clockText + u"|" + secondsText + u")";
    static const QRegularExpression span(u"(?<![\\p{L}\\d:.])(?:(between|from)\\s+)?"
        + time + u"\\s*(?:and|to|through|until|till|[-–—])\\s*"_s + time + u"(?![\\d:])"_s,
        QRegularExpression::CaseInsensitiveOption);
    for (const auto &m : span.globalMatch(request)) {
        if (m.captured(1).isEmpty() && (!m.captured(2).contains(u':') || !m.captured(3).contains(u':')))
            continue;
        const auto start = clockSeconds(m.captured(2), project.fps), end = clockSeconds(m.captured(3), project.fps);
        if (start < end)
            result.append(QJsonObject{{u"kind"_s, u"span"_s}, {u"reference"_s, m.captured()}, {u"start"_s, start}, {u"end"_s, end}});
    }
    return result;
}
