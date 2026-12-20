// Private CPU recognizer subprocess. Only accepts bounded PCM on stdio.
// No microphone, network or app commands. A bad native SDK cannot crash the UI.
#include <sherpa-onnx/c-api/c-api.h>
#include "parakeet_vocabulary.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace {
using Clock = std::chrono::steady_clock;
using Rec = SherpaOnnxOfflineRecognizer;
constexpr size_t maxFrames = 16000u * 120;
std::mutex output;
void line(const std::string &text) {
    std::lock_guard<std::mutex> lock(output);
    std::cout << text << '\n' << std::flush;
}
void decode(const Rec *rec, char kind, uint64_t turn, std::vector<float> audio) {
    const auto start = Clock::now();
    const auto del = &SherpaOnnxDestroyOfflineStream;
    // Do not inject command vocabulary into a partial; use the same encoder
    // and decoder on both streams. No fallback rewriting or second model.
    std::unique_ptr<const SherpaOnnxOfflineStream, decltype(del)> stream(
        kind=='F' ? SherpaOnnxCreateOfflineStreamWithHotwords(rec,kFinalHotwords)
                  : SherpaOnnxCreateOfflineStream(rec),del);
    std::string result="null";
    if (stream) {
        SherpaOnnxAcceptWaveformOffline(stream.get(),16000,audio.data(),static_cast<int32_t>(audio.size()));
        SherpaOnnxDecodeOfflineStream(rec,stream.get());
        if (const char *json=SherpaOnnxGetOfflineStreamResultAsJson(stream.get())) {
            result=json;
            SherpaOnnxDestroyOfflineStreamResultJson(json);
        }
    }
    const auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
    line("{\"kind\":\""+std::string(1,kind)+"\",\"id\":"+std::to_string(turn)+",\"frames\":"+
         std::to_string(audio.size())+",\"us\":"+std::to_string(us)+",\"result\":"+result+"}");
}
int serve(const std::string &root,int threads) {
    // All four paths are absolute and selected by the verified host manifest.
    const auto encoder=root+"/encoder.int8.onnx",decoder=root+"/decoder.int8.onnx",
        joiner=root+"/joiner.int8.onnx",tokens=root+"/tokens.txt";
    SherpaOnnxOfflineRecognizerConfig config{};
    config.feat_config.sample_rate=16000;config.feat_config.feature_dim=128;
    config.model_config.transducer.encoder=encoder.c_str();
    config.model_config.transducer.decoder=decoder.c_str();
    config.model_config.transducer.joiner=joiner.c_str();
    config.model_config.tokens=tokens.c_str();config.model_config.model_type="nemo_transducer";
    config.model_config.provider="cpu";config.model_config.num_threads=std::clamp(threads,1,2);
    // sherpa's offline NeMo API returns one hypothesis (not a scored N-best
    // list). Never synthesize alternatives from token probabilities or silence.
    config.decoding_method="modified_beam_search";config.max_active_paths=4;
    config.hotwords_score=1.5f;
    // The pinned implementation recognizes official pre-tokenized pieces,
    // requiring no auxiliary segmentation model/GPU or runtime download.
    config.model_config.modeling_unit="cjkchar";
    const auto del=&SherpaOnnxDestroyOfflineRecognizer;
    std::unique_ptr<const Rec,decltype(del)> rec(SherpaOnnxCreateOfflineRecognizer(&config),del);
    if(!rec)return 2;
    line("{\"ready\":true,\"protocol\":1}");
    // Separate streams share the read-only NeMo model/ORT sessions. Only a
    // single optional partial can be in flight; finals never wait for it.
    std::thread partial;
    std::atomic<bool> partialBusy{false};
    int status=0;
    for(char header[96];std::cin.getline(header,sizeof(header));) {
        std::istringstream input(header);char kind;uint64_t turn;size_t n;std::string junk;
        if(!(input>>kind>>turn>>n)||input>>junk||(kind!='P'&&kind!='F')||n==0||n>maxFrames){status=3;break;}
        std::vector<unsigned char> bytes(n*2);
        if(!std::cin.read(reinterpret_cast<char*>(bytes.data()),static_cast<std::streamsize>(bytes.size()))){status=3;break;}
        std::vector<float> wave(n);
        for(size_t i=0;i<n;++i){
            const int v=bytes[2*i]|(int(bytes[2*i+1])<<8);
            wave[i]=static_cast<float>(v>=32768?v-65536:v)/32768.f;
        }
        if(kind=='F'){ decode(rec.get(),kind,turn,std::move(wave));continue; }
        if(partialBusy.exchange(true))continue;
        if(partial.joinable())partial.join();
        partial=std::thread([&,turn,audio=std::move(wave)]() mutable {
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__linux__)
            (void)nice(5);
#endif
            decode(rec.get(),'P',turn,std::move(audio));partialBusy.store(false);
        });
    }
    if(partial.joinable())partial.join();
    return status;
}
}
#ifdef _WIN32
int wmain(int argc,wchar_t **argv){
    if(argc!=3)return 1;
    _setmode(_fileno(stdin),_O_BINARY);_setmode(_fileno(stdout),_O_BINARY);
    const auto u8=std::filesystem::path(argv[1]).u8string();
    return serve(std::string(u8.begin(),u8.end()),_wtoi(argv[2]));
}
#else
int main(int argc,char **argv){return argc==3?serve(argv[1],std::atoi(argv[2])):1;}
#endif
