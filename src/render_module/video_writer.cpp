#include "video_writer.h"

#include <EbSvtAv1Enc.h>
#include <wels/codec_api.h>

#define MINIMP4_IMPLEMENTATION
#include "minimp4.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace forevertas_module {
namespace {

int WriteToFile(int64_t offset, const void *buffer, size_t size, void *token) {
    std::FILE *file = static_cast<std::FILE *>(token);
#if defined(_WIN32)
    if (_fseeki64(file, offset, SEEK_SET) != 0) return 1;
#else
    if (fseeko(file, static_cast<off_t>(offset), SEEK_SET) != 0) return 1;
#endif
    return std::fwrite(buffer, 1, size, file) == size ? 0 : 1;
}

std::FILE *OpenFile(const std::string &path) {
#if defined(_WIN32)
    return _wfopen(std::filesystem::u8path(path).wstring().c_str(), L"wb");
#else
    return std::fopen(path.c_str(), "wb");
#endif
}

// BT.709 limited range, as players expect for HD video.
void RgbaToI420(const unsigned char *rgba, int width, int height,
                unsigned char *y, unsigned char *u, unsigned char *v) {
    for (int row = 0; row < height; ++row) {
        const unsigned char *pixel = rgba + static_cast<std::size_t>(row) * width * 4;
        unsigned char *line = y + static_cast<std::size_t>(row) * width;
        for (int column = 0; column < width; ++column, pixel += 4) {
            line[column] = static_cast<unsigned char>(
                    (47 * pixel[0] + 157 * pixel[1] + 16 * pixel[2] + 4096 + 128) >> 8);
        }
    }
    const int chromaWidth = width / 2;
    for (int row = 0; row < height / 2; ++row) {
        for (int column = 0; column < chromaWidth; ++column) {
            int r = 0, g = 0, b = 0;
            for (int dy = 0; dy < 2; ++dy) {
                const unsigned char *pixel = rgba +
                        (static_cast<std::size_t>(row * 2 + dy) * width + column * 2) * 4;
                r += pixel[0] + pixel[4];
                g += pixel[1] + pixel[5];
                b += pixel[2] + pixel[6];
            }
            r /= 4;
            g /= 4;
            b /= 4;
            u[row * chromaWidth + column] = static_cast<unsigned char>(
                    (-26 * r - 87 * g + 112 * b + 32768 + 128) >> 8);
            v[row * chromaWidth + column] = static_cast<unsigned char>(
                    (112 * r - 102 * g - 10 * b + 32768 + 128) >> 8);
        }
    }
}


// (for testing: FTRM_AV1_PRESET, FTRM_AV1_CRF, FTRM_H264_QP try other settings)
int Setting(const char *name, int fallback) {
    const char *value = std::getenv(name);
    return value != nullptr && *value != '\0' ? std::atoi(value) : fallback;
}

// ---- MP4 with one AV1 track (the AV1 ISOBMFF binding) ----------------------
// mdat first, written as the frames come (64-bit size, patched at the end),
// then moov: each frame its own chunk, 64-bit offsets.
class Av1Mp4 {
public:
    bool Open(std::FILE *file, int width, int height, int framesPerSecond) {
        file_ = file;
        width_ = width;
        height_ = height;
        delta_ = 90000u / static_cast<std::uint32_t>(framesPerSecond);
        Bytes ftyp;
        Box(&ftyp, "ftyp", [&](Bytes *b) {
            Tag(b, "isom");
            U32(b, 0x200);
            for (const char *brand : {"isom", "iso6", "av01", "mp41"}) Tag(b, brand);
        });
        // mdat: size 1 = a 64-bit size follows (set at the end)
        U32(&ftyp, 1);
        Tag(&ftyp, "mdat");
        mdatAt_ = ftyp.size() - 8u;
        U64(&ftyp, 0);
        at_ = ftyp.size();
        return Put(ftyp);
    }

