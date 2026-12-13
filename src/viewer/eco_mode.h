#ifndef FOREVERTAS_VIEWER_ECO_MODE_H
#define FOREVERTAS_VIEWER_ECO_MODE_H

#include <QObject>
#include <QString>

#include <cstdint>

namespace forevertas::viewer {

// Eco mode, for graphics cards with little memory: In-game loads only when
// the race view is set to it. The cards' run previews show the run's outline
// instead, and the In-game view keeps no map but the one it shows, which it
// lets go when another view is chosen. On by itself on a card with less
// than 4 GB (RenderModuleDeviceMemory), else as chosen.
class EcoMode : public QObject {
    Q_OBJECT

public:
    static EcoMode &Instance();
    // Below this, a card is small (cards sold as 4 GB have a little less).
    static constexpr std::uint64_t kSmallCardBytes = 3584ull << 20u;

    bool on() const;
    // Not chosen: on by itself when the card is small.
    bool automatic() const;
    void setOn(bool on);
    // The In-game graphics card's memory, as "2 GB" ("" when not known).
    static QString CardMemoryText();

signals:
    void changed();

private:
    EcoMode() = default;
};

}  // namespace forevertas::viewer

#endif
