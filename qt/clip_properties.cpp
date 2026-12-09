#include "editor.hpp"

#include <QColor>
#include <QUrl>
#include <algorithm>
#include <array>
#include <cmath>

namespace {
const auto fadeInKey = QStringLiteral("fadeIn");
const auto fadeOutKey = QStringLiteral("fadeOut");
const auto fadeInCurveKey = QStringLiteral("fadeInCurve");
const auto fadeOutCurveKey = QStringLiteral("fadeOutCurve");
const auto speedKey = QStringLiteral("speed");
const auto rampKey = QStringLiteral("ramp");
const auto gainKey = QStringLiteral("gainDb");
const auto styleKey = QStringLiteral("style");
const auto transitionKey = QStringLiteral("transition");
const auto transitionDurationKey = QStringLiteral("transitionDuration");
const auto colorKey = QStringLiteral("color");
const auto transformKey = QStringLiteral("transform");
const auto gradeKey = QStringLiteral("grade");
const auto effectsKey = QStringLiteral("effects");
const QString wheelNames[] = {QStringLiteral("shadows"), QStringLiteral("midtones"), QStringLiteral("highlights")};

QColor displayColor(ErColor color)
{
    return QColor::fromRgbF(color.r, color.g, color.b, color.a);
}

ErColor coreColor(const QColor &color)
{
    return {color.redF(), color.greenF(), color.blueF(), color.alphaF()};
}

bool retimeable(const ErProject *project, const ErClip *clip)
{
    const ErAsset *asset = er_project_asset(project, clip->asset_id);
    return asset && asset->kind != ER_MEDIA_IMAGE && !clip->freeze;
}

QVariantMap motionValues(const ErTransformMotion &motion)
{
    return {
        {QStringLiteral("mode"), int(motion.mode)}, {QStringLiteral("from"), motion.from},
        {QStringLiteral("p1"), motion.p1}, {QStringLiteral("p2"), motion.p2},
        {QStringLiteral("p3"), motion.p3}, {QStringLiteral("p4"), motion.p4},
        {QStringLiteral("smooth"), bool(motion.smooth)}
    };
}

QVariantMap transformValues(const ErClipTransform &transform)
{
    return {
        {QStringLiteral("scale"), transform.scale}, {QStringLiteral("x"), transform.x}, {QStringLiteral("y"), transform.y},
        {QStringLiteral("zoom"), motionValues(transform.zoom)},
        {QStringLiteral("motionX"), motionValues(transform.x_move)},
        {QStringLiteral("motionY"), motionValues(transform.y_move)}
    };
}

void editMotion(ErTransformMotion &motion, const QVariantMap &changes, double duration)
{
    if (changes.isEmpty())
        return;
    const auto mode = static_cast<ErTransformMode>(changes.value(QStringLiteral("mode"), int(motion.mode)).toInt());
    const double from = changes.value(QStringLiteral("from"), motion.from).toDouble();
    if (mode != motion.mode)
        motion = er_transform_starter(mode, from, duration);
    motion.mode = mode;
    motion.from = from;
    motion.p1 = changes.value(QStringLiteral("p1"), motion.p1).toDouble();
    motion.p2 = changes.value(QStringLiteral("p2"), motion.p2).toDouble();
    motion.p3 = changes.value(QStringLiteral("p3"), motion.p3).toDouble();
    motion.p4 = changes.value(QStringLiteral("p4"), motion.p4).toDouble();
    motion.smooth = changes.value(QStringLiteral("smooth"), bool(motion.smooth)).toBool();
}

bool applyTransform(ErProject *project, const ErClip *clip, const QVariantMap &changes, GError **error)
{
    if (changes.isEmpty())
        return false;
    if (changes.value(QStringLiteral("reset")).toBool())
        return er_project_set_transform(project, clip->id, nullptr, error);
    ErClipTransform result = clip->has_transform ? clip->transform : er_clip_transform_default();
    result.scale = changes.value(QStringLiteral("scale"), result.scale).toDouble();
    result.x = changes.value(QStringLiteral("x"), result.x).toDouble();
    result.y = changes.value(QStringLiteral("y"), result.y).toDouble();
    editMotion(result.zoom, changes.value(QStringLiteral("zoom")).toMap(), clip->duration);
    editMotion(result.x_move, changes.value(QStringLiteral("motionX")).toMap(), clip->duration);
    editMotion(result.y_move, changes.value(QStringLiteral("motionY")).toMap(), clip->duration);
    return er_project_set_transform(project, clip->id, &result, error);
}

QVariantMap gradeValues(const ErColorGrade &grade)
{
    QVariantMap values{
        {QStringLiteral("look"), QString::fromUtf8(grade.look)},
        {QStringLiteral("lookIntensity"), grade.look_intensity}, {QStringLiteral("off"), bool(grade.off)},
        {QStringLiteral("exposure"), grade.exposure}, {QStringLiteral("contrast"), grade.contrast},
        {QStringLiteral("saturation"), grade.saturation}, {QStringLiteral("temperature"), grade.temperature},
        {QStringLiteral("tint"), grade.tint}
    };
    for (int i = 0; i < 3; ++i)
        values.insert(wheelNames[i], QVariantMap{{QStringLiteral("x"), grade.wheels[i].x},
            {QStringLiteral("y"), grade.wheels[i].y}, {QStringLiteral("level"), grade.levels[i]}});
    return values;
}

bool applyGrade(ErProject *project, const ErClip *clip, const QVariantMap &changes, GError **error)
{
    if (changes.isEmpty())
        return false;
    if (changes.value(QStringLiteral("reset")).toBool())
        return er_project_set_grade(project, clip->id, nullptr, error);
    ErColorGrade grade = clip->grade ? *clip->grade : er_color_grade_default();
    QString selectedLook = changes.value(QStringLiteral("look"), QString::fromUtf8(grade.look)).toString();
    if (changes.contains(QStringLiteral("lookupFile"))) {
        selectedLook = changes.value(QStringLiteral("lookupFile")).toUrl().toLocalFile();
        if (selectedLook.isEmpty()) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Choose a local LUT file.");
            return false;
        }
    }
    QByteArray path = selectedLook.toUtf8();
    grade.look = path.isEmpty() ? nullptr : path.data();
    grade.look_intensity = changes.value(QStringLiteral("lookIntensity"), grade.look_intensity).toDouble();
    grade.off = changes.value(QStringLiteral("off"), bool(grade.off)).toBool();
    grade.exposure = changes.value(QStringLiteral("exposure"), grade.exposure).toDouble();
    grade.contrast = changes.value(QStringLiteral("contrast"), grade.contrast).toDouble();
    grade.saturation = changes.value(QStringLiteral("saturation"), grade.saturation).toDouble();
    grade.temperature = changes.value(QStringLiteral("temperature"), grade.temperature).toDouble();
    grade.tint = changes.value(QStringLiteral("tint"), grade.tint).toDouble();
    for (int i = 0; i < 3; ++i) {
        const auto wheel = changes.value(wheelNames[i]).toMap();
        grade.wheels[i].x = wheel.value(QStringLiteral("x"), grade.wheels[i].x).toDouble();
        grade.wheels[i].y = wheel.value(QStringLiteral("y"), grade.wheels[i].y).toDouble();
        grade.levels[i] = wheel.value(QStringLiteral("level"), grade.levels[i]).toDouble();
    }
    return er_project_set_grade(project, clip->id, &grade, error);
}