    // The sequence header OBU, for av1C (from the encoder's stream header).
    bool SetSequenceHeader(const unsigned char *data, std::size_t size) {
        for (std::size_t at = 0; at < size;) {
            Obu obu;
            if (!ReadObu(data + at, size - at, &obu)) return false;
            if (obu.type == 1) {
                sequenceHeader_.assign(data + at, data + at + obu.total);
                return ParseSequenceHeader(data + at + obu.headerSize, obu.total - obu.headerSize);
            }
            at += obu.total;
        }
        return false;
    }

    // One temporal unit (one shown frame), its temporal delimiter left out.
    bool WriteSample(const unsigned char *data, std::size_t size, bool key) {
        Bytes sample;
        bool picture = false;   // a frame (header) OBU: else not a temporal unit
        for (std::size_t at = 0; at < size;) {
            Obu obu;
            if (!ReadObu(data + at, size - at, &obu) || obu.total == 0u) return false;
            if (obu.type != 2) sample.insert(sample.end(), data + at, data + at + obu.total);
            picture |= obu.type == 3 || obu.type == 6;
            at += obu.total;
        }
        if (sample.empty()) return true;
        if (!picture) return false;
        offsets_.push_back(at_);
        sizes_.push_back(static_cast<std::uint32_t>(sample.size()));
        if (key) sync_.push_back(static_cast<std::uint32_t>(sizes_.size()));
        at_ += sample.size();
        return Put(sample);
    }

    bool Close() {
        if (file_ == nullptr || sequenceHeader_.empty()) return false;
        // the mdat's size
        Bytes size;
        U64(&size, at_ - mdatAt_);
        if (!Seek(mdatAt_ + 8u) || !Put(size) || !Seek(at_)) return false;
        const std::uint64_t count = sizes_.size();
        const std::uint64_t duration = count * delta_;
        const std::uint64_t movieDuration = duration * 1000u / 90000u;
        Bytes moov;
        Box(&moov, "moov", [&](Bytes *b) {
            Full(b, "mvhd", 0, 0, [&](Bytes *m) {
                U32(m, 0); U32(m, 0); U32(m, 1000); U32(m, static_cast<std::uint32_t>(movieDuration));
                U32(m, 0x00010000); U16(m, 0x0100); U16(m, 0); U32(m, 0); U32(m, 0);
                Matrix(m);
                for (int i = 0; i < 6; ++i) U32(m, 0);
                U32(m, 2);
            });
            Box(b, "trak", [&](Bytes *t) {
                Full(t, "tkhd", 0, 3, [&](Bytes *k) {
                    U32(k, 0); U32(k, 0); U32(k, 1); U32(k, 0); U32(k, static_cast<std::uint32_t>(movieDuration));
                    U32(k, 0); U32(k, 0); U16(k, 0); U16(k, 0); U16(k, 0); U16(k, 0);
                    Matrix(k);
                    U32(k, static_cast<std::uint32_t>(width_) << 16);
                    U32(k, static_cast<std::uint32_t>(height_) << 16);
                });
                Box(t, "mdia", [&](Bytes *d) {
                    Full(d, "mdhd", 0, 0, [&](Bytes *h) {
                        U32(h, 0); U32(h, 0); U32(h, 90000); U32(h, static_cast<std::uint32_t>(duration));
                        U16(h, 0x55C4);   // "und"
                        U16(h, 0);
                    });
                    Full(d, "hdlr", 0, 0, [&](Bytes *h) {
                        U32(h, 0); Tag(h, "vide"); U32(h, 0); U32(h, 0); U32(h, 0);
                        for (const char c : std::string("VideoHandler")) h->push_back(static_cast<unsigned char>(c));
                        h->push_back(0);
                    });
                    Box(d, "minf", [&](Bytes *n) {
                        Full(n, "vmhd", 0, 1, [&](Bytes *v) { U16(v, 0); U16(v, 0); U16(v, 0); U16(v, 0); });
                        Box(n, "dinf", [&](Bytes *i) {
                            Full(i, "dref", 0, 0, [&](Bytes *r) {
                                U32(r, 1);
                                Full(r, "url ", 0, 1, [](Bytes *) {});
                            });
                        });
                        Box(n, "stbl", [&](Bytes *s) { SampleTable(s); });
                    });
                });
            });
        });
        return Put(moov);
    }

private:
    using Bytes = std::vector<unsigned char>;
    struct Obu {
        int type = 0;
        std::size_t headerSize = 0;   // header and size field
        std::size_t total = 0;
    };

