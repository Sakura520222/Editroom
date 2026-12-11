#ifndef EDITROOM_QT_MAGIC_REFERENCES_HPP
#define EDITROOM_QT_MAGIC_REFERENCES_HPP

#include "core.hpp"

#include <QJsonArray>
#include <QStringList>

QStringList magicReferenceChoices(const ErProject &project, const QString &prefix);
QJsonArray magicReferences(const ErProject &project, const QString &request, double playhead,
                           const QString &selectedClip);

#endif