QVariantMap titleStyle(const ErTextStyle &style)
{
    return {
        {QStringLiteral("text"), QString::fromUtf8(style.string)},
        {QStringLiteral("font"), QString::fromUtf8(style.font_name)},
        {QStringLiteral("bold"), bool(style.bold)}, {QStringLiteral("size"), style.size},
        {QStringLiteral("x"), style.x}, {QStringLiteral("y"), style.y},
        {colorKey, displayColor(style.color)},
        {QStringLiteral("outline"), bool(style.outline.present && style.outline.on)},
        {QStringLiteral("outlineColor"), displayColor(style.outline.color)},
        {QStringLiteral("outlineWidth"), style.outline.width},
        {QStringLiteral("shadow"), bool(style.shadow.present && style.shadow.on)},
        {QStringLiteral("shadowColor"), displayColor(style.shadow.color)},
        {QStringLiteral("shadowOpacity"), style.shadow.opacity},
        {QStringLiteral("shadowBlur"), style.shadow.blur},
        {QStringLiteral("shadowDistance"), style.shadow.distance}
    };
}

bool applyFade(ErProject *project, const ErClip *clip, const QVariantMap &settings, GError **error)
{
    const double in = settings.value(fadeInKey, clip->fade_in).toDouble();
    const double out = settings.value(fadeOutKey, clip->fade_out).toDouble();
    const auto inCurve = static_cast<ErFadeCurve>(settings.value(fadeInCurveKey, int(clip->fade_in_curve)).toInt());
    const auto outCurve = static_cast<ErFadeCurve>(settings.value(fadeOutCurveKey, int(clip->fade_out_curve)).toInt());
    if (in == clip->fade_in && out == clip->fade_out &&
        inCurve == clip->fade_in_curve && outCurve == clip->fade_out_curve)
        return false;
    const bool applied = er_project_set_fade(project, clip->id, in, out, inCurve, outCurve, error);
    if (!applied)
        return false;
    return true;
}

