#ifndef FOREVERTAS_ASCII_CASE_H
#define FOREVERTAS_ASCII_CASE_H

#include <string>
#include <string_view>

namespace forevertas {

// Lower-cases the ASCII letters only, whatever the process's locale is. The C
// library's tolower follows LC_CTYPE, which Qt sets from the environment on
// Linux: under a Turkish locale it leaves 'I' as it is, so "MIN" would not
// read as "min". Keywords and file names ForeverTAS compares use this.
constexpr char AsciiToLower(char character) {
    return character >= 'A' && character <= 'Z'
            ? static_cast<char>(character - 'A' + 'a')
            : character;
}

inline std::string AsciiLower(std::string_view text) {
    std::string lower(text);
    for (char &character : lower) character = AsciiToLower(character);
    return lower;
}

}  // namespace forevertas

#endif
