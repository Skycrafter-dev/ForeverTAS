import QtQuick
import QtQuick3D

// The twelve edges of a box around the node's origin, as bars of thickness.
Node {
    id: edges

    required property vector3d size
    property real thickness: 0.05
    property color color: "white"

    Repeater3D {
        model: 12

        delegate: Model {
            required property int index
            // four along each axis, at the corners of the other two
            readonly property int along: Math.floor(index / 4)
            readonly property real first: index % 2 === 0 ? -0.5 : 0.5
            readonly property real second: index % 4 < 2 ? -0.5 : 0.5

            source: "#Cube"
            pickable: false
            castsShadows: false
            receivesShadows: false
            position: Qt.vector3d(
                along === 0 ? 0 : first * edges.size.x,
                along === 1 ? 0 : (along === 0 ? first : second) * edges.size.y,
                along === 2 ? 0 : second * edges.size.z)
            scale: Qt.vector3d(
                ((along === 0 ? edges.size.x : 0) + edges.thickness) / 100,
                ((along === 1 ? edges.size.y : 0) + edges.thickness) / 100,
                ((along === 2 ? edges.size.z : 0) + edges.thickness) / 100)
            materials: DefaultMaterial {
                lighting: DefaultMaterial.NoLighting
                diffuseColor: edges.color
            }
        }
    }
}