bool applySpeed(ErProject *project, const ErClip *clip, const QVariantMap &settings, GError **error)
{
    const double speed = settings.value(speedKey, clip->speed).toDouble();
    if (!settings.contains(rampKey))
        return settings.contains(speedKey) && er_project_set_speed(project, clip->id, speed, error);
    const QVariantMap ramp = settings.value(rampKey).toMap();
    if (!ramp.value(QStringLiteral("enabled")).toBool())
        return er_project_set_ramp(project, clip->id, speed, nullptr, 1, 1, error);
    const auto values = ramp.value(QStringLiteral("points")).toList();
    if (values.size() != 4) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                            "A speed curve requires four control points.");
        return false;
    }
    const std::array<double, 4> points{values[0].toDouble(), values[1].toDouble(),
                                      values[2].toDouble(), values[3].toDouble()};
    return er_project_set_ramp(project, clip->id, speed, points.data(),
                              ramp.value(QStringLiteral("startSpeed")).toDouble(),
                              ramp.value(QStringLiteral("endSpeed")).toDouble(), error);
}

bool readColor(const QVariantMap &settings, const QString &key, ErColor &value, GError **error)
{
    if (!settings.contains(key))
        return true;
    const QColor color = settings.value(key).value<QColor>();
    if (!color.isValid()) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Enter a valid color.");
        return false;
    }
    value = coreColor(color);
    return true;
}

QVariantMap effectValues(const ErClip *clip)
{
    const auto mask = clip->mask.present ? clip->mask : er_clip_mask_default();
    const auto key = clip->chroma_key.present ? clip->chroma_key : er_chroma_key_default();
    const auto shadow = clip->drop_shadow.present ? clip->drop_shadow : er_clip_shadow_default();
    return {
        {QStringLiteral("mask"), QVariantMap{
            {QStringLiteral("enabled"), bool(clip->mask.present && clip->mask.on)},
            {QStringLiteral("outside"), bool(mask.keep_outside)},
            {QStringLiteral("x"), mask.x}, {QStringLiteral("y"), mask.y},
            {QStringLiteral("width"), mask.width}, {QStringLiteral("height"), mask.height},
            {QStringLiteral("rotation"), mask.rotation}, {QStringLiteral("feather"), mask.feather},
            {QStringLiteral("corners"), mask.corners}, {QStringLiteral("shadow"), mask.shadow}}},
        {QStringLiteral("chroma"), QVariantMap{
            {QStringLiteral("enabled"), bool(clip->chroma_key.present && clip->chroma_key.on)},
            {QStringLiteral("blue"), bool(key.blue)}, {QStringLiteral("threshold"), key.threshold},
            {QStringLiteral("feather"), key.feather}}},
        {QStringLiteral("shadow"), QVariantMap{
            {QStringLiteral("enabled"), bool(clip->drop_shadow.present && clip->drop_shadow.on)},
            {colorKey, displayColor(shadow.color)}, {QStringLiteral("opacity"), shadow.opacity},
            {QStringLiteral("blur"), shadow.blur}, {QStringLiteral("distance"), shadow.distance}}}
    };
}

