#include "app/numeric_expression.h"

#include <QLocale>
#include <QString>

#include <cmath>
#include <iostream>
#include <iterator>

int main() {
    using forevertas::app::EvaluateNumericExpression;
    struct Example {
        QString text;
        double expected;
    };
    const Example valid[] = {
        {QStringLiteral("-65536/2"), -32768},
        {QStringLiteral("  2+3*4  "), 14},
        {QStringLiteral("(2+3)/4"), 1.25},
        {QStringLiteral("-(1.2 + .3) * 2."), -3},
        {QStringLiteral("2*-3"), -6},
        {QStringLiteral("7-5-1"), 1},
        {QStringLiteral("12/3/2"), 2},
        {QStringLiteral(".25e+1 - 2E-1"), 2.3},
        {QStringLiteral("\u22126\u00d72\u00f73"), -4},
        {QStringLiteral("1.3 + 0.2"), 1.5},
        {QStringLiteral("9007199254740991-1"), 9007199254740990.0},
        {QString(16, QLatin1Char('(')) + QLatin1Char('1') + QString(16, QLatin1Char(')')), 1}
    };
    for (const auto &example : valid) {
        const auto result = EvaluateNumericExpression(example.text);
        if (!result || std::abs(*result - example.expected) > 1e-12) {
            std::cerr << "unexpected answer for " << example.text.toStdString() << '\n';
            return 1;
        }
    }

    const QString invalid[] = {
        {}, QStringLiteral(" "), QStringLiteral("."), QStringLiteral("-"),
        QStringLiteral("2+"), QStringLiteral("1.2.3"), QStringLiteral("(1+2"),
        QStringLiteral("1+2)"), QStringLiteral("2(3)"), QStringLiteral("2..3"),
        QStringLiteral("1 2"), QStringLiteral("1/0"), QStringLiteral("1/-0"),
        QStringLiteral("0/0"), QStringLiteral("2**3"), QStringLiteral("1e+"),
        QStringLiteral("1e9999"), QStringLiteral("0x10"), QStringLiteral("1,2"),
        QStringLiteral("min(1,2)"), QStringLiteral("a=1"), QStringLiteral("1;2"),
        QStringLiteral("true"), QStringLiteral("1%2"), QStringLiteral("1e-"),
        QStringLiteral("9007199254740993-9007199254740992"),
        QStringLiteral("9007199254740991 + 1 - 1"),
        QString(129, QLatin1Char('1')),
        QString(17, QLatin1Char('(')) + QLatin1Char('1') + QString(17, QLatin1Char(')')),
        QString(65, QLatin1Char('-')) + QLatin1Char('1')
    };
    for (const QString &example : invalid) {
        if (EvaluateNumericExpression(example)) {
            std::cerr << "allowed invalid calculation: " << example.toStdString() << '\n';
            return 1;
        }
    }

    // a typed decimal comma, where the system writes decimals with a comma
    // and where it groups thousands with one
    using forevertas::app::WithDecimalPoint;
    const struct { const char *text, *comma, *point; } commas[] = {
        {"82,5", "82.5", "82.5"},
        {"-,5", "-.5", "-.5"},
        {"1,5+2,25*2", "1.5+2.25*2", "1.5+2.25*2"},
        {"0,250", "0.250", "0.250"},
        {"1:02,500", "1:02.500", "1:02.500"},
        {"1e3,5", "1e3.5", "1e3.5"},
        {"12,500", "12.500", "12,500"},
        {"1,000,000", "1000000", "1000000"},
        {"1,000.5", "1000.5", "1000.5"},
        {"1,2,3", "1,2,3", "1,2,3"},
        {"1.000,5", "1.000,5", "1.000,5"},
        {"82.5", "82.5", "82.5"},
        {"", "", ""},
    };
    for (const auto &example : commas) {
        const QString text = QString::fromLatin1(example.text);
        if (WithDecimalPoint(text, true) != QLatin1String(example.comma) ||
            WithDecimalPoint(text, false) != QLatin1String(example.point)) {
            std::cerr << "decimal comma read wrong: " << example.text << '\n';
            return 1;
        }
    }
    QLocale::setDefault(QLocale(QLocale::French, QLocale::France));
    if (WithDecimalPoint(QStringLiteral("12,500")) != QStringLiteral("12.500")) return 1;
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
    if (WithDecimalPoint(QStringLiteral("12,500")) != QStringLiteral("12,500")) return 1;

    std::cout << "numeric calculations: " << std::size(valid) << " evaluated, "
              << std::size(invalid) << " rejected\n";
}
