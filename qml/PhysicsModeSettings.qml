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

    Label {
        visible: physicsModeCombo.visible
        text: qsTr("Physics")
        font.weight: Font.Medium
    }

    StyledComboBox {
        id: physicsModeCombo

        objectName: "physicsModeCombo"
        Layout.fillWidth: true
        visible: root.controller.approximateOffered
        model: [
            { id: "exact", label: qsTr("Exact") },
            { id: "approximate", label: qsTr("Approximate") }
        ]
        textRole: "label"
        valueRole: "id"
        selectedValue: root.controller.approximatePhysics
                       ? "approximate" : "exact"
        enabled: !root.controller.running && !root.locked
                 && !(root.viewer && root.viewer.loading)
        onActivated: selectedIndex =>
            root.controller.approximatePhysics =
                valueAt(selectedIndex) === "approximate"
    }

    Label {
        Layout.fillWidth: true
        visible: physicsModeCombo.visible
        text: root.controller.approximatePhysics
              ? qsTr("Searches with faster approximate physics and rebuilds each new best with exact physics. Results are the exact runs; History adds the approximate score and the drift between the two runs.")
              : qsTr("Searches with the game's exact physics")
        color: AppTheme.textMuted
        wrapMode: Text.WordWrap
        font.pixelSize: 11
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
        }

        Label {
            text: root.controller.approximateTolerance === 0
                  ? qsTr("Off") : root.controller.approximateTolerance + "%"
        }
    }

    Label {
        Layout.fillWidth: true
        visible: physicsModeCombo.visible && root.controller.approximatePhysics
        text: root.controller.approximateTolerance === 0
              ? qsTr("The search never checks how well approximate physics follows your base run. Where it can't follow, its \"bests\" can be worse than your base.")
              : qsTr("The search stops if approximate physics scores your base run more than this far from exact physics.")
        color: AppTheme.textMuted
        wrapMode: Text.WordWrap
        font.pixelSize: 11
    }
}
