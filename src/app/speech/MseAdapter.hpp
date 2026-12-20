#pragma once
// Drop-in replacement for ftvoice::MoonshineAdapter: the same methods, backed by
// the pinned mse engine library (libmse.so / mse.dll, C ABI, no dependencies).
// The engine reads the same 8 Moonshine Small streaming files (download-v1.json)
// and verifies their SHA-256 when the model is opened. Results depend only on
// the audio (block sizes and partial requests do not change the final).
// Run on one ASR worker, not the UI/audio callback.
#include "mse.h"
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif
namespace ftvoice {
struct MseSnapshot {
  std::string text;
  bool final = false;
  // Genuine decoder scores (natural log): one per token of `text`, plus the
  // end-of-text decision. Empty for partials.
  std::vector<std::int32_t> tokens;
  std::vector<float> logprobs;
  float eosLogprob = 0.0f;
  bool ended = false;  // false when the length limit cut the transcript
  // Finals only (mse 1.0.2 N-best): [0] is this final itself, then up to MSE_NBEST_MAX - 1 other
  // readings, best first by total log-probability (see mse_stream_nbest in mse.h).
  struct Hypothesis {
    std::string text;
    std::vector<std::int32_t> tokens;
    std::vector<float> logprobs;
    float eosLogprob = 0.0f;
    bool ended = false;
    double totalLogprob = 0.0;
  };
  std::vector<Hypothesis> hypotheses;
};
class MseAdapter {
  using OpenFn = int (*)(const char *, unsigned, mse_model **, char *, size_t);
  using CloseFn = void (*)(mse_model *);
  using VersionFn = const char *(*)(void);
  using NewFn = mse_stream *(*)(const mse_model *);
  using FreeFn = void (*)(mse_stream *);
  using AddFn = int (*)(mse_stream *, const float *, size_t);
  using ResultFn = int (*)(mse_stream *, mse_result *);
  using NBestFn = int (*)(mse_stream *, mse_hypothesis *, int, int *);
#if defined(_WIN32)
  HMODULE lib_ = nullptr;
#else
  void *lib_ = nullptr;
#endif
  OpenFn open_ = nullptr;
  CloseFn close_ = nullptr;
  VersionFn version_ = nullptr;
  NewFn new_ = nullptr;
  FreeFn free_ = nullptr;
  AddFn add_ = nullptr;
  ResultFn partial_ = nullptr, final_ = nullptr;
  NBestFn nbest_ = nullptr;
  mse_model *model_ = nullptr;
  mse_stream *stream_ = nullptr;

  template <class T> void symbol(T &ref, const char *name) {
#if defined(_WIN32)
    ref = reinterpret_cast<T>(reinterpret_cast<void *>(GetProcAddress(lib_, name)));
#else
    ref = reinterpret_cast<T>(dlsym(lib_, name));
#endif
    if (!ref) throw std::runtime_error(std::string("Speech engine export unavailable: ") + name);
  }
  void loadRuntime(const std::filesystem::path &lib) {
    if (!lib.is_absolute()) throw std::invalid_argument("Trusted absolute speech engine path required");
#if defined(_WIN32)
    lib_ = LoadLibraryExW(lib.wstring().c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib_) throw std::runtime_error("Speech engine library could not be loaded");
#else
    lib_ = dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib_) {
      const char *e = dlerror();
      throw std::runtime_error(std::string("Speech engine library could not be loaded: ") + (e ? e : "unknown"));
    }
#endif
    symbol(version_, "mse_version");
    if (std::strcmp(version_(), MSE_VERSION) != 0) throw std::runtime_error(std::string("Unexpected speech engine version: ") + version_());
    symbol(open_, "mse_model_open");
    symbol(close_, "mse_model_close");
    symbol(new_, "mse_stream_new");
    symbol(free_, "mse_stream_free");
    symbol(add_, "mse_stream_add_f32");
    symbol(partial_, "mse_stream_partial");
    symbol(final_, "mse_stream_final");
    symbol(nbest_, "mse_stream_nbest");
  }
  void closeAll() noexcept {
    abort();
    if (model_ && close_) { close_(model_); model_ = nullptr; }
    if (lib_) {
#if defined(_WIN32)
      FreeLibrary(lib_);
#else
      dlclose(lib_);
#endif
      lib_ = nullptr;
    }
  }
  static void checked(int r, const char *where) {
    if (r != MSE_OK) throw std::runtime_error(std::string(where) + " failed (" + std::to_string(r) + ")");
  }
  static MseSnapshot copy(const mse_result &r, bool final) {
    MseSnapshot s;
    s.text = r.text ? r.text : "";
    s.final = final;
    if (final) {
      s.tokens.assign(r.tokens, r.tokens + r.token_count);
      if (r.logprobs) s.logprobs.assign(r.logprobs, r.logprobs + r.token_count);
      s.eosLogprob = r.eos_logprob;
      s.ended = r.ended != 0;
    }
    return s;
  }

