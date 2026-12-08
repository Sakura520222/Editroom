#include "editor.hpp"

#include <cmath>

namespace {
struct TrackFlag {
    const char *name;
    ErTrackFlag flag;
    gboolean ErTrack::*member;
};
constexpr TrackFlag trackFlags[] = {
    {"hidden", ER_TRACK_HIDDEN, &ErTrack::hidden},
    {"muted", ER_TRACK_MUTED, &ErTrack::muted},
    {"solo", ER_TRACK_SOLO, &ErTrack::solo},
    {"locked", ER_TRACK_LOCKED, &ErTrack::locked},
};
} // namespace

bool EditorController::canPaste() const
{
    return bool(m_clipboard->contents);
}

void EditorController::copySelection(bool cut)
{
    if (m_selectedClip.isEmpty() || m_importing)
        return;
    const QByteArray id = m_selectedClip.toUtf8();
    const ErClip *clip = er_project_clip(m_project.get(), id.constData());
    const ErTrack *track = clip ? er_project_track(m_project.get(), clip->track_id) : nullptr;
    if (!track || track->locked)
        return;
    const char *selection[] = {id.constData()};
    if (cut) {
        bool copied = false;
        mutate(tr("Clip cut"), [&](GError **) {
            ClipClipboard contents(er_clipboard_cut(m_project.get(), selection, G_N_ELEMENTS(selection)));
            if (!contents)
                return false;
            m_clipboard->contents = std::move(contents);
            copied = true;
            return true;
        });
        if (!copied)
            return;
    } else {
        ClipClipboard contents(er_clipboard_copy(m_project.get(), selection, G_N_ELEMENTS(selection)));
        if (!contents)
            return;
        m_clipboard->contents = std::move(contents);
        setStatus(tr("Clip copied"));
    }
    m_clipboard->origin = m_documentToken;
    Q_EMIT m_clipboard->changed();
}

void EditorController::pasteAtPlayhead()
{
    if (!m_clipboard->contents || m_importing)
        return;
    mutate(tr("Clips pasted"), [this](GError **error) {
        double end = m_time;
        std::unique_ptr<GPtrArray, decltype(&g_ptr_array_unref)> pasted(
            er_clipboard_paste(m_clipboard->contents.get(), m_project.get(),
                m_clipboard->origin == m_documentToken, frameTime(m_time), &end, error), g_ptr_array_unref);
        if (!pasted || !pasted->len)
            return false;
        m_selectedClip = QString::fromUtf8(static_cast<const char *>(pasted->pdata[0]));
        setTime(end);
        return true;
    });
}

void EditorController::rippleDelete()
{
    if (m_selectedClip.isEmpty())
        return;
    mutate(tr("Clip ripple deleted"), [this](GError **error) {
        return er_project_ripple_delete(m_project.get(), m_selectedClip.toUtf8().constData(), error);
    });
}

void EditorController::rippleTrim(bool trimStart)
{
    const QByteArray id = m_selectedClip.toUtf8();
    const double cut = frameTime(m_time);
    if (!er_project_can_ripple_trim(m_project.get(), id.constData(), cut, trimStart)) {
        setStatus(tr("No unlocked clip crosses the playhead."));
        return;
    }
    mutate(trimStart ? tr("Ripple trimmed to start") : tr("Ripple trimmed to end"), [&](GError **) {
        double playhead = cut;
        const bool changed = er_project_ripple_trim(m_project.get(), id.constData(), cut, trimStart, &playhead);
        if (changed)
            setTime(playhead);
        return changed;
    });
}

void EditorController::closeGap(const QString &trackId)
{
    const QByteArray id = trackId.toUtf8();
    const ErTrack *track = er_project_track(m_project.get(), id.constData());
    if (!track || track->locked)
        return;
    if (!er_project_gap_at(m_project.get(), id.constData(), m_time, nullptr, nullptr)) {
        setStatus(tr("No closable gap at the playhead on this track."));
        return;
    }
    mutate(tr("Gap closed"), [&](GError **) {
        return er_project_close_gap(m_project.get(), id.constData(), m_time);
    });
}

