#ifndef FOREVERTAS_SHARE_SHARE_CODER_H
#define FOREVERTAS_SHARE_SHARE_CODER_H

// The entropy coder behind share codes: adaptive binary models and a
// carry-propagating range coder, run through one interface for both
// directions so that an encoder and a decoder stay in lockstep.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace forevertas::share::detail {

// ---------------------------------------------------------------------------
// Adaptive binary models and a carry-propagating range coder.

struct BitModel {
    std::uint16_t p = 32768u;  // probability of a 1, in 1/65536
    std::uint16_t n = 0u;      // observations, capped
};

// The step towards each new bit shrinks as 1/(n+2) until n reaches the limit.
constexpr std::uint16_t kBitModelLimit = 20u;

inline void Update(BitModel &model, int bit) {
    const int target = bit != 0 ? 65535 : 0;
    int p = model.p;
    p += (target - p) / (static_cast<int>(model.n) + 2);
    model.p = static_cast<std::uint16_t>(std::clamp(p, 48, 65536 - 48));
    if (model.n < kBitModelLimit) {
        ++model.n;
    }
}

inline double BitCost(std::uint32_t probabilityOfOne, int bit) {
    const double p = static_cast<double>(probabilityOfOne) / 65536.0;
    return -std::log2(bit != 0 ? p : 1.0 - p);
}

class Encoder {
public:
    void Bit(BitModel &model, int bit) {
        Raw(model.p, bit);
        Update(model, bit);
    }

    void Raw(std::uint32_t probabilityOfOne, int bit) {
        if (cost_ != nullptr) {
            *cost_ += BitCost(probabilityOfOne, bit);
        }
        const std::uint32_t bound = (range_ >> 16) * (65536u - probabilityOfOne);
        if (bit == 0) {
            range_ = bound;
        } else {
            low_ += bound;
            range_ -= bound;
        }
        while (range_ < (1u << 24)) {
            range_ <<= 8;
            ShiftLow();
        }
    }

    void Direct(std::uint32_t value, unsigned bits) {
        for (unsigned index = bits; index-- > 0u;) {
            Raw(32768u, static_cast<int>((value >> index) & 1u));
        }
    }

    void SetCostSink(double *cost) { cost_ = cost; }

    std::vector<std::uint8_t> Finish() {
        // Pick the value in [low, low + range) with the most trailing zero
        // bytes; the decoder reads zeros past the end, so they are dropped.
        const std::uint64_t high = low_ + range_ - 1u;
        for (unsigned shift = 32u; shift > 0u; shift -= 8u) {
            const std::uint64_t mask = (std::uint64_t{1} << shift) - 1u;
            const std::uint64_t value = (low_ + mask) & ~mask;
            if (value <= high) {
                low_ = value;
                break;
            }
        }
        for (int index = 0; index < 5; ++index) {
            ShiftLow();
        }
        // The first byte is the integer part of a value below one.
        std::vector<std::uint8_t> bytes(out_.begin() + 1, out_.end());
        while (!bytes.empty() && bytes.back() == 0u) {
            bytes.pop_back();
        }
        return bytes;
    }

private:
    void ShiftLow() {
        if (static_cast<std::uint32_t>(low_) < 0xff000000u ||
            (low_ >> 32) != 0u) {
            const auto carry = static_cast<std::uint8_t>(low_ >> 32);
            std::uint8_t pending = cache_;
            do {
                out_.push_back(static_cast<std::uint8_t>(pending + carry));
                pending = 0xffu;
            } while (--cacheSize_ != 0u);
            cache_ = static_cast<std::uint8_t>(
                    static_cast<std::uint32_t>(low_) >> 24);
        }
        ++cacheSize_;
        low_ = static_cast<std::uint64_t>(
                static_cast<std::uint32_t>(low_) << 8);
    }

    std::uint64_t low_ = 0u;
    std::uint32_t range_ = 0xffffffffu;
    std::uint8_t cache_ = 0u;
    std::uint64_t cacheSize_ = 1u;
    std::vector<std::uint8_t> out_;
    double *cost_ = nullptr;
};

