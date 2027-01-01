#ifndef FOREVERTAS_APP_SEARCH_DIAGNOSTIC_H
#define FOREVERTAS_APP_SEARCH_DIAGNOSTIC_H

#include <QString>
#include <QStringList>
#include <QVariantMap>

namespace forevertas::app {

// Explains a failure message in plain words. The map holds "stage",
// "category", "reason" (what went wrong), "guidance" (what to do), the exact
// "details" and "text", the copyable report built by FormatSearchDiagnostic.
QVariantMap SearchDiagnostic(const QString &stage, const QString &details);

QString FormatSearchDiagnostic(const QVariantMap &diagnostic);

// The same explanation as one line, what went wrong and what to do, for a
// notice without room for details. A failure no rule knows stays as it is.
QString FailureSentence(const QString &details);

// What a map of the TMUnlimiter mod holds that is not simulated, from
// ForeverValidator's names for it (TMUnlimiterFeatureName), and which of its
// blocks and of these blocks' textures were not found; empty for none of them.
QString TMUnlimiterNote(const QStringList &features, const QStringList &missingBlocks,
                        const QStringList &missingTextures = {});

}  // namespace forevertas::app
#endif
