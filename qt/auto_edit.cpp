#include "auto_edit.hpp"

extern "C" {
#include "project_internal.h"
}

#include <QSet>
#include <algorithm>
#include <cmath>
#include <limits>

namespace {
using namespace Qt::StringLiterals;
QString id(const char *s) { return QString::fromUtf8(s).toLower(); }
bool same(const char *a, const char *b) { return a && b && g_ascii_strcasecmp(a, b) == 0; }
double frames(double t, double fps) { return std::round(t * fps) / fps; }
double end(const ErClip &c) { return c.start + c.duration; }
bool stopped(GCancellable *c) { return c && g_cancellable_is_cancelled(c); }
bool picture(const ErProject &p, const ErClip &c)
{
    const auto *t = er_project_track(&p, c.track_id);
    const auto *a = er_project_asset(&p, c.asset_id);
    return t && t->kind == ER_VIDEO && c.kind == ER_CLIP_MEDIA && a && a->kind != ER_MEDIA_AUDIO;
}
double percentile(QList<double> v, double p)
{
    std::sort(v.begin(), v.end());
    return v.isEmpty() ? 0 : v[qsizetype((v.size() - 1) * p)];
}

struct Scored {
    const ErAsset *asset = nullptr;
    const ClipAnalysis *analysis = nullptr;
    QList<double> scores;
    QList<QPair<double, double>> picked;
};
double quality(const Scored &s, double from, double length, bool weighted = true)
{
    double sum = 0, worst = INFINITY;
    int count = 0;
    for (qsizetype i = 0; i < s.scores.size(); ++i) {
        const auto time = s.analysis->samples[i].time;
        if (s.asset->kind != ER_MEDIA_IMAGE && (time < from || time > from + length)) continue;
        sum += s.scores[i]; worst = std::min(worst, s.scores[i]); ++count;
    }
    return count ? (weighted ? 0.75 * sum / count + 0.25 * worst : sum / count) : -INFINITY;
}

// Swift scans every quarter/tenth second. A window score changes only when a
// measured frame enters or leaves it, or it clears a previously picked shot.
// Examine the first grid position of those runs, preserving Swift's earliest tie.
QList<double> candidates(const Scored &s, double from, double last, double length,
                          double step, double apart)
{
    if (last < from - 1e-8) return {};
    const qint64 maximum = qint64(std::floor((last - from + 1e-8) / step));
    QList<qint64> ticks{0};
    const auto add = [&](double at, bool after) {
        const auto k = after ? qint64(std::floor((at - from) / step)) + 1
                             : qint64(std::ceil((at - from) / step));
        if (k >= 0 && k <= maximum) ticks.append(k);
    };
    for (const auto &v : s.analysis->samples) {
        add(v.time - length, false);
        add(v.time, true);
    }
    for (const auto &v : s.picked) add(v.second + apart, false);
    std::sort(ticks.begin(), ticks.end());
    ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());
    QList<double> out;
    for (auto k : ticks) out.append(from + k * step);
    return out;
}
std::optional<QPair<double, double>> best(const Scored &s, double length,
                                         double from, double last, double step, double apart)
{
    if (s.asset->kind == ER_MEDIA_IMAGE)
        return s.picked.isEmpty() ? std::optional(QPair(0.0, s.scores.first())) : std::nullopt;
    std::optional<QPair<double, double>> found;
    for (const double at : candidates(s, from, last, length, step, apart)) {
        if (std::any_of(s.picked.begin(), s.picked.end(), [&](auto v) {
                return at + length + apart > v.first && at < v.second + apart;
            })) continue;
        const double q = quality(s, at, length);
        if (std::isfinite(q) && (!found || q > found->second)) found = QPair(at, q);
    }
    return found;
}
double exposure(const Scored &s, double from, double length)
{
    double sum = 0;
    int n = 0;
    for (const auto &v : s.analysis->samples)
        if (s.asset->kind == ER_MEDIA_IMAGE || (v.time >= from && v.time <= from + length)) { sum += v.luma; ++n; }
    return n ? std::round(std::clamp(std::log2(0.45 / std::max(0.05, sum / n)) * 0.5, -0.5, 0.5) * 10) / 10 : 0;
}
void setExposure(ErClip &clip, double value)
{
    if (std::abs(value) < 0.2) return;
    if (!clip.grade) {
        clip.grade = g_new(ErColorGrade, 1);
        *clip.grade = er_color_grade_default();
    }
    clip.grade->exposure = value;
}
QList<Scored> scored(const ErProject &p, const QHash<QString, ClipAnalysis> &analyses,
                     const QList<const ErAsset *> &assets)
{
    Q_UNUSED(p);
    QList<Scored> out;
    QList<FrameMeasure> all;
    for (const auto *a : assets) {
        const auto i = analyses.constFind(id(a->id));
        if (i != analyses.cend() && !i->samples.isEmpty()) {
            out.append({a, &i.value(), {}, {}});
            all.append(i->samples);
        }
    }
    const auto values = analysisScores(all);
    qsizetype offset = 0;
    for (auto &s : out) {
        s.scores = values.sliced(offset, s.analysis->samples.size());
        offset += s.scores.size();
    }
    return out;
}
struct Shot { int source; double from, length, exposure, gain = 0; bool dissolve = false; int beats; };