    static void U16(Bytes *b, std::uint32_t v) { b->push_back(v >> 8 & 255); b->push_back(v & 255); }
    static void U32(Bytes *b, std::uint32_t v) { U16(b, v >> 16); U16(b, v & 0xFFFF); }
    static void U64(Bytes *b, std::uint64_t v) { U32(b, static_cast<std::uint32_t>(v >> 32)); U32(b, static_cast<std::uint32_t>(v)); }
    static void Tag(Bytes *b, const char *tag) { b->insert(b->end(), tag, tag + 4); }
    static void Matrix(Bytes *b) {
        for (const std::uint32_t v : {0x00010000u, 0u, 0u, 0u, 0x00010000u, 0u, 0u, 0u, 0x40000000u}) U32(b, v);
    }
    template <class Fill> static void Box(Bytes *b, const char *tag, Fill fill) {
        const std::size_t at = b->size();
        U32(b, 0);
        Tag(b, tag);
        fill(b);
        const std::uint32_t size = static_cast<std::uint32_t>(b->size() - at);
        for (int i = 0; i < 4; ++i) (*b)[at + i] = static_cast<unsigned char>(size >> (24 - 8 * i));
    }
    template <class Fill> static void Full(Bytes *b, const char *tag, int version, std::uint32_t flags, Fill fill) {
        Box(b, tag, [&](Bytes *x) {
            U32(x, static_cast<std::uint32_t>(version) << 24 | flags);
            fill(x);
        });
    }

    static bool ReadObu(const unsigned char *data, std::size_t size, Obu *obu) {
        if (size < 1) return false;
        obu->type = data[0] >> 3 & 15;
        std::size_t at = 1u + ((data[0] & 4) != 0 ? 1u : 0u);
        if ((data[0] & 2) == 0) {   // no size field: the rest
            obu->headerSize = at;
            obu->total = size;
            return at <= size;
        }
        std::uint64_t length = 0;
        for (int i = 0; i < 8; ++i) {
            if (at >= size) return false;
            const unsigned char byte = data[at++];
            length |= static_cast<std::uint64_t>(byte & 127) << (7 * i);
            if ((byte & 128) == 0) break;
        }
        obu->headerSize = at;
        obu->total = at + length;
        return obu->total <= size;
    }

    // seq_profile, and the first operating point's level and tier.
    bool ParseSequenceHeader(const unsigned char *data, std::size_t size) {
        std::size_t bit = 0;
        const auto read = [&](int count) {
            std::uint32_t value = 0;
            for (int i = 0; i < count; ++i, ++bit) {
                const unsigned char byte = bit / 8 < size ? data[bit / 8] : 0;
                value = value << 1 | (byte >> (7 - bit % 8) & 1);
            }
            return value;
        };
        profile_ = read(3);
        read(1);   // still_picture
        if (read(1) != 0) {   // reduced_still_picture_header
            level_ = read(5);
            return bit / 8 < size;
        }
        bool decoderModel = false;
        std::uint32_t bufferDelayLength = 0;
        if (read(1) != 0) {   // timing_info_present_flag
            read(32); read(32);
            if (read(1) != 0) {   // equal_picture_interval: uvlc
                int zeros = 0;
                while (read(1) == 0 && zeros < 32) ++zeros;
                read(zeros);
            }
            decoderModel = read(1) != 0;
            if (decoderModel) {
                bufferDelayLength = read(5) + 1;
                read(32); read(5); read(5);
            }
        }
        const bool initialDisplayDelay = read(1) != 0;
        const std::uint32_t points = read(5) + 1;
        for (std::uint32_t i = 0; i < points; ++i) {
            read(12);
            const std::uint32_t level = read(5);
            const std::uint32_t tier = level > 7 ? read(1) : 0;
            if (i == 0) {
                level_ = level;
                tier_ = tier;
            }
            if (decoderModel && read(1) != 0) {
                read(static_cast<int>(bufferDelayLength));
                read(static_cast<int>(bufferDelayLength));
                read(1);
            }
            if (initialDisplayDelay && read(1) != 0) read(4);
        }
        return bit / 8 < size;
    }

