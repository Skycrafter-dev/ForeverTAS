#ifndef FOREVERTAS_APP_NUMERIC_EXPRESSION_H
#define FOREVERTAS_APP_NUMERIC_EXPRESSION_H

#include <QString>
#include <QStringView>

#include <optional>

namespace forevertas::app {

// Only scalar arithmetic in a bounded numeric field; no calls, variables,
// string syntax or script evaluation. Values must stay in the exact-integer
// range of the controls' JS number so calculations cannot silently round seeds.
std::optional<double> EvaluateNumericExpression(QStringView text);

// Typed numbers with a decimal comma ("82,5") written with the point the
// parsers read. "1,000" is one thousand to some and one to others: it is the
// decimal number where the system writes decimals with a comma, and is left
// as it is (no parser takes it) elsewhere. "1,000,000" can only be a million.
QString WithDecimalPoint(const QString &text, bool commaDecimal);
QString WithDecimalPoint(const QString &text);

}  // namespace forevertas::app

#endif