bool applyEffects(ErProject *project, const ErClip *clip, const QVariantMap &changes, GError **error)
{
    bool changed = false;
    const auto mask = changes.value(QStringLiteral("mask")).toMap();
    if (!mask.isEmpty()) {
        auto next = clip->mask.present ? clip->mask : er_clip_mask_default();
        next.on = mask.value(QStringLiteral("enabled"), bool(next.on)).toBool();
        next.keep_outside = mask.value(QStringLiteral("outside"), bool(next.keep_outside)).toBool();
        next.x = mask.value(QStringLiteral("x"), next.x).toDouble();
        next.y = mask.value(QStringLiteral("y"), next.y).toDouble();
        next.width = mask.value(QStringLiteral("width"), next.width).toDouble();
        next.height = mask.value(QStringLiteral("height"), next.height).toDouble();
        next.rotation = mask.value(QStringLiteral("rotation"), next.rotation).toDouble();
        next.feather = mask.value(QStringLiteral("feather"), next.feather).toDouble();
        next.corners = mask.value(QStringLiteral("corners"), next.corners).toDouble();
        next.shadow = mask.value(QStringLiteral("shadow"), next.shadow).toDouble();
        changed |= er_project_set_mask(project, clip->id, &next, error);
    }
    if (*error)
        return false;
    const auto chroma = changes.value(QStringLiteral("chroma")).toMap();
    if (!chroma.isEmpty()) {
        auto next = clip->chroma_key.present ? clip->chroma_key : er_chroma_key_default();
        next.on = chroma.value(QStringLiteral("enabled"), bool(next.on)).toBool();
        next.blue = chroma.value(QStringLiteral("blue"), bool(next.blue)).toBool();
        next.threshold = chroma.value(QStringLiteral("threshold"), next.threshold).toDouble();
        next.feather = chroma.value(QStringLiteral("feather"), next.feather).toDouble();
        changed |= er_project_set_chroma_key(project, clip->id, &next, error);
    }
    if (*error)
        return false;
    const auto shadow = changes.value(QStringLiteral("shadow")).toMap();
    if (!shadow.isEmpty()) {
        auto next = clip->drop_shadow.present ? clip->drop_shadow : er_clip_shadow_default();
        next.on = shadow.value(QStringLiteral("enabled"), bool(next.on)).toBool();
        next.opacity = shadow.value(QStringLiteral("opacity"), next.opacity).toDouble();
        next.blur = shadow.value(QStringLiteral("blur"), next.blur).toDouble();
        next.distance = shadow.value(QStringLiteral("distance"), next.distance).toDouble();
        if (readColor(shadow, colorKey, next.color, error))
            changed |= er_project_set_drop_shadow(project, clip->id, &next, error);
    }
    return changed;
}