    void SampleTable(Bytes *s) {
        Full(s, "stsd", 0, 0, [&](Bytes *d) {
            U32(d, 1);
            Box(d, "av01", [&](Bytes *e) {
                for (int i = 0; i < 6; ++i) e->push_back(0);
                U16(e, 1);   // data_reference_index
                U16(e, 0); U16(e, 0); U32(e, 0); U32(e, 0); U32(e, 0);
                U16(e, static_cast<std::uint32_t>(width_));
                U16(e, static_cast<std::uint32_t>(height_));
                U32(e, 0x00480000); U32(e, 0x00480000); U32(e, 0);
                U16(e, 1);
                const std::string name = "AOM Coding";
                e->push_back(static_cast<unsigned char>(name.size()));
                for (std::size_t i = 0; i < 31; ++i)
                    e->push_back(i < name.size() ? static_cast<unsigned char>(name[i]) : 0);
                U16(e, 0x0018);
                U16(e, 0xFFFF);
                Box(e, "av1C", [&](Bytes *c) {
                    c->push_back(0x81);   // marker, version 1
                    c->push_back(static_cast<unsigned char>(profile_ << 5 | level_));
                    // tier; 8 bits; not monochrome; 4:2:0; chroma sample position unknown
                    c->push_back(static_cast<unsigned char>(tier_ << 7 | 1 << 3 | 1 << 2));
                    c->push_back(0);
                    c->insert(c->end(), sequenceHeader_.begin(), sequenceHeader_.end());
                });
                // BT.709, limited range, as the frames are converted
                Box(e, "colr", [&](Bytes *c) {
                    Tag(c, "nclx");
                    U16(c, 1); U16(c, 1); U16(c, 1);
                    c->push_back(0);
                });
            });
        });
        Full(s, "stts", 0, 0, [&](Bytes *t) {
            U32(t, 1);
            U32(t, static_cast<std::uint32_t>(sizes_.size()));
            U32(t, delta_);
        });
        Full(s, "stss", 0, 0, [&](Bytes *t) {
            U32(t, static_cast<std::uint32_t>(sync_.size()));
            for (const std::uint32_t index : sync_) U32(t, index);
        });
        Full(s, "stsc", 0, 0, [&](Bytes *t) {
            U32(t, 1);
            U32(t, 1); U32(t, 1); U32(t, 1);
        });
        Full(s, "stsz", 0, 0, [&](Bytes *t) {
            U32(t, 0);
            U32(t, static_cast<std::uint32_t>(sizes_.size()));
            for (const std::uint32_t size : sizes_) U32(t, size);
        });
        Full(s, "co64", 0, 0, [&](Bytes *t) {
            U32(t, static_cast<std::uint32_t>(offsets_.size()));
            for (const std::uint64_t offset : offsets_) U64(t, offset);
        });
    }

    bool Put(const Bytes &bytes) {
        return bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), file_) == bytes.size();
    }
    bool Seek(std::uint64_t at) {
#if defined(_WIN32)
        return _fseeki64(file_, static_cast<long long>(at), SEEK_SET) == 0;
#else
        return fseeko(file_, static_cast<off_t>(at), SEEK_SET) == 0;
#endif
    }

    std::FILE *file_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    std::uint32_t delta_ = 1500;
    std::uint64_t mdatAt_ = 0;
    std::uint64_t at_ = 0;
    Bytes sequenceHeader_;
    std::uint32_t profile_ = 0, level_ = 0, tier_ = 0;
    std::vector<std::uint64_t> offsets_;
    std::vector<std::uint32_t> sizes_;
    std::vector<std::uint32_t> sync_;
};

}  // namespace