void EditorController::closeAllGaps(const QString &trackId)
{
    const QByteArray id = trackId.toUtf8();
    mutate(tr("Gaps closed"), [&](GError **) {
        return er_project_close_all_gaps(m_project.get(), id.isEmpty() ? nullptr : id.constData());
    });
}

void EditorController::detachAudio()
{
    const QByteArray id = m_selectedClip.toUtf8();
    const ErClip *clip = er_project_clip(m_project.get(), id.constData());
    const ErTrack *track = clip ? er_project_track(m_project.get(), clip->track_id) : nullptr;
    if (!track || track->locked || !clip->linked_id)
        return;
    mutate(tr("Audio detached"), [&](GError **) {
        return er_project_detach_audio(m_project.get(), id.constData());
    });
}

void EditorController::setTrackFlag(const QString &trackId, const QString &name, bool enabled)
{
    const QByteArray id = trackId.toUtf8();
    const ErTrack *track = er_project_track(m_project.get(), id.constData());
    if (!track)
        return;
    for (const TrackFlag &property : trackFlags) {
        if (name != QLatin1StringView(property.name))
            continue;
        if (bool(track->*(property.member)) != enabled)
            mutate(tr("Track settings updated"), [&](GError **error) {
                return er_project_set_track_flag(m_project.get(), id.constData(), property.flag, enabled, error);
            });
        return;
    }
}

void EditorController::setTrackGain(const QString &trackId, double db)
{
    const QByteArray id = trackId.toUtf8();
    const ErTrack *track = er_project_track(m_project.get(), id.constData());
    if (!track || track->locked || !std::isfinite(db) || track->gain_db == db)
        return;
    mutate(tr("Track gain updated"), [&](GError **error) {
        return er_project_set_track_gain(m_project.get(), id.constData(), db, error);
    });
}

bool EditorController::setTrackDucking(const QString &trackId, const QString &keyTrackId, double db)
{
    if (m_importing)
        return false;
    const QByteArray id = trackId.toUtf8(), key = keyTrackId.toUtf8();
    const ErTrack *track = er_project_track(m_project.get(), id.constData());
    if (!track || track->kind != ER_AUDIO || track->locked || !std::isfinite(db))
        return false;
    const char *under = key.isEmpty() ? nullptr : key.constData();
    if (g_strcmp0(track->duck_under, under) == 0 && track->duck_db == db)
        return true;
    bool applied = false;
    mutate(tr("Track ducking updated"), [&](GError **error) {
        applied = er_project_set_track_duck(m_project.get(), id.constData(), under, db, error);
        return applied;
    });
    return applied;
}

void EditorController::moveTrack(const QString &trackId, bool up)
{
    const QByteArray id = trackId.toUtf8();
    const ErTrack *track = er_project_track(m_project.get(), id.constData());
    if (!track || track->locked)
        return;
    GPtrArray *tracks = track->kind == ER_VIDEO ? m_project->video_tracks : m_project->audio_tracks;
    guint index;
    if (!g_ptr_array_find(tracks, track, &index))
        return;
    const int direction = (track->kind == ER_VIDEO) == up ? 1 : -1;
    const qint64 target = qint64(index) + direction;
    if (target >= 0 && target < tracks->len)
        mutate(tr("Track moved"), [&](GError **error) {
            return er_project_reorder_track(m_project.get(), id.constData(), guint(target), error);
        });
}

void EditorController::removeTrack(const QString &trackId)
{
    const QByteArray id = trackId.toUtf8();
    const ErTrack *track = er_project_track(m_project.get(), id.constData());
    if (!track || track->locked)
        return;
    mutate(tr("Track removed"), [&](GError **error) {
        return er_project_remove_track(m_project.get(), id.constData(), error);
    });
}