bool applyStyle(ErProject *project, const ErClip *clip, const QVariantMap &style, GError **error)
{
    if (style.isEmpty())
        return false;
    if (clip->kind == ER_CLIP_SOLID) {
        ErColor color = clip->color;
        return readColor(style, colorKey, color, error) &&
               er_project_set_solid_color(project, clip->id, &color, error);
    }
    if (clip->kind != ER_CLIP_TEXT)
        return false;
    ErTextStyle result = clip->text;
    QByteArray text = style.value(QStringLiteral("text"), QString::fromUtf8(result.string)).toString().toUtf8();
    QByteArray font = style.value(QStringLiteral("font"), QString::fromUtf8(result.font_name)).toString().toUtf8();
    result.string = text.data();
    result.font_name = font.data();
    result.bold = style.value(QStringLiteral("bold"), bool(result.bold)).toBool();
    result.size = style.value(QStringLiteral("size"), result.size).toDouble();
    result.x = style.value(QStringLiteral("x"), result.x).toDouble();
    result.y = style.value(QStringLiteral("y"), result.y).toDouble();
    if (style.contains(QStringLiteral("outline"))) {
        result.outline.present = true;
        result.outline.on = style.value(QStringLiteral("outline")).toBool();
    }
    if (style.contains(QStringLiteral("shadow"))) {
        result.shadow.present = true;
        result.shadow.on = style.value(QStringLiteral("shadow")).toBool();
    }
    result.outline.width = style.value(QStringLiteral("outlineWidth"), result.outline.width).toDouble();
    result.shadow.opacity = style.value(QStringLiteral("shadowOpacity"), result.shadow.opacity).toDouble();
    result.shadow.blur = style.value(QStringLiteral("shadowBlur"), result.shadow.blur).toDouble();
    result.shadow.distance = style.value(QStringLiteral("shadowDistance"), result.shadow.distance).toDouble();
    return readColor(style, colorKey, result.color, error) &&
           readColor(style, QStringLiteral("outlineColor"), result.outline.color, error) &&
           readColor(style, QStringLiteral("shadowColor"), result.shadow.color, error) &&
           er_project_set_text_style(project, clip->id, &result, error);
}
} // namespace

QVariantMap EditorController::clipProperties(const QString &clipId) const
{
    const QByteArray id = clipId.toUtf8();
    const ErClip *clip = er_project_clip(m_project.get(), id.constData());
    const ErTrack *track = clip ? er_project_track(m_project.get(), clip->track_id) : nullptr;
    if (!track)
        return {};
    QVariantMap result{
        {QStringLiteral("locked"), bool(track->locked)},
        {QStringLiteral("audio"), track->kind == ER_AUDIO},
        {QStringLiteral("retimeable"), retimeable(m_project.get(), clip)},
        {QStringLiteral("title"), clip->kind == ER_CLIP_TEXT},
        {QStringLiteral("solid"), clip->kind == ER_CLIP_SOLID},
        {QStringLiteral("duration"), clip->duration},
        {fadeInKey, clip->fade_in}, {fadeOutKey, clip->fade_out},
        {fadeInCurveKey, int(clip->fade_in_curve)}, {fadeOutCurveKey, int(clip->fade_out_curve)},
        {speedKey, clip->speed}, {gainKey, clip->gain_db},
        {transitionKey, int(clip->transition_in)}, {transitionDurationKey, clip->transition_duration},
    };
    const auto &curve = clip->ramp;
    const double length = er_clip_source_length(clip);
    QVariantList points{0.0, 0.25, 0.75, 1.0};
    if (clip->has_ramp && length > 0) {
        const auto fraction = [&](double value) { return std::clamp((value - clip->source_start) / length, 0.0, 1.0); };
        points = {fraction(curve.in_from), fraction(curve.in_to), fraction(curve.out_from), fraction(curve.out_to)};
    }
    result.insert(rampKey, QVariantMap{
        {QStringLiteral("enabled"), bool(clip->has_ramp)},
        {QStringLiteral("startSpeed"), clip->has_ramp ? curve.start_speed : 1.0},
        {QStringLiteral("endSpeed"), clip->has_ramp ? curve.end_speed : 1.0},
        {QStringLiteral("points"), points}
    });
    if (clip->kind == ER_CLIP_TEXT)
        result.insert(styleKey, titleStyle(clip->text));
    if (clip->kind == ER_CLIP_SOLID)
        result.insert(styleKey, QVariantMap{{colorKey, displayColor(clip->color)}});
    const ErAsset *asset = er_project_asset(m_project.get(), clip->asset_id);
    if (track->kind == ER_VIDEO && (clip->kind == ER_CLIP_SOLID ||
        (asset && (asset->kind == ER_MEDIA_VIDEO || asset->kind == ER_MEDIA_IMAGE)))) {
        result.insert(transformKey, transformValues(clip->has_transform ? clip->transform : er_clip_transform_default()));
        result.insert(gradeKey, gradeValues(clip->grade ? *clip->grade : er_color_grade_default()));
        result.insert(effectsKey, effectValues(clip));
    }
    return result;
}