struct VideoWriter::State {
    std::FILE *file = nullptr;
    VideoCodec codec = VideoCodec::Av1;
    // H.264
    ISVCEncoder *encoder = nullptr;
    MP4E_mux_t *mux = nullptr;
    mp4_h26x_writer_t writer{};
    bool writerOpen = false;
    // AV1
    EbComponentType *av1 = nullptr;
    bool av1Initialized = false;
    Av1Mp4 av1File;
    bool encoded = false;   // AV1 from another encoder (OpenEncoded)
    int width = 0;
    int height = 0;
    int framesPerSecond = 60;
    long long frame = 0;
    std::vector<unsigned char> yuv;
};

namespace {

// The AV1 encoder on the CPU (when the GPU has none): constant quality,
// tuned for the eye. Measured on 1080p60 TMUF footage on a 6-core CPU:
// preset 10 (of 0, slowest, to 13) at CRF 35 encodes faster than the video
// plays, at about 16 Mbit/s; preset 4 at CRF 22 kept a little more grain at
// three times the size and a third of the speed.
bool OpenAv1(VideoWriter::State &s, std::string *error) {
    // (only its errors on stderr, not its settings banner)
#if defined(_WIN32)
    if (std::getenv("SVT_LOG") == nullptr) _putenv("SVT_LOG=1");
#else
    setenv("SVT_LOG", "1", 0);
#endif
    EbSvtAv1EncConfiguration config{};
    if (svt_av1_enc_init_handle(&s.av1, &config) != EB_ErrorNone || s.av1 == nullptr) {
        *error = "the AV1 encoder could not start";
        return false;
    }
    const std::string width = std::to_string(s.width), height = std::to_string(s.height);
    const std::string fps = std::to_string(s.framesPerSecond);
    const std::string preset = std::to_string(Setting("FTRM_AV1_PRESET", 10));
    const std::string crf = std::to_string(Setting("FTRM_AV1_CRF", 35));
    const std::string keyint = std::to_string(s.framesPerSecond * 5);
    const std::pair<const char *, const char *> parameters[] = {
            {"width", width.c_str()}, {"height", height.c_str()},
            {"fps-num", fps.c_str()}, {"fps-denom", "1"},
            {"input-depth", "8"}, {"preset", preset.c_str()},
            {"crf", crf.c_str()}, {"tune", "0"},
            {"keyint", keyint.c_str()},
            {"color-primaries", "1"}, {"transfer-characteristics", "1"},
            {"matrix-coefficients", "1"}, {"color-range", "0"}};
    for (const auto &[name, value] : parameters) {
        if (svt_av1_enc_parse_parameter(&config, name, value) != EB_ErrorNone) {
            *error = std::string("the AV1 encoder refused ") + name + " " + value;
            return false;
        }
    }
    // (for testing: FTRM_AV1_EXTRA="name=value,name=value" tries more of SVT-AV1's settings)
    if (const char *extra = std::getenv("FTRM_AV1_EXTRA")) {
        std::string list = extra;
        for (std::size_t at = 0; at < list.size();) {
            std::size_t end = list.find(',', at);
            if (end == std::string::npos) end = list.size();
            const std::string item = list.substr(at, end - at);
            const std::size_t equals = item.find('=');
            if (equals != std::string::npos &&
                svt_av1_enc_parse_parameter(&config, item.substr(0, equals).c_str(),
                                            item.substr(equals + 1).c_str()) != EB_ErrorNone) {
                *error = "the AV1 encoder refused " + item;
                return false;
            }
            at = end + 1;
        }
    }
    if (svt_av1_enc_set_parameter(s.av1, &config) != EB_ErrorNone || svt_av1_enc_init(s.av1) != EB_ErrorNone) {
        *error = "the AV1 encoder rejected the video settings";
        return false;
    }
    s.av1Initialized = true;
    EbBufferHeaderType *header = nullptr;
    if (svt_av1_enc_stream_header(s.av1, &header) != EB_ErrorNone || header == nullptr) {
        *error = "the AV1 encoder gave no stream header";
        return false;
    }
    const bool parsed = s.av1File.SetSequenceHeader(header->p_buffer, header->n_filled_len);
    svt_av1_enc_stream_header_release(header);
    if (!parsed) {
        *error = "the AV1 stream header could not be read";
        return false;
    }
    if (!s.av1File.Open(s.file, s.width, s.height, s.framesPerSecond)) {
        *error = "the MP4 file could not be started";
        return false;
    }
    return true;
}

// The packets ready (all of them, to the last, when done).
bool DrainAv1(VideoWriter::State &s, bool done, std::string *error) {
    for (;;) {
        EbBufferHeaderType *packet = nullptr;
        const EbErrorType result = svt_av1_enc_get_packet(s.av1, &packet, done ? 1 : 0);
        if (result == EB_NoErrorEmptyQueue) return true;
        if (result != EB_ErrorNone || packet == nullptr) {
            *error = "a video frame could not be encoded";
            return false;
        }
        const bool last = (packet->flags & EB_BUFFERFLAG_EOS) != 0;
        bool okay = true;
        if (packet->n_filled_len > 0) {
            okay = s.av1File.WriteSample(packet->p_buffer, packet->n_filled_len,
                                         packet->pic_type == EB_AV1_KEY_PICTURE);
        }
        svt_av1_enc_release_out_buffer(&packet);
        if (!okay) {
            *error = "a video frame could not be written";
            return false;
        }
        if (last) return true;
    }
}

bool OpenH264(VideoWriter::State &s, int bitrateKbps, std::string *error) {
    if (WelsCreateSVCEncoder(&s.encoder) != 0 || s.encoder == nullptr) {
        *error = "the H.264 encoder could not start";
        return false;
    }
    SEncParamExt parameters;
    s.encoder->GetDefaultParams(&parameters);
    // Made for a file, not a call: the encoder's slowest, best search, CABAC
    // (High profile) and 4 reference frames; constant quality (QP 20) unless
    // a bitrate is asked. (OpenH264 2.7 refuses its "non real time" usage.)
    parameters.iUsageType = CAMERA_VIDEO_REAL_TIME;
    parameters.iComplexityMode = HIGH_COMPLEXITY;
    parameters.iEntropyCodingModeFlag = 1;
    parameters.iNumRefFrame = 4;
    parameters.iPicWidth = s.width;
    parameters.iPicHeight = s.height;
    parameters.fMaxFrameRate = static_cast<float>(s.framesPerSecond);
    parameters.bEnableFrameSkip = false;
    parameters.uiIntraPeriod = static_cast<unsigned>(s.framesPerSecond * 5);
    parameters.iMultipleThreadIdc = 0;
    parameters.eSpsPpsIdStrategy = CONSTANT_ID;
    parameters.iSpatialLayerNum = 1;
    SSpatialLayerConfig &layer = parameters.sSpatialLayers[0];
    layer.iVideoWidth = s.width;
    layer.iVideoHeight = s.height;
    layer.fFrameRate = static_cast<float>(s.framesPerSecond);
    layer.uiProfileIdc = PRO_HIGH;
    layer.uiLevelIdc = LEVEL_UNKNOWN;
    // BT.709, limited range, as the frames are converted (else players guess)
    layer.bVideoSignalTypePresent = true;
    layer.uiVideoFormat = VF_UNDEF;
    layer.bFullRange = false;
    layer.bColorDescriptionPresent = true;
    layer.uiColorPrimaries = CP_BT709;
    layer.uiTransferCharacteristics = TRC_BT709;
    layer.uiColorMatrix = CM_BT709;
    if (bitrateKbps > 0) {
        parameters.iRCMode = RC_QUALITY_MODE;
        parameters.iTargetBitrate = bitrateKbps * 1000;
        parameters.iMaxBitrate = UNSPECIFIED_BIT_RATE;
        layer.iSpatialBitrate = bitrateKbps * 1000;
        layer.iMaxSpatialBitrate = UNSPECIFIED_BIT_RATE;
    } else {
        parameters.iRCMode = RC_OFF_MODE;
        layer.iDLayerQp = Setting("FTRM_H264_QP", 20);
    }
    if (s.encoder->InitializeExt(&parameters) != 0) {
        *error = "the H.264 encoder rejected the video settings";
        return false;
    }
    int format = videoFormatI420;
    s.encoder->SetOption(ENCODER_OPTION_DATAFORMAT, &format);
    s.mux = MP4E_open(0, 0, s.file, WriteToFile);
    if (s.mux == nullptr ||
        mp4_h26x_write_init(&s.writer, s.mux, s.width, s.height, 0) != MP4E_STATUS_OK) {
        *error = "the MP4 file could not be started";
        return false;
    }
    s.writerOpen = true;
    return true;
}

}  // namespace