void build(AutoEditPlan &out, const QHash<QString, ClipAnalysis> &analyses,
           const QString &songId, const std::optional<MusicAnalysis> &music, GCancellable *cancel)
{
    auto &p = *out.project;
    QList<const ErAsset *> assets;
    for (guint i = 0; i < p.assets->len; ++i) {
        const auto *a = static_cast<const ErAsset *>(p.assets->pdata[i]);
        if (a->kind == ER_MEDIA_IMAGE || (a->kind == ER_MEDIA_VIDEO && a->duration >= 1)) assets.append(a);
    }
    auto sources = scored(p, analyses, assets);
    std::stable_sort(sources.begin(), sources.end(), [](const auto &a, const auto &b) {
        const auto &x = a.analysis->created, &y = b.analysis->created;
        return x.isValid() ? (!y.isValid() || x < y) : false;
    });
    if (sources.isEmpty()) { out.error = u"No readable video or photos to make a cut from."_s; return; }
    const auto *song = er_project_asset(&p, songId.toUtf8().constData());
    const bool withMusic = song && music && music->bpm > 0 && music->beats.size() > 4;
    const double period = withMusic ? 60 / music->bpm : 0;
    int longBeats = 4;
    if (withMusic) for (int b : {2, 4, 8, 16}) if (b * period >= 1.5) { longBeats = b; break; }
    const int shortBeats = withMusic && (longBeats / 2) * period >= 0.8 ? longBeats / 2 : longBeats;
    QList<double> all;
    double good = 0;
    for (const auto &s : sources) all.append(s.scores);
    const double floor = percentile(all, 0.3);
    for (const auto &s : sources) {
        const double step = s.scores.size() > 1 ? s.analysis->duration / s.scores.size() : 2.5;
        good += std::count_if(s.scores.begin(), s.scores.end(), [&](double q) { return q >= floor; }) * step;
    }
    double target = std::clamp(good * 0.5, 12.0, 40.0);
    if (withMusic) target = std::min(target, music->duration - 2);
    constexpr bool rhythm[]{true, false, false, true, true, false};
    constexpr double lengths[]{2.4, 1.8, 2.1, 2.8, 1.7, 2.2};
    QList<Shot> shots;
    double total = 0;
    for (int round = 0; total < target && !stopped(cancel); ++round) {
        int added = 0;
        for (qsizetype i = 0; i < sources.size() && total < target; ++i) {
            auto &s = sources[i];
            const double limit = std::min(s.analysis->duration, s.asset->duration);
            if (round > 0 && limit < 12) continue;
            const double apart = round > 0 ? 4.0 : 0.3;
            int beats = rhythm[shots.size() % 6] ? longBeats : shortBeats;
            double length = withMusic ? beats * period : lengths[shots.size() % 6];
            const auto window = [&](double n) { return limit >= n + 0.1 || s.asset->kind == ER_MEDIA_IMAGE
                ? best(s, n, 0.05, limit - n - 0.05, 0.25, apart) : std::nullopt; };
            auto found = window(length + 0.08);
            if (!found && (beats != shortBeats || !withMusic)) {
                beats = shortBeats;
                length = withMusic ? beats * period : 1.6;
                found = window(length + 0.08);
            }
            if (!found || found->second < (round == 0 || total < 18 ? percentile(all, 0.12) : floor) ||
                (!shots.isEmpty() && shots.last().source == i && sources.size() > 1)) continue;
            s.picked.append({found->first, found->first + length});
            shots.append({int(i), found->first, length, exposure(s, found->first, length), 0, false, beats});
            total += length; ++added;
        }
        if (!added) break;
    }
    if (stopped(cancel)) return;
    if (shots.isEmpty()) { out.error = u"No source moments were long enough to make a cut."_s; return; }
    const double unit = withMusic ? period : 0.25;
    bool grew = true;
    while (total + unit <= target + 0.05 && grew) {
        grew = false;
        for (auto &s : shots) {
            if (total + unit > target + 0.05) break;
            const auto &source = sources[s.source];
            if (source.asset->kind != ER_MEDIA_VIDEO || s.from + s.length + unit >
                std::min(source.asset->duration, source.analysis->duration) - 0.05) continue;
            const double last = s.from + s.length + unit;
            if (std::any_of(shots.begin(), shots.end(), [&](const auto &o) {
                    return &s != &o && s.source == o.source && last + 0.1 > o.from && o.from + o.length > s.from;
                })) continue;
            s.length += unit; ++s.beats; total += unit; grew = true;
        }
    }
    double songFrom = 0, songLength = 0, songFade = 0;
    if (withMusic) {
        int count = 0;
        for (const auto &s : shots) count += s.beats;
        const int extra = (4 - count % 4) % 4;
        auto &last = shots.last();
        if (extra) {
            const double needed = last.length + extra * period;
            const auto fits = [&](double at) {
                const auto *a = sources[last.source].asset;
                return a->kind == ER_MEDIA_IMAGE || (at >= 0 && at + needed <= a->duration - 0.05 &&
                    std::all_of(shots.begin(), shots.end(), [&](const auto &o) {
                        return &last == &o || last.source != o.source || at + needed + 0.1 <= o.from || at >= o.from + o.length + 0.1;
                    }));
            };
            if (fits(last.from)) last.beats += extra;
            else if (fits(last.from - (needed - last.length))) { last.from -= needed - last.length; last.beats += extra; }
            else if (last.beats > 4 - extra) last.beats -= 4 - extra;
            else if (last.beats == 4 - extra && shots.size() > 1) shots.removeLast();
        }
        count = 0;
        for (const auto &s : shots) count += s.beats;
        while (count + 2 >= music->beats.size() && shots.size() > 1) count -= shots.takeLast().beats;
        int first = music->barPhase;
        double bestScore = -INFINITY;
        for (int b = music->barPhase; b + count + 1 < music->beats.size() && b + count <= music->energy.size(); b += 4) {
            double mean = 0, before = 0, after = 0;
            for (int k = b; k < b + count; ++k) mean += music->energy[k];
            mean /= std::max(1, count);
            if (b >= 8) { for (int k = b - 8; k < b; ++k) before += music->energy[k]; before /= 8; }
            else before = mean;
            const int n = std::min(8, int(music->energy.size()) - b);
            for (int k = b; k < b + n; ++k) after += music->energy[k];
            after /= std::max(1, n);
            const double q = mean + 0.5 * std::max(0.0, after - before) - (b == music->barPhase && b < 4 ? 0.05 : 0);
            if (q > bestScore) { bestScore = q; first = b; }
        }
        if (first + count >= music->beats.size()) { out.error = u"The measured music grid is too short for the cut."_s; return; }
        int at = first;
        for (qsizetype i = 0; i < shots.size(); ++i) {
            auto &s = shots[i];
            s.length = music->beats[at + s.beats] - music->beats[at];
            s.dissolve = i > 0 && (at - first) % 16 == 0;
            s.gain = -16;
            at += s.beats;
        }
        songFrom = music->beats[first];
        const double tail = std::min(1.2, std::max(0.0, music->duration - music->beats[at]));
        songLength = music->beats[at] - songFrom + tail;
        songFade = tail + 0.6;
    } else for (qsizetype i = 0; i < shots.size(); ++i) shots[i].dissolve = i > 0 && i % 4 == 0;

    // Choreographer's completed state, without the macOS cursor-show staging.
    g_ptr_array_set_size(p.clips, 0);
    er_project_clear_range(&p);
    while (p.video_tracks->len < 2) er_project_add_track(&p, ER_VIDEO, nullptr);
    while (p.audio_tracks->len < (withMusic ? 3u : 2u)) er_project_add_track(&p, ER_AUDIO, nullptr);
    for (auto *tracks : {p.video_tracks, p.audio_tracks})
        for (guint i = 0; i < tracks->len; ++i) static_cast<ErTrack *>(tracks->pdata[i])->locked = FALSE;
    const auto *v = static_cast<const ErTrack *>(p.video_tracks->pdata[0]);
    const auto *a = static_cast<const ErTrack *>(p.audio_tracks->pdata[0]);
    GError *failure = nullptr;
    if (withMusic) {
        const auto *lane = static_cast<const ErTrack *>(p.audio_tracks->pdata[2]);
        auto *c = const_cast<ErClip *>(er_project_place_span(&p, song->id, lane->id, nullptr, 0,
            songFrom, frames(songLength, p.fps), &failure));
        if (c) { c->gain_db = -2; c->fade_in = 0.3; c->fade_out = std::min(songFade, songLength / 3); er_clip_clamp_fades(c); }
    }
    double time = 0;
    for (qsizetype i = 0; i < shots.size() && !failure && !stopped(cancel); ++i) {
        const auto &s = shots[i];
        const auto *source = sources[s.source].asset;
        const double start = frames(time, p.fps), length = std::max(1 / p.fps, frames(time + s.length, p.fps) - start);
        const double from = source->kind == ER_MEDIA_IMAGE ? 0 : std::max(0.0, std::min(s.from, source->duration - length - 0.02));
        if (source->kind == ER_MEDIA_VIDEO && from + length > source->duration + 1e-6) {
            out.error = u"A music-aligned shot would exceed its source."_s; return;
        }
        auto *clip = const_cast<ErClip *>(er_project_place_span(&p, source->id, v->id,
            source->has_audio ? a->id : nullptr, start, from, length, &failure));
        if (!clip) break;
        if (s.dissolve) { clip->transition_in = ER_TRANSITION_DISSOLVE; clip->transition_duration = 0.5; }
        if (i + 1 == shots.size()) clip->fade_out = 0.6;
        setExposure(*clip, s.exposure);
        er_clip_clamp_fades(clip);
        for (guint k = 0; clip->linked_id && k < p.clips->len; ++k) {
            auto *sound = static_cast<ErClip *>(p.clips->pdata[k]);
            if (sound == clip || !same(sound->linked_id, clip->linked_id)) continue;
            sound->gain_db = s.gain;
            if (i % 2 == 0) sound->fade_in = 0.2; else sound->fade_out = 0.25;
            er_clip_clamp_fades(sound);
        }
        time += s.length;
    }
    if (failure) { out.error = QString::fromUtf8(failure->message); g_error_free(failure); }
    else out.changed = true;
}

