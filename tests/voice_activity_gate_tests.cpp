#include "app/voice_activity_gate.h"
#include "app/voice_overlap_tail.h"
#include <iostream>
#include <cstdlib>
using forevertas::app::VoiceActivityGate;

int main(){
    using E=VoiceActivityGate::Edge;
    auto require=[](bool ok,const char *why){if(!ok){std::cerr<<why<<"\n";std::exit(1);}};
    QByteArray silence(320,0), voiced(320,0);
    for(int i=0;i<160;++i)qToLittleEndian<qint16>((i%16<8)?4200:-4200,voiced.data()+2*i);
    for(int ms : {400,700,1000,2000}){
        VoiceActivityGate g;g.setPauseMs(ms);
        int start=0,end=0,bytes=0;
        auto consume=[&](E e,const QByteArray &pcm){
            if(e==E::Start){++start;require(pcm.size()==24*320,"cold onset lost bounded pre-roll");}
            if(e==E::End)++end;
            bytes+=int(pcm.size()); return true;
        };
        for(int i=0;i<1000;++i)g.push(silence,consume);
        require(start==0 && bytes==0,"silence reached decoder");
        g.push(voiced,consume);g.push(silence,consume);
        require(start==0,"isolated transient activated speech");
        for(int i=0;i<10;++i){g.push(voiced.left(238),consume);g.push(voiced.mid(238),consume);}
        require(start==1 && end==0,"start/fragment boundary incorrect");
        for(int i=0;i<ms/10-1;++i)g.push(silence,consume);
        require(end==0,"early endpoint");
        g.push(silence,consume);require(end==1,"pause setting ignored");
        g.reset();bytes=0;g.push(voiced,consume);g.reset();g.push(voiced,consume);g.push(voiced,consume);
        require(start==1 && bytes==0,"muting retained prior onset");
    }
    {
        VoiceActivityGate g;g.setPauseMs(400);
        int start=0,end=0;
        auto consume=[&](E e,const QByteArray &){start+=e==E::Start;end+=e==E::End;return true;};
        auto tone=[](int amplitude){QByteArray b(320,0);for(int i=0;i<160;++i)qToLittleEndian<qint16>(i%16<8?amplitude:-amplitude,b.data()+2*i);return b;};
        for(int i=0;i<350;i++)g.push(tone(650+(i%7-3)*13),consume); // ventilation, ~0.02 RMS
        require(start==0 && end==0,"steady fan falsely latched the gate");
        for(int i=0;i<30;i++)g.push(tone(i%3==0?1050:1550),consume);
        require(start==1,"quieter speech over the room noise was lost");
        for(int i=0;i<65;i++)g.push(tone(655),consume);
        require(end==1,"speech never ended over continuing ventilation");
    }
    {
        using namespace forevertas::app;
        VoiceOverlapTail tail; VoiceInputMeter meter; bool overflow=false;
        for(int i=0;i<380;++i){meter.record(silence,VoiceFrameSource::Microphone);tail.append(silence);}
        const auto first=tail.take(overflow);
        if(overflow){std::cerr<<"silence falsely reported lost utterance\n";}
        // Input accounting is independent of whether the drained chunk has speech.
        meter.record(silence,VoiceFrameSource::Buffered);
        if(meter.frames!=380*160){std::cerr<<"buffered PCM counted as a fresh microphone frame\n";}
        require(!overflow && meter.frames==380*160,"overlap accounting or silence detection regressed");
        require(first.size()<=320*24,"silent pre-roll grew without bound");
        for(int i=0;i<380;++i)tail.append(silence);
        for(int i=0;i<45;++i)tail.append(voiced);
        const auto second=tail.take(overflow);require(!overflow && second.endsWith(voiced) && second.size()>=45*320,"real short overlap lost");
        for(int i=0;i<250;++i)tail.append(voiced);
        (void)tail.take(overflow);require(overflow,"long true overlap was silently truncated");
    }
    {
        // Input lost while the app was busy: the end of a sentence whose start is missing opens nothing
        // ("don't start the search" must not become "start the search"); the next sentence does.
        VoiceActivityGate g;g.setPauseMs(400);
        int start=0,end=0;
        auto consume=[&](E e,const QByteArray &){start+=e==E::Start;end+=e==E::End;return true;};
        for(int i=0;i<200;++i)g.push(silence,consume);
        g.missedInput();
        for(int i=0;i<120;++i)g.push(voiced,consume);
        for(int i=0;i<39;++i)g.push(silence,consume);
        for(int i=0;i<30;++i)g.push(voiced,consume);
        require(start==0,"the rest of a clipped sentence opened a command");
        for(int i=0;i<60;++i)g.push(silence,consume);
        for(int i=0;i<30;++i)g.push(voiced,consume);
        for(int i=0;i<45;++i)g.push(silence,consume);
        require(start==1&&end==1,"nothing opens any more after lost input");
        // Lost in silence: the very next command counts.
        g.missedInput();for(int i=0;i<40;++i)g.push(silence,consume);
        for(int i=0;i<30;++i)g.push(voiced,consume);
        require(start==2,"a command after a stall in silence was ignored");
        // A room that got louder during the stall never pauses: the gate learns it again instead of staying shut.
        VoiceActivityGate room;room.setPauseMs(400);start=end=0;
        auto fan=[](int i){QByteArray b(320,0);const int a=900+(i%7-3)*13;for(int k=0;k<160;++k)qToLittleEndian<qint16>(k%16<8?a:-a,b.data()+2*k);return b;};
        room.missedInput();for(int i=0;i<2200;++i)room.push(fan(i),consume);
        require(start==0,"a louder room opened a command");
        for(int i=0;i<30;++i)room.push(voiced,consume);
        require(start==1,"the gate stayed shut in a louder room");
    }
    {
        using namespace forevertas::app;
        VoiceOverlapTail tail;bool overflow=true;
        for(int i=0;i<100;++i)tail.append(silence);
        tail.missedInput();(void)tail.take(overflow);require(!overflow,"lost silence reported as a lost command");
        for(int i=0;i<100;++i)tail.append(silence);
        for(int i=0;i<20;++i)tail.append(voiced);
        tail.missedInput();(void)tail.take(overflow);require(overflow,"a command lost between two others was not reported");
    }
    std::cout<<"pass: quiet, transient, onset/pre-roll, fragmentation, endpoints (400/700/1000/2000 ms), mute reset\n";
}
