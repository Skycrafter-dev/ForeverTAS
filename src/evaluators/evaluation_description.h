#ifndef FOREVERTAS_EVALUATORS_EVALUATION_DESCRIPTION_H
#define FOREVERTAS_EVALUATORS_EVALUATION_DESCRIPTION_H

#include <cstddef>
#include <cstring>
#include <new>
#include <ostream>
#include <string>
#include <type_traits>
#include <utility>

namespace forevertas {

// What a sample's score says in words. A search scores every tick and shows
// almost none of them, so a target gives the numbers and how to write them;
// the text is made each time it is read.
class EvaluationDescription {
public:
    static constexpr std::size_t kCapacity = 64u;

    EvaluationDescription() = default;
    EvaluationDescription(std::string text) : text_(std::move(text)) {}
    EvaluationDescription(const char *text) : text_(text) {}

    // write() gives the text. It is kept by value, for as long as the sample:
    // nothing it holds may point into the session or the state it scored.
    template <typename Write>
    static EvaluationDescription Later(const Write &write) {
        static_assert(std::is_trivially_copyable_v<Write> && sizeof(Write) <= kCapacity &&
                              alignof(Write) <= alignof(double),
                      "a description keeps plain numbers only");
        EvaluationDescription description;
        std::memcpy(description.numbers_, &write, sizeof(Write));
        description.write_ = [](const unsigned char *numbers) -> std::string {
            return (*std::launder(reinterpret_cast<const Write *>(numbers)))();
        };
        return description;
    }

    std::string Text() const { return write_ != nullptr ? write_(numbers_) : text_; }
    operator std::string() const { return Text(); }

private:
    std::string text_;
    std::string (*write_)(const unsigned char *) = nullptr;
    alignas(double) unsigned char numbers_[kCapacity] = {};
};

inline bool operator==(const EvaluationDescription &left, const EvaluationDescription &right) {
    return left.Text() == right.Text();
}
inline bool operator==(const EvaluationDescription &left, const std::string &right) { return left.Text() == right; }
inline bool operator==(const EvaluationDescription &left, const char *right) { return left.Text() == right; }
inline std::ostream &operator<<(std::ostream &stream, const EvaluationDescription &description) {
    return stream << description.Text();
}

}  // namespace forevertas

#endif
