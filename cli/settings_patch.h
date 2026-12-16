// --settings f.json: flat {"group.field": value} patch of the optional and aprs settings models and the master radio ID.
#pragma once
#include <QString>
#include <QStringList>

namespace CliSettings {
// Applies the patch and adds "key: old -> new" to diff for every key. Returns false with err set on the first problem
// (unreadable/invalid JSON, unknown or repeated key, wrong type, out of range, text too long, unresolved name).
bool applyJson(const QString &path, QString &err, QStringList &diff);
// "key=value" for every patchable field, names resolved. Used by dryrun to compare before/after the radio image round trip.
QStringList snapshot();
QStringList validKeys();
}