void improve(AutoEditPlan &out, const QHash<QString, ClipAnalysis> &analyses,
             const QString &songId, const std::optional<MusicAnalysis> &music, GCancellable *cancel)
{
    auto &p = *out.project;
    const ErTrack *main = nullptr;
    QList<ErClip *> shots;
    for (guint t = 0; t < p.video_tracks->len && !main; ++t) {
        const auto *track = static_cast<const ErTrack *>(p.video_tracks->pdata[t]);
        for (guint i = 0; i < p.clips->len; ++i) {
            auto *c = static_cast<ErClip *>(p.clips->pdata[i]);
            if (same(c->track_id, track->id) && picture(p, *c)) shots.append(c);
        }
        if (!shots.isEmpty()) main = track;
    }
    if (!main || main->locked) { out.notes.append(u"The main picture track is locked or empty; nothing changed."_s); return; }
    std::stable_sort(shots.begin(), shots.end(), [](auto *a, auto *b) { return a->start < b->start; });
    QList<const ErAsset *> assets;
    for (const auto *c : shots) assets.append(er_project_asset(&p, c->asset_id));
    const auto sources = scored(p, analyses, assets);
    const auto sourceFor = [&](const ErClip *c) -> const Scored * {
        for (const auto &s : sources) if (same(s.asset->id, c->asset_id)) return &s;
        return nullptr;
    };
    const auto q = [&](const ErClip *c) {
        const auto *s = sourceFor(c);
        const double v = s ? quality(*s, c->source_start, er_clip_source_length(c), false) : 0.5;
        return std::isfinite(v) ? v : 0.5;
    };
    QList<ErClip *> keep = shots;
    QSet<QString> drop;
    for (qsizetype i = 0; i < keep.size(); ++i) {
        for (qsizetype j = i + 1; j < keep.size();) {
            const auto *a = keep[i], *b = keep[j];
            const double la = er_clip_source_length(a), lb = er_clip_source_length(b);
            const double overlap = std::max(0.0, std::min(a->source_start + la, b->source_start + lb) - std::max(a->source_start, b->source_start));
            if (same(a->asset_id, b->asset_id) && (er_project_asset(&p, a->asset_id)->kind == ER_MEDIA_IMAGE || overlap / std::max(0.01, std::min(la, lb)) > 0.5)) {
                if (q(b) > q(a)) { drop.insert(id(a->id)); keep[i] = keep[j]; }
                else drop.insert(id(b->id));
                keep.removeAt(j);
            } else ++j;
        }
    }
    if (keep.size() > 4) {
        QList<double> values;
        for (auto *c : keep) values.append(q(c));
        const double floor = percentile(values, 0.15) - 0.05;
        QList<ErClip *> weak;
        for (auto *c : keep) if (q(c) < floor) weak.append(c);
        std::stable_sort(weak.begin(), weak.end(), [&](auto *a, auto *b) { return q(a) < q(b); });
        const auto n = std::min({weak.size(), keep.size() / 4, keep.size() - 4});
        for (qsizetype i = 0; i < n; ++i) { drop.insert(id(weak[i]->id)); keep.removeOne(weak[i]); }
    }
    std::stable_sort(keep.begin(), keep.end(), [](auto *a, auto *b) { return a->start < b->start; });
    ErClip *song = nullptr;
    for (guint i = 0; i < p.clips->len; ++i) {
        auto *c = static_cast<ErClip *>(p.clips->pdata[i]);
        const auto *t = er_project_track(&p, c->track_id);
        if (t->kind == ER_AUDIO && !c->linked_id && id(c->asset_id) == songId && (!song || c->duration > song->duration)) song = c;
    }
    double at = shots.first()->start;
    QString commonLook;
    QHash<QString, int> looks;
    for (auto *c : keep) if (c->grade && c->grade->look && *c->grade->look) {
        const QString name = QString::fromUtf8(c->grade->look);
        const int n = ++looks[name];
        if (commonLook.isEmpty() || n > looks.value(commonLook)) commonLook = name;
    }
    QSet<QString> keptLinks;
    for (qsizetype k = 0; k < keep.size() && !stopped(cancel); ++k) {
        auto *c = keep[k];
        const auto *source = sourceFor(c);
        double length = c->duration > 3.5 ? std::min(c->duration, std::max(2.5, std::min(4.5, c->duration * 0.6))) : c->duration;
        if (song && music && music->beats.size() > 8) {
            const double minLen = std::max(0.8, 120 / music->bpm);
            const bool last = k + 1 == keep.size();
            const auto *asset = er_project_asset(&p, c->asset_id);
            const double room = last ? (asset->kind == ER_MEDIA_IMAGE ? 3600 : std::max(c->duration, (asset->duration - c->source_start) / std::max(0.01, c->speed))) : c->duration;
            double distance = INFINITY, barDistance = INFINITY, pick = at + std::min(length, room), barPick = pick;
            for (qsizetype j = 0; j < music->beats.size(); ++j) {
                const double t = song->start + (music->beats[j] - song->source_start) / std::max(0.01, song->speed);
                if (t <= shots.first()->start + 0.2 || t < at + minLen - 1e-6 || t > at + room + 1e-6) continue;
                const double d = std::abs(t - at - length);
                if (d < distance) { distance = d; pick = t; }
                if ((j - music->barPhase) % 4 == 0 && d < barDistance) { barDistance = d; barPick = t; }
            }
            length = (last && std::isfinite(barDistance) ? barPick : pick) - at;
        }
        length = std::max(1 / p.fps, frames(length, p.fps));
        double from = c->source_start;
        const auto *asset = er_project_asset(&p, c->asset_id);
        // Retime envelopes and reverse/freeze sources must not be flattened by
        // a constant-speed source-window approximation. Their timing is retained.
        const bool complex = c->has_ramp || c->reversed || c->freeze;
        if (complex) length = c->duration;
        else if (source && asset->kind == ER_MEDIA_VIDEO && length < c->duration - 0.5 / p.fps) {
            const double span = length * c->speed;
            if (const auto w = best(*source, span, c->source_start, c->source_start + er_clip_source_length(c) - span, 0.1, 0))
                from = c->source_start + frames((w->first - c->source_start) / c->speed, p.fps) * c->speed;
        }
        const double oldStart = c->start, oldLength = c->duration, oldSource = c->source_start;
        if (c->linked_id) keptLinks.insert(id(c->linked_id));
        for (guint i = 0; i < p.clips->len; ++i) {
            auto *part = static_cast<ErClip *>(p.clips->pdata[i]);
            if (part != c && !same(c->linked_id, part->linked_id)) continue;
            if (er_project_track(&p, part->track_id)->locked) continue;
            const double delta = at - oldStart;
            if (std::abs(delta) > 0.5 / p.fps || std::abs(length - oldLength) > 0.5 / p.fps || std::abs(from - oldSource) > 1e-6) out.changed = true;
            part->start = std::max(0.0, frames(part->start + delta, p.fps));
            part->duration = std::max(1 / p.fps, frames(part->duration + length - oldLength, p.fps));
            if (!complex && asset->kind != ER_MEDIA_IMAGE) part->source_start = std::max(0.0, part->source_start + from - oldSource);
            er_clip_clamp_fades(part);
        }
        if (!commonLook.isEmpty() && (!c->grade || QString::fromUtf8(c->grade->look) != commonLook)) {
            if (!c->grade) {
                c->grade = g_new(ErColorGrade, 1);
                *c->grade = er_color_grade_default();
            }
            g_free(c->grade->look); c->grade->look = g_strdup(commonLook.toUtf8().constData()); out.changed = true;
        }
        if (source && (!c->grade || c->grade->exposure == 0)) {
            const double e = exposure(*source, oldSource, er_clip_source_length(c));
            if (std::abs(e) >= 0.2) { setExposure(*c, e); out.changed = true; }
        }
        at += length;
    }
    if (stopped(cancel)) return;
    // Duplicate titles and overlays past the new ending, never touching locked lanes.
    QList<ErClip *> titles;
    for (guint t = 0; t < p.video_tracks->len; ++t)
        for (guint i = 0; i < p.clips->len; ++i) {
            auto *c = static_cast<ErClip *>(p.clips->pdata[i]);
            if (c->kind == ER_CLIP_TEXT && same(c->track_id, static_cast<ErTrack *>(p.video_tracks->pdata[t])->id)) titles.append(c);
        }
    for (qsizetype i = 0; i < titles.size(); ++i) if (!drop.contains(id(titles[i]->id)))
        for (qsizetype j = i + 1; j < titles.size(); ++j) {
            auto *a = titles[i], *b = titles[j];
            if (!er_project_track(&p, b->track_id)->locked && g_strcmp0(a->text.string, b->text.string) == 0 && b->start < end(*a) && end(*b) > a->start) drop.insert(id(b->id));
        }
    QList<ErClip *> sounds;
    for (guint i = 0; i < p.clips->len; ++i) {
        auto *c = static_cast<ErClip *>(p.clips->pdata[i]);
        const auto *t = er_project_track(&p, c->track_id);
        if (t->locked) continue;
        if (t->kind == ER_VIDEO && t != main && !drop.contains(id(c->id))) {
            if (c->start >= at - 0.2) drop.insert(id(c->id));
            else if (end(*c) > at) { c->duration = at - c->start; er_clip_clamp_fades(c); out.changed = true; }
        }
        if (t->kind == ER_AUDIO && c->linked_id && keptLinks.contains(id(c->linked_id))) sounds.append(c);
    }
    if (song && !er_project_track(&p, song->track_id)->locked) {
        if (end(*song) > at && song->start < at) { song->duration = at - song->start; out.changed = true; }
        if (song->fade_out < 1.5) {
            const double fade = std::min(2.0, std::max(0.5, (std::min(end(*song), at) - song->start) * 0.15));
            if (std::abs(song->fade_out - fade) > 1e-6) { song->fade_out = fade; out.changed = true; }
            er_clip_clamp_fades(song);
        }
        for (auto *c : sounds) if (c->gain_db > -10) { c->gain_db = -16; out.changed = true; }
    } else if (!sounds.isEmpty()) {
        std::stable_sort(sounds.begin(), sounds.end(), [](auto *a, auto *b) { return a->start < b->start; });
        if (sounds.first()->fade_in < 0.2) { sounds.first()->fade_in = std::min(0.3, sounds.first()->duration); er_clip_clamp_fades(sounds.first()); out.changed = true; }
        if (sounds.last()->fade_out < 0.3) { sounds.last()->fade_out = std::min(0.6, sounds.last()->duration - sounds.last()->fade_in); er_clip_clamp_fades(sounds.last()); out.changed = true; }
    }
    QSet<QString> links;
    for (guint i = 0; i < p.clips->len; ++i) {
        const auto *c = static_cast<const ErClip *>(p.clips->pdata[i]);
        if (drop.contains(id(c->id)) && c->linked_id) links.insert(id(c->linked_id));
    }
    for (guint i = p.clips->len; i > 0;) {
        const auto *c = static_cast<const ErClip *>(p.clips->pdata[--i]);
        if (!er_project_track(&p, c->track_id)->locked && (drop.contains(id(c->id)) || (c->linked_id && links.contains(id(c->linked_id))))) {
            g_ptr_array_remove_index(p.clips, i); out.changed = true;
        }
    }
    er_project_sort_clips(&p);
}
} // namespace

