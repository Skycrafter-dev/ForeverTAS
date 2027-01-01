#pragma once
#include "app/voice_activity_gate.h"
#include <utility>
namespace forevertas::app {
enum class VoiceFrameSource { Microphone, Buffered };
struct VoiceInputMeter {
    quint64 frames=0;
    void record(const QByteArray &pcm,VoiceFrameSource origin) {
        if(origin==VoiceFrameSource::Microphone)frames+=quint64(pcm.size()/2);
    }
};
// Only between one command's endpoint and re-arming; never persisted.
class VoiceOverlapTail {
    QByteArray bytes_;
    bool overflow_=false,heardSpeech_=false;
    VoiceActivityGate onset_;
public:
    void append(const QByteArray &pcm){
        if(overflow_)return;
        if(!heardSpeech_)onset_.push(pcm,[this](VoiceActivityGate::Edge edge,const QByteArray &){
            if(edge==VoiceActivityGate::Edge::Start)heardSpeech_=true;
            return !heardSpeech_;
        });
        bytes_+=pcm;
        if(!heardSpeech_ && bytes_.size()>320*24)bytes_.remove(0,bytes_.size()-320*24);
        else if(bytes_.size()>64000){bytes_.clear();overflow_=true;}
    }
    void clear(){bytes_.clear();overflow_=false;heardSpeech_=false;onset_.reset();}
    // Input was lost: a command that had begun is reported as overflow, and none starts before a pause.
    void missedInput(){bytes_.clear();overflow_=overflow_||heardSpeech_;heardSpeech_=false;onset_.missedInput();}
    QByteArray take(bool &overflow){overflow=overflow_;auto out=std::move(bytes_);clear();return out;}
};
}