VideoWriter::VideoWriter() : state_(std::make_unique<State>()) {}

VideoWriter::~VideoWriter() {
    std::string ignored;
    Close(&ignored);
}

bool VideoWriter::Open(const std::string &path, int width, int height,
                       int framesPerSecond, VideoCodec codec, int bitrateKbps,
                       std::string *error) {
    State &s = *state_;
    if (width <= 0 || height <= 0 || width % 2 != 0 || height % 2 != 0 ||
        framesPerSecond <= 0) {
        *error = "the video size must be even and the frame rate positive";
        return false;
    }
    s.file = OpenFile(path);
    if (s.file == nullptr) {
        *error = "the video file could not be created";
        return false;
    }
    s.codec = codec;
    s.width = width;
    s.height = height;
    s.framesPerSecond = framesPerSecond;
    s.yuv.resize(static_cast<std::size_t>(width) * height * 3 / 2);
    return codec == VideoCodec::Av1 ? OpenAv1(s, error) : OpenH264(s, bitrateKbps, error);
}

bool VideoWriter::OpenEncoded(const std::string &path, int width, int height, int framesPerSecond,
                              const unsigned char *sequenceHeader, std::size_t sequenceHeaderSize,
                              std::string *error) {
    State &s = *state_;
    if (width <= 0 || height <= 0 || framesPerSecond <= 0) {
        *error = "the video size and frame rate must be positive";
        return false;
    }
    s.file = OpenFile(path);
    if (s.file == nullptr) {
        *error = "the video file could not be created";
        return false;
    }
    s.codec = VideoCodec::Av1;
    s.encoded = true;
    s.width = width;
    s.height = height;
    s.framesPerSecond = framesPerSecond;
    if (!s.av1File.SetSequenceHeader(sequenceHeader, sequenceHeaderSize)) {
        *error = "the GPU encoder's AV1 sequence header could not be read";
        return false;
    }
    if (!s.av1File.Open(s.file, width, height, framesPerSecond)) {
        *error = "the MP4 file could not be started";
        return false;
    }
    return true;
}