class Decoder {
public:
    explicit Decoder(const std::vector<std::uint8_t> &bytes) : bytes_(bytes) {
        for (int index = 0; index < 4; ++index) {
            code_ = (code_ << 8) | Next();
        }
    }

    int Bit(BitModel &model) {
        const int bit = Raw(model.p);
        Update(model, bit);
        return bit;
    }

    int Raw(std::uint32_t probabilityOfOne) {
        const std::uint32_t bound = (range_ >> 16) * (65536u - probabilityOfOne);
        int bit = 0;
        if (code_ < bound) {
            range_ = bound;
        } else {
            code_ -= bound;
            range_ -= bound;
            bit = 1;
        }
        while (range_ < (1u << 24)) {
            range_ <<= 8;
            code_ = (code_ << 8) | Next();
        }
        return bit;
    }

    std::uint32_t Direct(unsigned bits) {
        std::uint32_t value = 0u;
        for (unsigned index = 0u; index < bits; ++index) {
            value = (value << 1) | static_cast<std::uint32_t>(Raw(32768u));
        }
        return value;
    }

private:
    std::uint32_t Next() {
        const std::uint32_t value =
                position_ < bytes_.size() ? bytes_[position_] : 0u;
        ++position_;
        return value;
    }

    const std::vector<std::uint8_t> &bytes_;
    std::size_t position_ = 0u;
    std::uint32_t code_ = 0u;
    std::uint32_t range_ = 0xffffffffu;
};

// One coder interface for both directions keeps the encoder and the decoder
// in lockstep: every model below runs the same code either way.
class Coder {
public:
    explicit Coder(Encoder *encoder) : encoder_(encoder) {}
    explicit Coder(Decoder *decoder) : decoder_(decoder) {}

    bool Encoding() const { return encoder_ != nullptr; }

    int Bit(BitModel &model, int bit = 0) {
        if (encoder_ != nullptr) {
            encoder_->Bit(model, bit);
            return bit;
        }
        return decoder_->Bit(model);
    }

    std::uint32_t Direct(std::uint32_t value, unsigned bits) {
        if (encoder_ != nullptr) {
            encoder_->Direct(value, bits);
            return value;
        }
        return decoder_->Direct(bits);
    }

    void SetCostSink(double *cost) {
        if (encoder_ != nullptr) {
            encoder_->SetCostSink(cost);
        }
    }

    // A value below `count`, every value equally likely.
    std::uint32_t Uniform(std::uint32_t value, std::uint32_t count) {
        std::uint32_t low = 0u;
        std::uint32_t high = count;
        while (high - low > 1u) {
            const std::uint32_t middle = low + (high - low) / 2u;
            const auto probabilityOfOne = static_cast<std::uint32_t>(
                    (static_cast<std::uint64_t>(high - middle) << 16) / (high - low));
            int bit = value >= middle ? 1 : 0;
            if (encoder_ != nullptr) {
                encoder_->Raw(probabilityOfOne, bit);
            } else {
                bit = decoder_->Raw(probabilityOfOne);
            }
            if (bit != 0) {
                low = middle;
            } else {
                high = middle;
            }
        }
        return low;
    }

private:
    Encoder *encoder_ = nullptr;
    Decoder *decoder_ = nullptr;
};

inline unsigned BitLength(std::uint64_t value) {
    unsigned length = 0u;
    while (value != 0u) {
        ++length;
        value >>= 1u;
    }
    return length;
}

// Elias-gamma shaped unsigned integers with an adaptive model per length
// step and per mantissa bit.
struct UIntModel {
    std::array<BitModel, 34> length{};
    std::array<std::array<BitModel, 33>, 34> mantissa{};

