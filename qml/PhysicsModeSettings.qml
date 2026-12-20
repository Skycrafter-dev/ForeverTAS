import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "settings"

// Exact or Approximate physics, and Approximate's tolerance. The Search
// panel's, and the Setups window's for a setup.
ColumnLayout {
    id: root

    required property var controller
    property var viewer: null
    // nothing can be changed (another edit going on)
    property bool locked: false

    Layout.fillWidth: true
    spacing: 6

    ChoiceStrip {
        id: physicsModeCombo
        stripObjectName: "physicsModeCombo"
        visible: root.controller.approximateOffered
        label: qsTr("Physics")
        options: [
            { label: qsTr("Exact"), value: "exact" },
            { label: qsTr("Approximate"), value: "approximate" }
        ]
        value: root.controller.approximatePhysics ? "approximate" : "exact"
        running: root.controller.running || root.locked || (root.viewer && root.viewer.loading)
        onSelected: value => root.controller.approximatePhysics = value === "approximate"

        HoverHandler { id: physicsHover }
        ToolTip.visible: physicsHover.hovered
        ToolTip.delay: 700
        ToolTip.text: root.controller.approximatePhysics
              ? qsTr("Searches with faster approximate physics and rebuilds each new best with exact physics. Results are the exact runs; History adds the approximate score and the drift between the two runs.")
              : qsTr("Searches with the game's exact physics")
    }
    RowLayout {
        Layout.fillWidth: true
        visible: physicsModeCombo.visible && root.controller.approximatePhysics
        Label {
            text: qsTr("Tolerance")
        }
        ThemedSlider {
            objectName: "approximateToleranceSlider"
            Layout.fillWidth: true
            from: 1
            to: 51
            stepSize: 1
            snapMode: Slider.SnapAlways
            value: root.controller.approximateTolerance === 0
                   ? 51 : root.controller.approximateTolerance
            enabled: !root.controller.running && !root.locked
            onMoved: root.controller.approximateTolerance = value >= 51 ? 0 : value
            ToolTip.visible: hovered
            ToolTip.delay: 700
            ToolTip.text: root.controller.approximateTolerance === 0
                  ? qsTr("The search never checks how well approximate physics follows your base run. Where it can't follow, its \"bests\" can be worse than your base.")
                  : qsTr("The search stops if approximate physics scores your base run more than this far from exact physics.")
        }
        Label {
            text: root.controller.approximateTolerance === 0
                  ? qsTr("Off") : root.controller.approximateTolerance + "%"
        }
    }
}
