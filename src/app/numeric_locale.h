#ifndef FOREVERTAS_APP_NUMERIC_LOCALE_H
#define FOREVERTAS_APP_NUMERIC_LOCALE_H

#include <clocale>

namespace forevertas::app {

// Qt sets the C library's locale from the environment on Linux when its
// application object is made (QCoreApplication), so C's number functions
// (strtod, printf) would read and write "1,5" under a decimal-comma locale.
// Numbers ForeverTAS exchanges as text (conditions, settings, codes, the
// remote protocol, logs) use '.', so each process sets the numeric category
// back, after making its application object (as Qt's documentation advises).
// The window shows numbers in the user's own format through QLocale.
inline void UseDecimalPointNumbers() { std::setlocale(LC_NUMERIC, "C"); }

}  // namespace forevertas::app

#endif
