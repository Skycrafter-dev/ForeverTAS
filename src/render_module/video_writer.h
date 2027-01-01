#pragma once

// Writes RGBA frames to an MP4 file, AV1 or H.264. AV1 (SVT-AV1, with this
// file's own MP4 writer) keeps the most detail for the size; H.264
// (OpenH264, minimp4 muxes) plays on every device. Small and
// self-contained, so a release needs no ffmpeg.

#include <cstddef>
#include <memory>
#include <string>

namespace forevertas_module {

enum class VideoCodec { Av1, H264 };

class VideoWriter {
public:
    VideoWriter();
    ~VideoWriter();
    VideoWriter(const VideoWriter &) = delete;
    VideoWriter &operator=(const VideoWriter &) = delete;

    // width and height must be even. bitrateKbps 0: constant quality (the
    // codec's own good setting); else that average bitrate (H.264 only).
    bool Open(const std::string &path, int width, int height,
              int framesPerSecond, VideoCodec codec, int bitrateKbps,
              std::string *error);
    // Or AV1 another encoder made (the GPU's): its sequence header, then
    // its temporal units with WriteEncoded.
    bool OpenEncoded(const std::string &path, int width, int height, int framesPerSecond,
                     const unsigned char *sequenceHeader, std::size_t sequenceHeaderSize, std::string *error);
    bool WriteEncoded(const unsigned char *bytes, std::size_t size, bool key, std::string *error);
    // rgba: width * height pixels, top row first.
    bool Write(const unsigned char *rgba, std::string *error);
    bool Close(std::string *error);

    struct State;

private:
    std::unique_ptr<State> state_;
};

}  // namespace forevertas_module