    std::uint32_t Code(Coder &coder, std::uint32_t value = 0u) {
        const std::uint64_t shifted = static_cast<std::uint64_t>(value) + 1u;
        unsigned bits = BitLength(shifted);
        if (coder.Encoding()) {
            for (unsigned index = 1u; index < 33u; ++index) {
                const int more = bits > index ? 1 : 0;
                coder.Bit(length[index], more);
                if (more == 0) {
                    break;
                }
            }
        } else {
            bits = 1u;
            while (bits < 33u && coder.Bit(length[bits]) != 0) {
                ++bits;
            }
        }
        std::uint64_t result = 1u;
        for (unsigned index = bits - 1u; index-- > 0u;) {
            const int bit = static_cast<int>((shifted >> index) & 1u);
            result = (result << 1u) |
                     static_cast<std::uint64_t>(coder.Bit(
                             mantissa[bits][bits - 2u - index], bit));
        }
        return static_cast<std::uint32_t>(result - 1u);
    }
};

struct SIntModel {
    BitModel zero;
    BitModel negative;
    UIntModel magnitude;

    std::int64_t Code(Coder &coder, std::int64_t value = 0) {
        if (coder.Bit(zero, value == 0 ? 1 : 0) != 0) {
            return 0;
        }
        const bool isNegative = coder.Bit(negative, value < 0 ? 1 : 0) != 0;
        const std::uint64_t absolute = value < 0
                ? static_cast<std::uint64_t>(-(value + 1)) + 1u
                : static_cast<std::uint64_t>(value);
        const std::uint32_t magnitudeValue =
                magnitude.Code(coder, static_cast<std::uint32_t>(absolute - 1u));
        const std::int64_t result =
                static_cast<std::int64_t>(magnitudeValue) + 1;
        return isNegative ? -result : result;
    }
};

// A symbol below 2^bits through a binary tree of adaptive models.
template <unsigned Bits>
struct TreeModel {
    std::array<BitModel, (1u << Bits)> nodes{};

    std::uint32_t Code(Coder &coder, std::uint32_t value = 0u) {
        std::uint32_t node = 1u;
        for (unsigned index = Bits; index-- > 0u;) {
            const int bit = static_cast<int>((value >> index) & 1u);
            node = (node << 1u) |
                   static_cast<std::uint32_t>(coder.Bit(nodes[node], bit));
        }
        return node - (1u << Bits);
    }
};

struct StringModel {
    UIntModel length;
    std::array<TreeModel<8>, 4> characters{};  // context: class of previous

    static unsigned Class(unsigned char previous) {
        if (previous >= 'a' && previous <= 'z') return 1u;
        if (previous >= 'A' && previous <= 'Z') return 2u;
        if (previous >= '0' && previous <= '9') return 3u;
        return 0u;
    }

    // A string of at most `maximum` bytes. Decoding a longer one reads
    // nothing past its length and sets *tooLong; the caller refuses to
    // encode one.
    std::string Code(Coder &coder, const std::string &value, std::size_t maximum, bool *tooLong) {
        const std::uint32_t count = length.Code(
                coder, static_cast<std::uint32_t>(std::min<std::size_t>(value.size(), maximum)));
        std::string result;
        if (count > maximum) {
            *tooLong = true;
            return result;
        }
        result.reserve(count);
        unsigned char previous = 0u;
        for (std::uint32_t index = 0u; index < count; ++index) {
            const auto character = static_cast<unsigned char>(
                    coder.Encoding() ? value[index] : 0);
            previous = static_cast<unsigned char>(
                    characters[Class(previous)].Code(coder, character));
            result.push_back(static_cast<char>(previous));
        }
        return result;
    }
};

// A string from a short list of usual values, or spelled out.
struct KnownStringModel {
    TreeModel<4> choice;  // 0..14 = list index, 15 = spelled out

    std::string Code(Coder &coder,
                     StringModel &spelled,
                     const std::vector<std::string_view> &known,
                     const std::string &value,
                     std::size_t maximum,
                     bool *tooLong) {
        std::uint32_t index = 15u;
        if (coder.Encoding()) {
            for (std::size_t candidate = 0u;
                 candidate < known.size() && candidate < 15u; ++candidate) {
                if (known[candidate] == value) {
                    index = static_cast<std::uint32_t>(candidate);
                    break;
                }
            }
        }
        index = choice.Code(coder, index);
        if (index < 15u) {
            return index < known.size() ? std::string(known[index])
                                        : std::string{};
        }
        return spelled.Code(coder, value, maximum, tooLong);
    }
};

}  // namespace forevertas::share::detail

#endif