bool autoEditHasPicture(const ErProject &p)
{
    for (guint i = 0; i < p.clips->len; ++i)
        if (picture(p, *static_cast<const ErClip *>(p.clips->pdata[i]))) return true;
    return false;
}

QString autoEditSong(const ErProject &p, bool improving)
{
    const ErAsset *song = nullptr;
    for (guint i = 0; i < p.assets->len; ++i) {
        const auto *a = static_cast<const ErAsset *>(p.assets->pdata[i]);
        if (a->kind != ER_MEDIA_AUDIO || a->duration < 8) continue;
        bool present = !improving;
        for (guint j = 0; improving && j < p.clips->len; ++j) {
            const auto *c = static_cast<const ErClip *>(p.clips->pdata[j]);
            if (!c->linked_id && same(c->asset_id, a->id)) { present = true; break; }
        }
        if (present && (!song || a->duration > song->duration)) song = a;
    }
    return song ? id(song->id) : QString{};
}

AutoEditPlan planAutoEdit(Project project, const QHash<QString, ClipAnalysis> &visuals,
                          const QString &songId, const std::optional<MusicAnalysis> &music,
                          GCancellable *cancel)
{
    AutoEditPlan out;
    out.project = std::move(project);
    out.improving = autoEditHasPicture(*out.project);
    if (!stopped(cancel)) {
        if (out.improving) improve(out, visuals, songId, music, cancel);
        else build(out, visuals, songId, music, cancel);
    }
    if (stopped(cancel)) { out.error = u"Auto edit was cancelled; no edits were applied."_s; out.changed = false; }
    return out;
}
