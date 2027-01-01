#include "evaluators/trigger_entry_events.h"

#include <atomic>
#include <cmath>
#include <iostream>

using namespace forevertas;

int main() {
    ConditionTrigger box;
    box.name = "Low box";
    box.sizeX = box.sizeY = box.sizeZ = 2.0;
    ConditionTrigger pose = box;
    pose.kind = ConditionTrigger::Kind::Pose;
    pose.name = "Not an entry volume";
    const std::vector<TriggerTraceFrame> car{
            {0, 0, 0, 0},    // already inside: no invented entry
            {10, 3, 0, 0},   // leaves
            {20, -3, 0, 0},  // crosses through between samples
            {30, -2, 0, 0},
            {40, 0, 0, 0},   // a second entry
            {50, .5f, 0, 0}, // stays in it
            {60, 2, 0, 0},
            {80, -3, 0, 0},  // sample gap: no fabricated segment
            {90, -4, 0, 0}};
    const auto boxEvents = TriggerEntryEvents({pose, box}, car, 10u);
    if (boxEvents.size() != 2u || boxEvents[0].trigger != 1u ||
        boxEvents[0].occurrence != 0u || std::abs(boxEvents[0].timeMs - (10.0 + 10.0 / 3.0)) > 1e-9 ||
        boxEvents[1].occurrence != 1u || boxEvents[1].timeMs != 35.0) {
        std::cerr << "unexpected box split, false entry, or lost occurrence order\n";
        return 1;
    }
    // its corner is sqrt(2) m from its center when it is turned 45 degrees
    ConditionTrigger turned = box;
    turned.yawDegrees = 45.0;
    const auto turnedEvents = TriggerEntryEvents({turned}, {{0, -10, 0, 0}, {10, 0, 0, 0}}, 10u);
    if (turnedEvents.size() != 1u || std::abs(turnedEvents.front().timeMs - (10.0 - std::sqrt(2.0))) > 1e-6) {
        std::cerr << "a turned box was entered as a straight one\n";
        return 1;
    }

    ConditionTrigger shape;
    shape.kind = ConditionTrigger::Kind::Shape;
    shape.name = "L shape";
    shape.plane = 0;
    shape.depth = 2.0;
    shape.polygon = {{-2,-2}, {2,-2}, {2,-1}, {-1,-1}, {-1,2}, {-2,2}};
    // The shape in XY has a notch in the top right and no volume above Z = 2.
    if (!TriggerEntryEvents({shape}, {{0, 0, 1, 1}, {10, 1, 1, 1}}, 10u).empty() ||
        !TriggerEntryEvents({shape}, {{0, -3, 1, 3}, {10, 0, 1, 3}}, 10u).empty()) {
        std::cerr << "shape bounding box was substituted for its prism\n";
        return 1;
    }
    const auto shapeEvents = TriggerEntryEvents({shape}, {{0, -3, 1, 1}, {10, 0, 1, 1}}, 10u);
    if (shapeEvents.size() != 1u || std::abs(shapeEvents.front().timeMs - 10.0 / 3.0) > 1e-9) {
        std::cerr << "shape's thin concave arm did not register the interpolated entry\n";
        return 1;
    }
    const std::atomic_bool cancelled{true};
    if (!TriggerEntryEvents({box, shape}, car, 10u, &cancelled).empty()) {
        std::cerr << "a cancelled preview still produced entry results\n";
        return 1;
    }
    std::cout << "Trigger entries: true box and shape crossing, re-entry, gaps, cancellation and no fake initial or pose entry\n";
    return 0;
}
