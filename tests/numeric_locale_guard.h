#ifndef FOREVERTAS_TESTS_NUMERIC_LOCALE_GUARD_H
#define FOREVERTAS_TESTS_NUMERIC_LOCALE_GUARD_H

#include <clocale>
#include <string>

// Puts the C library's numeric locale back as it was when it ends; meanwhile
// a test may switch to a decimal-comma locale (French or German), where C's
// number functions read and write "1,5".
class NumericLocaleGuard final {
public:
    NumericLocaleGuard() {
        if (const char *const current = std::setlocale(LC_NUMERIC, nullptr)) {
            original_ = current;
        }
    }

    ~NumericLocaleGuard() {
        if (!original_.empty()) {
            std::setlocale(LC_NUMERIC, original_.c_str());
        }
    }

    bool ActivateCommaDecimalLocale() {
        constexpr const char *localeNames[] = {
                "fr_FR.utf8", "fr_FR.UTF-8", "de_DE.utf8", "de_DE.UTF-8"};
        for (const char *const localeName : localeNames) {
            if (std::setlocale(LC_NUMERIC, localeName) == nullptr) continue;
            const lconv *const details = std::localeconv();
            if (details != nullptr && details->decimal_point != nullptr &&
                std::string(details->decimal_point) == ",") {
                return true;
            }
        }
        return false;
    }

private:
    std::string original_;
};

#endif
