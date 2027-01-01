import QtQuick
import QtQuick3D
import ForeverTAS.Viewer 1.0

// Depth-tested and through-blocks copies share the same clip and style.
Model {
    id: trail
    required property var pathRow
    required property var layerStyle
    required property var raceViewer
    readonly property bool trailingWindowActive: Preferences.trajectoryTailMs > 0
    readonly property real playheadSeconds: !trailingWindowActive || !raceViewer ? 0
        : (raceViewer.presentationTimeMs -
           (pathRow.runId === "comparison" && raceViewer.selectedRunId !== "comparison"
            ? raceViewer.comparisonOffsetMs : 0)) / 1000
    geometry: pathRow.geometry ?? null
    castsShadows: false
    receivesShadows: false

    materials: trailingWindowActive ? [clipMaterial] : [fullMaterial]

    DefaultMaterial {
        id: fullMaterial
        lighting: DefaultMaterial.NoLighting
        vertexColorsEnabled: trail.pathRow.vertexColors ?? false
        diffuseColor: trail.layerStyle.color
        opacity: trail.layerStyle.opacity
        lineWidth: trail.layerStyle.width
        cullMode: Material.NoCulling
    }
    TrajectoryWindowMaterial {
        id: clipMaterial
        objectName: "trajectoryWindowMaterial"
        useVertexColor: trail.pathRow.vertexColors ?? false
        layerColor: trail.layerStyle.color
        layerOpacity: trail.layerStyle.opacity
        lineWidth: trail.layerStyle.width
        clipEnd: trail.playheadSeconds
        clipStart: clipEnd - Preferences.trajectoryTailMs / 1000
    }
}
