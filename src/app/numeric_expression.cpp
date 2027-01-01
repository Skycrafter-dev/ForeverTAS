#include "app/numeric_expression.h"

#include <QLocale>
#include <QRegularExpression>

#include <cmath>

namespace forevertas::app {
namespace {

constexpr qsizetype kMaximumInput = 128;
constexpr unsigned kMaximumNesting = 16;
constexpr unsigned kMaximumOperations = 64;
constexpr double kMaximumMagnitude = 9007199254740991.0;

bool Bounded(double value) {
    return std::isfinite(value) && std::abs(value) <= kMaximumMagnitude;
}

bool Digit(QChar token) {
    return token >= QLatin1Char('0') && token <= QLatin1Char('9');
}

class Parser {
public:
    explicit Parser(QStringView text) : text_(text) {}

    std::optional<double> Run() {
        const auto result = Sum(0);
        SkipSpace();
        return offset_ == text_.size() ? result : std::nullopt;
    }

private:
    void SkipSpace() {
        while (offset_ < text_.size() && text_[offset_].isSpace()) ++offset_;
    }

    QChar Peek() {
        SkipSpace();
        return offset_ < text_.size() ? text_[offset_] : QChar();
    }

    int Operator(QChar token) const {
        if (token.unicode() == 0x2212u) return '-';
        if (token.unicode() == 0x00d7u) return '*';
        if (token.unicode() == 0x00f7u) return '/';
        return token.unicode();
    }

    std::optional<double> Sum(unsigned depth) {
        auto lhs = Product(depth);
        while (lhs) {
            const int op = Operator(Peek());
            if (op != '+' && op != '-') break;
            ++offset_;
            if (++operations_ > kMaximumOperations) return std::nullopt;
            const auto rhs = Product(depth);
            if (!rhs) return std::nullopt;
            const double value = op == '+' ? *lhs + *rhs : *lhs - *rhs;
            if (!Bounded(value)) return std::nullopt;
            lhs = value;
        }
        return lhs;
    }

    std::optional<double> Product(unsigned depth) {
        auto lhs = Factor(depth);
        while (lhs) {
            const int op = Operator(Peek());
            if (op != '*' && op != '/') break;
            ++offset_;
            if (++operations_ > kMaximumOperations) return std::nullopt;
            const auto rhs = Factor(depth);
            if (!rhs || (op == '/' && *rhs == 0.0)) return std::nullopt;
            const double value = op == '*' ? *lhs * *rhs : *lhs / *rhs;
            if (!Bounded(value)) return std::nullopt;
            lhs = value;
        }
        return lhs;
    }

    std::optional<double> Factor(unsigned depth) {
        bool negative = false;
        int op = Operator(Peek());
        while (op == '+' || op == '-') {
            if (++operations_ > kMaximumOperations) return std::nullopt;
            if (op == '-') negative = !negative;
            ++offset_;
            op = Operator(Peek());
        }
        std::optional<double> value;
        if (op == '(') {
            if (depth >= kMaximumNesting) return std::nullopt;
            ++offset_;
            value = Sum(depth + 1);
            if (Peek() != QLatin1Char(')')) return std::nullopt;
            ++offset_;
        } else {
            value = Literal();
        }
        if (value && negative) *value = -*value;
        return value;
    }

    std::optional<double> Literal() {
        const auto start = offset_;
        while (offset_ < text_.size() && Digit(text_[offset_])) ++offset_;
        bool hasDigit = offset_ > start;
        if (offset_ < text_.size() && text_[offset_] == QLatin1Char('.')) {
            ++offset_;
            const auto fraction = offset_;
            while (offset_ < text_.size() && Digit(text_[offset_])) ++offset_;
            hasDigit |= offset_ > fraction;
        }
        if (!hasDigit) return std::nullopt;
        if (offset_ < text_.size() &&
            (text_[offset_] == QLatin1Char('e') || text_[offset_] == QLatin1Char('E'))) {
            ++offset_;
            if (offset_ < text_.size() &&
                (text_[offset_] == QLatin1Char('+') || text_[offset_] == QLatin1Char('-'))) ++offset_;
            const auto exponent = offset_;
            while (offset_ < text_.size() && Digit(text_[offset_])) ++offset_;
            if (offset_ == exponent) return std::nullopt;
        }
        bool ok = false;
        const double value = text_.mid(start, offset_ - start).toDouble(&ok);
        if (!ok || !Bounded(value)) return std::nullopt;
        return value;
    }

    QStringView text_;
    qsizetype offset_ = 0;
    unsigned operations_ = 0;
};

}  // namespace

std::optional<double> EvaluateNumericExpression(QStringView text) {
    if (text.isEmpty() || text.size() > kMaximumInput) return std::nullopt;
    return Parser(text).Run();
}

QString WithDecimalPoint(const QString &text, bool commaDecimal) {
    if (!text.contains(QLatin1Char(','))) return text;
    static const QRegularExpression number(QStringLiteral("[0-9.,]+"));
    static const QRegularExpression groups(QStringLiteral("^[1-9][0-9]{0,2}(?:,[0-9]{3})+(?:\\.[0-9]*)?$"));
    QString result;
    qsizetype last = 0;
    for (auto numbers = number.globalMatch(text); numbers.hasNext();) {
        const QRegularExpressionMatch match = numbers.next();
        QString token = match.captured();
        const qsizetype commas = token.count(QLatin1Char(','));
        // (1:23,456 is a clock time: no thousands there)
        const bool clock = match.capturedStart() > 0 && text.at(match.capturedStart() - 1) == QLatin1Char(':');
        const bool grouped = !clock && groups.match(token).hasMatch();
        if (grouped && (commas > 1 || token.contains(QLatin1Char('.')))) {
            token.remove(QLatin1Char(','));
        } else if (commas == 1 && !token.contains(QLatin1Char('.')) && (commaDecimal || !grouped)) {
            token.replace(QLatin1Char(','), QLatin1Char('.'));
        }
        result += text.mid(last, match.capturedStart() - last) + token;
        last = match.capturedEnd();
    }
    return result + text.mid(last);
}

QString WithDecimalPoint(const QString &text) {
    return WithDecimalPoint(text, QLocale().decimalPoint() == QLatin1String(","));
}

}  // namespace forevertas::app
