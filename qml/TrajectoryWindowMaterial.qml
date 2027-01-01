import QtQuick
import QtQuick3D

CustomMaterial {
    shadingMode: CustomMaterial.Shaded
    sourceBlend: CustomMaterial.SrcAlpha
    destinationBlend: CustomMaterial.OneMinusSrcAlpha
    cullMode: Material.NoCulling
    vertexShader: "qrc:/materials/trajectory_window.vert"
    fragmentShader: "qrc:/materials/trajectory_window.frag"

    property bool useVertexColor: false
    property color layerColor: "white"
    property real layerOpacity: 1
    property real clipStart: 0
    property real clipEnd: 0
}
