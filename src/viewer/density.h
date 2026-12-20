#ifndef FOREVERTAS_VIEWER_DENSITY_H
#define FOREVERTAS_VIEWER_DENSITY_H

#include <QQuickAttachedPropertyPropagator>
#include <QtQml/qqml.h>

namespace forevertas::viewer {

// How dense a panel's content is (QML attached: Density.compact), handed
// down to everything in it: a panel set compact (its header's button) has
// its controls shorter and closer together, its section titles and
// explanations hidden (the Help panel has them), at the same text size.
class Density : public QQuickAttachedPropertyPropagator {
    Q_OBJECT
    Q_PROPERTY(bool compact READ compact WRITE setCompact RESET resetCompact NOTIFY compactChanged FINAL)

public:
    explicit Density(QObject *parent = nullptr);

    static Density *qmlAttachedProperties(QObject *object);

    bool compact() const { return compact_; }
    void setCompact(bool value);
    void resetCompact();

signals:
    void compactChanged();

protected:
    void attachedParentChange(QQuickAttachedPropertyPropagator *newParent,
                              QQuickAttachedPropertyPropagator *oldParent) override;

private:
    void inheritCompact(bool value);
    void propagateCompact();

    bool compact_ = false;
    bool explicit_ = false;
};

}  // namespace forevertas::viewer

QML_DECLARE_TYPEINFO(forevertas::viewer::Density, QML_HAS_ATTACHED_PROPERTIES)

#endif