bool VideoWriter::WriteEncoded(const unsigned char *bytes, std::size_t size, bool key, std::string *error) {
    State &s = *state_;
    if (!s.encoded || !s.av1File.WriteSample(bytes, size, key)) {
        *error = "a video frame could not be written";
        return false;
    }
    return true;
}

bool VideoWriter::Write(const unsigned char *rgba, std::string *error) {
    State &s = *state_;
    unsigned char *y = s.yuv.data();
    unsigned char *u = y + static_cast<std::size_t>(s.width) * s.height;
    unsigned char *v = u + static_cast<std::size_t>(s.width) * s.height / 4;
    RgbaToI420(rgba, s.width, s.height, y, u, v);
    if (s.codec == VideoCodec::Av1) {
        EbSvtIOFormat planes{};
        planes.luma = y;
        planes.cb = u;
        planes.cr = v;
        planes.y_stride = static_cast<std::uint32_t>(s.width);
        planes.cb_stride = planes.cr_stride = static_cast<std::uint32_t>(s.width / 2);
        EbBufferHeaderType picture{};
        picture.size = sizeof picture;
        picture.p_buffer = reinterpret_cast<std::uint8_t *>(&planes);
        picture.n_filled_len = picture.n_alloc_len = static_cast<std::uint32_t>(s.yuv.size());
        picture.pts = s.frame;
        picture.pic_type = EB_AV1_INVALID_PICTURE;
        if (svt_av1_enc_send_picture(s.av1, &picture) != EB_ErrorNone) {
            *error = "a video frame could not be encoded";
            return false;
        }
        ++s.frame;
        return DrainAv1(s, false, error);
    }
    SSourcePicture picture{};
    picture.iPicWidth = s.width;
    picture.iPicHeight = s.height;
    picture.iColorFormat = videoFormatI420;
    picture.iStride[0] = s.width;
    picture.iStride[1] = s.width / 2;
    picture.iStride[2] = s.width / 2;
    picture.pData[0] = y;
    picture.pData[1] = u;
    picture.pData[2] = v;
    picture.uiTimeStamp = s.frame * 1000 / s.framesPerSecond;
    SFrameBSInfo info{};
    if (s.encoder->EncodeFrame(&picture, &info) != cmResultSuccess) {
        *error = "a video frame could not be encoded";
        return false;
    }
    ++s.frame;
    if (info.eFrameType == videoFrameTypeSkip) return true;
    const unsigned duration = static_cast<unsigned>(90000 / s.framesPerSecond);
    for (int layer = 0; layer < info.iLayerNum; ++layer) {
        const SLayerBSInfo &bits = info.sLayerInfo[layer];
        const unsigned char *nal = bits.pBsBuf;
        for (int index = 0; index < bits.iNalCount; ++index) {
            const int length = bits.pNalLengthInByte[index];
            if (mp4_h26x_write_nal(&s.writer, nal, length, duration) != MP4E_STATUS_OK) {
                *error = "a video frame could not be written";
                return false;
            }
            nal += length;
        }
    }
    return true;
}

