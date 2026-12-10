#ifndef EDITROOM_QT_AUTO_EDIT_HPP
#define EDITROOM_QT_AUTO_EDIT_HPP

#include "media_analyzer.hpp"

#include <QHash>
#include <QStringList>

struct AutoEditPlan {
    Project project;
    bool improving = false, changed = false;
    QString error;
    QStringList notes;
};

// Deterministic .plain recipe, matching AutoPlanner / LocalImprover and the final
// Choreographer state. The input and all mutations belong only to this worker.
AutoEditPlan planAutoEdit(Project project, const QHash<QString, ClipAnalysis> &visuals,
                          const QString &songId, const std::optional<MusicAnalysis> &music,
                          GCancellable *cancel);
bool autoEditHasPicture(const ErProject &project);
QString autoEditSong(const ErProject &project, bool improving);

#endif