 public:
  // The engine is always single-threaded per stream; kept for call compatibility.
  static void UseSingleThreadRuntime() {}
  MseAdapter(const MseAdapter &) = delete;
  MseAdapter &operator=(const MseAdapter &) = delete;
  // Runtime only (no model): the pinned library loads and is the expected version.
  explicit MseAdapter(const std::filesystem::path &lib) {
    try { loadRuntime(lib); } catch (...) { closeAll(); throw; }
  }
  // Loads the model; refuses a missing or damaged model folder with a readable message.
  MseAdapter(const std::filesystem::path &lib, const std::filesystem::path &models) {
    try {
      if (!models.is_absolute()) throw std::invalid_argument("Trusted absolute model path required");
      loadRuntime(lib);
      char err[256] = {0};
      const auto utf = models.u8string();
      if (open_(reinterpret_cast<const char *>(utf.c_str()), 0, &model_, err, sizeof err) != MSE_OK || !model_)
        throw std::runtime_error(err[0] ? err : "Speech model could not be opened");
    } catch (...) { closeAll(); throw; }
  }
  ~MseAdapter() { closeAll(); }
  void begin() {
    if (stream_) throw std::runtime_error("Already listening");
    if (!model_) throw std::runtime_error("No speech model");
    stream_ = new_(model_);
    if (!stream_) throw std::runtime_error("Could not start the speech stream");
  }
  // 16 kHz mono float samples in [-1, 1].
  void add(const float *pcm, std::size_t count) {
    if (!stream_ || !pcm || !count) throw std::invalid_argument("Invalid audio/frame state");
    checked(add_(stream_, pcm, count), "mse_stream_add_f32");
  }
  MseSnapshot partial() {
    if (!stream_) throw std::runtime_error("No active stream");
    mse_result r{};
    checked(partial_(stream_, &r), "mse_stream_partial");
    return copy(r, false);
  }
  MseSnapshot finish() {
    if (!stream_) throw std::runtime_error("No active stream");
    try {
      mse_result r{};
      checked(final_(stream_, &r), "mse_stream_final");
      MseSnapshot s = copy(r, true);
      mse_hypothesis h[MSE_NBEST_MAX];
      int count = 0;
      checked(nbest_(stream_, h, MSE_NBEST_MAX, &count), "mse_stream_nbest");
      for (int k = 0; k < count; ++k) {
        MseSnapshot::Hypothesis x;
        x.text = h[k].text ? h[k].text : "";
        x.tokens.assign(h[k].tokens, h[k].tokens + h[k].token_count);
        if (h[k].logprobs) x.logprobs.assign(h[k].logprobs, h[k].logprobs + h[k].token_count);
        x.eosLogprob = h[k].eos_logprob;
        x.ended = h[k].ended != 0;
        x.totalLogprob = h[k].total_logprob;
        s.hypotheses.push_back(std::move(x));
      }
      abort();
      return s;
    } catch (...) { abort(); throw; }
  }
  void abort() noexcept {
    if (stream_ && free_) { free_(stream_); stream_ = nullptr; }
  }
  const char *engineVersion() const { return version_ ? version_() : ""; }
};
}  // namespace ftvoice
