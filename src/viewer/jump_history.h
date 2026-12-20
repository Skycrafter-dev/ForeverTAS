#pragma once
#include <QString>
#include <QList>
#include <algorithm>
namespace forevertas::viewer {
// The controller owns one history. Only completed, deliberate seeks enter it:
// a rendered frame, continuously advancing playback and tick steps do not.
class JumpHistory {
    quint64 generation_=0; QString run_; QList<qint64> prior_;
    void scope(quint64 revision,const QString &run){
        if(revision!=generation_||run!=run_){clear();generation_=revision;run_=run;}
    }
public:
    void clear(){prior_.clear();run_.clear();generation_=0;}
    void record(quint64 revision,const QString& run,qint64 from,qint64 actual){
        scope(revision,run);if(actual==from)return;
        if(prior_.empty()||prior_.last()!=from)prior_.push_back(from);
        if(prior_.size()>16)prior_.removeFirst();
    }
    qint64 back(quint64 revision,const QString& run,qint64 now){
        scope(revision,run);
        while(!prior_.empty()){auto t=prior_.takeLast();if(t!=now)return t;}
        return std::max<qint64>(0,now-1000);
    }
};
}
