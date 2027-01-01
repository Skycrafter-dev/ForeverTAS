// Encodes moving synthetic frames with VideoWriter, no GPU needed:
//   forevertas-video-writer-check OUT.mp4 av1|h264 [WIDTH HEIGHT FPS FRAMES]
// Prints the file's size; exit 0 when the writer finished it.
#include "video_writer.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s OUT.mp4 av1|h264 [WIDTH HEIGHT FPS FRAMES]\n", argv[0]);
        return 2;
    }
    const int width = argc > 3 ? std::atoi(argv[3]) : 640;
    const int height = argc > 4 ? std::atoi(argv[4]) : 360;
    const int fps = argc > 5 ? std::atoi(argv[5]) : 30;
    const int frames = argc > 6 ? std::atoi(argv[6]) : 90;
    const auto codec = std::string(argv[2]) == "h264" ? forevertas_module::VideoCodec::H264
                                                      : forevertas_module::VideoCodec::Av1;
    forevertas_module::VideoWriter writer;
    std::string error;
    const auto start = std::chrono::steady_clock::now();
    if (!writer.Open(argv[1], width, height, fps, codec, 0, &error)) {
        std::fprintf(stderr, "open: %s\n", error.c_str());
        return 1;
    }
    std::vector<unsigned char> rgba(static_cast<std::size_t>(width) * height * 4);
    for (int frame = 0; frame < frames; ++frame) {
        // a gradient with a square crossing it, and some grain
        unsigned seed = 12345u + static_cast<unsigned>(frame);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                seed = seed * 1103515245u + 12345u;
                unsigned char *p = &rgba[(static_cast<std::size_t>(y) * width + x) * 4];
                const bool square = std::abs(x - frame * width / frames) < height / 8 && std::abs(y - height / 2) < height / 8;
                const int grain = static_cast<int>(seed >> 28);
                p[0] = static_cast<unsigned char>(square ? 230 : (x * 255 / width + grain) & 255);
                p[1] = static_cast<unsigned char>(square ? 40 : (y * 255 / height + grain) & 255);
                p[2] = static_cast<unsigned char>(square ? 40 : 128 + grain);
                p[3] = 255;
            }
        if (!writer.Write(rgba.data(), &error)) {
            std::fprintf(stderr, "frame %d: %s\n", frame, error.c_str());
            return 1;
        }
    }
    if (!writer.Close(&error)) {
        std::fprintf(stderr, "close: %s\n", error.c_str());
        return 1;
    }
    std::FILE *file = std::fopen(argv[1], "rb");
    long size = 0;
    if (file != nullptr) {
        std::fseek(file, 0, SEEK_END);
        size = std::ftell(file);
        std::fclose(file);
    }
    std::printf("%s: %d frames, %ld bytes, %.1f s\n", argv[1], frames, size,
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    return size > 0 ? 0 : 1;
}