bool VideoWriter::Close(std::string *error) {
    State &s = *state_;
    bool okay = true;
    if (s.encoded && s.file != nullptr) {
        okay &= s.av1File.Close();
        s.encoded = false;
    }
    if (s.av1 != nullptr) {
        if (s.av1Initialized && s.file != nullptr) {
            // the frames the encoder still holds, then the file's index
            EbBufferHeaderType end{};
            end.size = sizeof end;
            end.flags = EB_BUFFERFLAG_EOS;
            end.pic_type = EB_AV1_INVALID_PICTURE;
            std::string ignored;
            okay &= svt_av1_enc_send_picture(s.av1, &end) == EB_ErrorNone && DrainAv1(s, true, &ignored);
            okay &= s.av1File.Close();
        }
        if (s.av1Initialized) svt_av1_enc_deinit(s.av1);
        svt_av1_enc_deinit_handle(s.av1);
        s.av1 = nullptr;
        s.av1Initialized = false;
    }
    if (s.writerOpen) {
        mp4_h26x_write_close(&s.writer);
        s.writerOpen = false;
    }
    if (s.mux != nullptr) {
        okay &= MP4E_close(s.mux) == MP4E_STATUS_OK;
        s.mux = nullptr;
    }
    if (s.encoder != nullptr) {
        s.encoder->Uninitialize();
        WelsDestroySVCEncoder(s.encoder);
        s.encoder = nullptr;
    }
    if (s.file != nullptr) {
        okay &= std::fclose(s.file) == 0;
        s.file = nullptr;
    }
    if (!okay) *error = "the video file could not be finished";
    return okay;
}

}  // namespace forevertas_module
