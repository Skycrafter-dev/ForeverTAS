#pragma once

// Pure preflight until apply(): named Point placement, or an edit of the
// *active* Point/cuboid. Never use the separately edited Triggers-panel row.
#include "app/cuboid_target_model.h"
#include "app/local_program.h"
#include "app/search_controller.h"
#include "searches/algorithm_registry.h"
#include "viewer/race_viewer_controller.h"
#include <QJsonObject>
#include <QQuaternion>
#include <QVector3D>
#include <cmath>

namespace forevertas::app {
class LocalTargetGeometry {
public:
    static bool supports(const QString &k) {
        return k == QLatin1String("point_place_v1") || k == QLatin1String("target_translate_v1") ||
               k == QLatin1String("target_resize_v1") || k == QLatin1String("target_radial_v1");
    }
    LocalTargetGeometry(SearchController &s, viewer::RaceViewerController &v) : search_(s), race_(v) {}
    bool pending() const { return pending_; }
    QString stage(const LocalProgramStep &s) {
        const auto &f = s.fields;
        auto *boxes = search_.cuboidTargets();
        if (!pending_) {
            id_ = search_.evaluationTargetId();
            const auto v = search_.evaluationTargetSettings();
            if (id_ == QLatin1String(kPointTargetEvaluationId)) {
                bool x = false, y = false, z = false;
                pos_ = QVector3D(v.value("x").toString().toDouble(&x), v.value("y").toString().toDouble(&y),
                                 v.value("z").toString().toDouble(&z));
                if (!x || !y || !z || !finite(pos_)) return QStringLiteral("The current point has invalid coordinates.");
            } else if (id_ == QLatin1String(kVolumeEntryEvaluationId) && boxes && boxes->selectedIndex() >= 0) {
                index_ = boxes->selectedIndex(); const auto row = boxes->selectedTarget();
                boxId_ = row.value("id").toString();
                pos_ = row.value("center").value<QVector3D>();
                size_ = row.value("size").value<QVector3D>();
                turn_ = row.value("rotation").value<QQuaternion>();
            }
        }
        const bool point = s.kind == QLatin1String("point_place_v1");
        const bool resize = s.kind == QLatin1String("target_resize_v1");
        const bool isPoint = point || usePoint_ || id_ == QLatin1String(kPointTargetEvaluationId);
        if (f.contains("target_kind")) {
            const auto kind=f.value("target_kind");
            if (s.kind!=QLatin1String("target_translate_v1") || !kind.isString() ||
                (kind.toString()!=QLatin1String("point") && kind.toString()!=QLatin1String("box")))
                return QStringLiteral("Select a Point or box to move.");
            if ((kind.toString()==QLatin1String("point"))!=isPoint)
                return QStringLiteral("The named target is not the selected one.");
        }
        if (!isPoint && (id_ != QLatin1String(kVolumeEntryEvaluationId) || !boxes || !boxes->editingEnabled() ||
                         index_ < 0 || boxId_.isEmpty()))
            return QStringLiteral("Select a Point or a box target first.");
        if (point && pending_ && !usePoint_ && id_ != QLatin1String(kPointTargetEvaluationId))
            return QStringLiteral("Finish editing this box before switching to Point.");
        if (resize && isPoint) return QStringLiteral("A Point has no size. Select a box to resize it.");
        const auto enumIs = [&](const char *name, const char *a, const char *b) {
            return f.value(name).isString() && (f.value(name).toString() == QLatin1String(a) || f.value(name).toString() == QLatin1String(b));
        };
        const auto validFields = [&](const QStringList &names, const char *key, double max) {
            int n=0;
            for (auto it=f.begin();it!=f.end();++it) {
                if (it.key() == QLatin1String(key) || it.key()==QLatin1String("target_kind")) continue;
                if (!names.contains(it.key()) || !it.value().isDouble() || !std::isfinite(it.value().toDouble()) ||
                    std::abs(it.value().toDouble()) > max) return false;
                ++n;
            }
            return n>0;
        };
        const auto real = [&](const char *k){ return f.value(k).toDouble(); };
        if (s.kind == QLatin1String("target_radial_v1")) {
            if (!race_.loaded() || race_.loading()) return QStringLiteral("Open a run first.");
            const double meters=real("distance_m");
            if(f.size()!=2 || !enumIs("direction","closer","further") || !f.value("distance_m").isDouble() ||
               !std::isfinite(meters) || meters<0.0001 || meters>2000)
                return QStringLiteral("Give a target distance from 0.0001 to 2000 metres.");
            const auto car=race_.carPosition();
            const auto delta=pos_-car;
            const double distance=std::hypot(double(delta.x()),double(delta.y()),double(delta.z()));
            if(!finite(car)||!std::isfinite(distance)||distance<0.000001)
                return QStringLiteral("The target is at the car; there is no radial direction.");
            // Geometry is three-dimensional. “Closer” never crosses the car
            // or pushes an already very close target *away* to the stop.
            const double change=f.value("direction").toString()=="closer" ?
                -std::min(meters,std::max(0.,distance-0.01)) : meters;
            const auto next=pos_+delta*float(change/distance);
            if(!finite(next)||std::abs(next.x())>1000000||std::abs(next.y())>1000000||std::abs(next.z())>1000000)
                return QStringLiteral("The resulting coordinates are outside the map range.");
            pos_=next;moving_=true;
        } else if (resize) {
            if (!enumIs("mode","add","set") || !validFields({"length_m","width_m","height_m"},"mode",2000))
                return QStringLiteral("Give the box dimensions in metres.");
            // Box creation places its long axis along the dominant horizontal
            // travel axis. Label the axes the same way at the selected tick.
            if ((f.contains("length_m") || f.contains("width_m")) && !basis()) return directionError();
            const auto along = turn_.conjugated().rotatedVector(ahead_);
            const int lengthAxis = std::abs(along.x()) >= std::abs(along.z()) ? 0 : 2;
            const bool add = f.value("mode").toString() == QLatin1String("add");
            for (const auto &a : {std::pair{"length_m",lengthAxis},std::pair{"width_m",2-lengthAxis},std::pair{"height_m",1}}) {
                if (!f.contains(a.first)) continue;
                const double val=(add?size_[a.second]:0.)+real(a.first);
                if (val < 0.01 || val > 2000) return QStringLiteral("A box dimension must end between 0.01 and 2000 m.");
                size_[a.second]=float(val);
            }
            sizing_ = true;
        } else {
            if (!enumIs("frame","world","car")) return QStringLiteral("Specify world coordinates or offsets from the car.");
            const bool world = f.value("frame").toString() == QLatin1String("world");
            const QStringList keys = world ? QStringList{"x_m","y_m","z_m"} : QStringList{"ahead_m","left_m","up_m"};
            if (!validFields(keys,"frame",world && point ? 1000000. : 2000.))
                return QStringLiteral("The coordinates or offsets are outside their range.");
            if (point && world && !(f.contains("x_m") && f.contains("y_m") && f.contains("z_m")))
                return QStringLiteral("Give all three world coordinates.");
            QVector3D offset;
            if (world) offset = QVector3D(real("x_m"),real("y_m"),real("z_m"));
            else {
                if (!race_.loaded() || race_.loading()) return QStringLiteral("Open a run first.");
                if ((real("ahead_m") || real("left_m")) && !basis()) return directionError();
                offset = float(real("ahead_m")) * ahead_ + float(real("left_m")) * left_ + QVector3D(0,float(real("up_m")),0);
            }
            const auto next = (point ? (world ? QVector3D() : race_.carPosition()) : pos_) + offset;
            if (!finite(next) || std::abs(next.x()) > 1000000 || std::abs(next.y()) > 1000000 || std::abs(next.z()) > 1000000)
                return QStringLiteral("The resulting coordinates are outside the map range.");
            pos_ = next; moving_ = true;
            if (point) usePoint_ = true;
        }
        pending_ = true; return {};
    }
    QString apply(QStringList &done) const {
        const bool point = usePoint_ || id_ == QLatin1String(kPointTargetEvaluationId);
        if (point) {
            if (id_ != QLatin1String(kPointTargetEvaluationId)) {
                search_.setEvaluationTargetId(QString::fromLatin1(kPointTargetEvaluationId));
                if (search_.evaluationTargetId() != QLatin1String(kPointTargetEvaluationId)) return QStringLiteral("Point could not be selected.");
                done << QStringLiteral("Target switched to Point");
            }
            search_.setEvaluationTargetSetting("x",num(pos_.x()));
            search_.setEvaluationTargetSetting("y",num(pos_.y()));
            search_.setEvaluationTargetSetting("z",num(pos_.z()));
            const auto v=search_.evaluationTargetSettings();
            if (QVector3D(v.value("x").toFloat(),v.value("y").toFloat(),v.value("z").toFloat()) != pos_)
                return QStringLiteral("Point coordinates were not applied.");
            done << QStringLiteral("Point at %1, %2, %3 m").arg(num(pos_.x()),num(pos_.y()),num(pos_.z()));
        } else {
            auto *b=search_.cuboidTargets();
            if (!b || b->selectedIndex()!=index_ || b->selectedTarget().value("id").toString()!=boxId_)
                return QStringLiteral("The selected box changed.");
            for (int i=0;i<3;++i) {
                const auto axis=QString(QChar("xyz"[i]));
                if(moving_) b->setCenterComponent(index_,axis,num(pos_[i]));
                if(sizing_) b->setSizeComponent(index_,axis,num(size_[i]));
            }
            const auto row=b->selectedTarget();
            if ((moving_ && row.value("center").value<QVector3D>() != pos_) || (sizing_ && row.value("size").value<QVector3D>() != size_))
                return QStringLiteral("The selected box could not be updated.");
            if(moving_) done << QStringLiteral("Moved selected box");
            if(sizing_) done << QStringLiteral("Resized selected box");
        }
        if (byHeading_) done << QStringLiteral("using heading below 1 m/s");
        return {};
    }
private:
    static bool finite(const QVector3D &v) {return std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z());}
    static QString num(double v){return QString::number(v,'g',9);}
    static QString directionError(){return QStringLiteral("No direction at the current replay tick.");}
    bool basis(){
        if (!race_.loaded() || race_.loading()) return false;
        ahead_=race_.carVelocity();ahead_.setY(0);
        if (!finite(ahead_)) return false;
        if(ahead_.lengthSquared()<1.f){ahead_=race_.carHeading();ahead_.setY(0);byHeading_=true;}
        if(!finite(ahead_)||ahead_.lengthSquared()<1e-6f)return false;
        ahead_.normalize();
        left_=QVector3D::crossProduct(QVector3D(0,1,0),ahead_);
        return true;
    }
    SearchController &search_;viewer::RaceViewerController &race_;
    QString id_,boxId_;int index_=-1;
    QVector3D pos_,size_,ahead_,left_;QQuaternion turn_;
    bool pending_=false,usePoint_=false,moving_=false,sizing_=false,byHeading_=false;
};
}