QStringList EditorController::gradeLooks() const
{
    QStringList looks;
    for (const char *const *name = er_color_grade_looks(); *name; name++)
        looks.append(QString::fromUtf8(*name));
    return looks;
}

QVariantMap EditorController::motionPreset(int mode, double from, double duration) const
{
    return motionValues(er_transform_starter(static_cast<ErTransformMode>(mode), from, duration));
}

bool EditorController::applyClipProperties(const QString &clipId, const QVariantMap &settings)
{
    const QByteArray id = clipId.toUtf8();
    Project draft(er_project_copy(m_project.get()));
    auto *clip = const_cast<ErClip *>(er_project_clip(draft.get(), id.constData()));
    const ErTrack *track = clip ? er_project_track(draft.get(), clip->track_id) : nullptr;
    if (!track || track->locked) {
        setStatus(tr("Select an unlocked clip."));
        return false;
    }

    GError *failure = nullptr;
    bool changed = applySpeed(draft.get(), clip, settings, &failure);
    if (!failure)
        changed |= applyFade(draft.get(), clip, settings, &failure);
    if (!failure)
        changed |= applyStyle(draft.get(), clip, settings.value(styleKey).toMap(), &failure);
    if (!failure)
        changed |= applyTransform(draft.get(), clip, settings.value(transformKey).toMap(), &failure);
    if (!failure)
        changed |= applyGrade(draft.get(), clip, settings.value(gradeKey).toMap(), &failure);
    if (!failure)
        changed |= applyEffects(draft.get(), clip, settings.value(effectsKey).toMap(), &failure);
    if (!failure && settings.contains(gainKey) && track->kind == ER_AUDIO) {
        bool number = false;
        const double gain = settings.value(gainKey).toDouble(&number);
        if (!number || !std::isfinite(gain) || gain < -60 || gain > 12) {
            g_set_error_literal(&failure, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                "Clip gain must be between −60 and 12 dB.");
        } else if (gain != clip->gain_db) {
            clip->gain_db = gain;
            changed = true;
        }
    }
    if (!failure && settings.contains(transitionKey) && track->kind == ER_VIDEO) {
        const auto kind = static_cast<ErTransitionKind>(settings.value(transitionKey).toInt());
        const double duration = settings.value(transitionDurationKey, clip->transition_duration).toDouble();
        if (kind != clip->transition_in || (kind != ER_TRANSITION_NONE && duration != clip->transition_duration))
            changed |= er_project_set_transition(draft.get(), id.constData(), kind, duration, &failure);
    }
    const CoreError error(failure);
    if (error) {
        setStatus(coreFailure(error.get(), tr("Could not apply clip properties.")));
        return false;
    }
    if (changed) {
        Project before = std::exchange(m_project, std::move(draft));
        commit(std::move(before), tr("Clip properties updated"));
    }
    return true;
}

void EditorController::addGeneratedClip(bool title)
{
    mutate(title ? tr("Title added") : tr("Solid added"), [this, title](GError **error) {
        const double at = frameTime(m_time);
        const ErClip *clip = title ? er_project_add_text(m_project.get(), at, 5, nullptr, nullptr, error)
                                   : er_project_add_solid(m_project.get(), at, 5, nullptr, nullptr, error);
        if (clip)
            m_selectedClip = QString::fromUtf8(clip->id);
        return clip != nullptr;
    });
}
