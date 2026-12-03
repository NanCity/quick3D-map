pragma ComponentBehavior: Bound

import QtQuick
import QtQuick3D

Node
{
    id: scene
    required property var navigation
    required property var viewState
    required property real viewportHeight
    readonly property bool walking: navigation.mode === "pedestrian"
    // 远景适度放大符号，近景恢复模型尺寸；所有模型的底部始终留在路面上。
    readonly property real metersPerPixel: 1.535 * viewState.cameraReach / Math.max(1, viewportHeight)
    readonly property real travelerScale: Math.max(1, Math.min(120, metersPerPixel * 26 / (walking ? 1.8 : 4.3)))
    readonly property real markerScale: Math.max(1, Math.min(120, metersPerPixel * 20 / 3.6))
    readonly property real stride: navigation.running && walking
        ? Math.sin(navigation.traveledDistance / navigation.playbackSpeed * 3.8) * 28 : 0

    PrincipledMaterial
    {
        id: blue
        baseColor: "#147bf5"
        roughness: 0.5
    }
    PrincipledMaterial
    {
        id: white
        baseColor: "#f8fafc"
        roughness: 0.65
    }
    PrincipledMaterial
    {
        id: dark
        baseColor: "#152238"
        roughness: 0.8
    }
    PrincipledMaterial
    {
        id: glass
        baseColor: "#7fc8ec"
        metalness: 0.25
        roughness: 0.25
    }
    PrincipledMaterial
    {
        id: skin
        baseColor: "#edbd93"
        roughness: 0.8
    }
    CustomMaterial
    {
        id: routeMaterial
        // 导航线与道路分别留出深度间隔，远处不依赖厘米级高度差决定覆盖顺序。
        property real overlayDepthBias: 0.000004
        shadingMode: CustomMaterial.Unshaded
        vertexShader: "shaders/overlay.vert"
        fragmentShader: "shaders/overlay.frag"
        cullMode: Material.NoCulling
    }
    Model
    {
        geometry: scene.navigation.routeGeometry
        visible: scene.navigation.hasRoute
        materials: [routeMaterial]
        castsShadows: false
        receivesShadows: false
    }

    // 起点绿旗、终点红旗使用少量内置几何，不依赖外部贴图或模型文件。
    Repeater3D
    {
        model: 2
        delegate: Node
        {
            id: marker
            required property int index
            visible: index === 0 ? scene.navigation.hasStart : scene.navigation.hasEnd
            position: index === 0 ? scene.navigation.startPosition : scene.navigation.endPosition
            scale: Qt.vector3d(scene.markerScale, scene.markerScale, scene.markerScale)
            Model
            {
                source: "#Cylinder"
                position.y: 1.6
                scale: Qt.vector3d(0.0015, 0.032, 0.0015)
                materials: [white]
            }
            Model
            {
                source: "#Cube"
                position: Qt.vector3d(0.6, 2.7, 0)
                scale: Qt.vector3d(0.012, 0.009, 0.0015)
                materials: PrincipledMaterial
                {
                    baseColor: marker.index === 0 ? "#16b97b" : "#f35463"
                    lighting: PrincipledMaterial.NoLighting
                }
            }
            Model
            {
                source: "#Cylinder"
                scale: Qt.vector3d(0.012, 0.0015, 0.012)
                materials: [white]
            }
        }
    }

    Node
    {
        id: traveler
        visible: scene.navigation.hasRoute || scene.navigation.hasStart
        position: scene.navigation.travelerPosition
        eulerRotation.y: -scene.navigation.heading
        scale: Qt.vector3d(scene.travelerScale, scene.travelerScale, scene.travelerScale)
        Node
        {
            visible: !scene.walking
            Model
            {
                source: "#Cube"
                position.y: 0.75
                scale: Qt.vector3d(0.018, 0.008, 0.043)
                materials: [blue]
            }
            Model
            {
                source: "#Cube"
                position: Qt.vector3d(0, 1.35, 0.15)
                scale: Qt.vector3d(0.015, 0.006, 0.022)
                materials: [glass]
            }
            Model
            {
                source: "#Cube"
                position: Qt.vector3d(0, 1.69, 0.25)
                scale: Qt.vector3d(0.0155, 0.001, 0.017)
                materials: [blue]
            }
            Repeater3D
            {
                model: 4
                delegate: Node
                {
                    required property int index
                    position: Qt.vector3d(index % 2 === 0 ? -0.92 : 0.92, 0.36, index < 2 ? -1.35 : 1.35)
                    eulerRotation.x: -scene.navigation.traveledDistance / 0.36 * 180 / Math.PI
                    Model
                    {
                        source: "#Cylinder"
                        eulerRotation.z: 90
                        scale: Qt.vector3d(0.0072, 0.0024, 0.0072)
                        materials: [dark]
                    }
                    Model
                    {
                        source: "#Cube"
                        scale: Qt.vector3d(0.0026, 0.004, 0.0008)
                        materials: [white]
                    }
                }
            }
            Repeater3D
            {
                model: 2
                delegate: Model
                {
                    required property int index
                    source: "#Cube"
                    position: Qt.vector3d(index === 0 ? -0.6 : 0.6, 0.78, -2.17)
                    scale: Qt.vector3d(0.004, 0.002, 0.0005)
                    materials: [white]
                }
            }
        }
        Node
        {
            visible: scene.walking
            Model
            {
                source: "#Cube"
                position.y: 1.1
                scale: Qt.vector3d(0.0052, 0.0065, 0.003)
                materials: [blue]
            }
            Model
            {
                source: "#Sphere"
                position.y: 1.65
                scale: Qt.vector3d(0.0036, 0.0038, 0.0036)
                materials: [skin]
            }
            // 手臂与腿绕肩、髋摆动，暂停时自动回到站立姿势。
            Repeater3D
            {
                model: 2
                delegate: Node
                {
                    required property int index
                    position: Qt.vector3d(index === 0 ? -0.35 : 0.35, 1.37, 0)
                    eulerRotation.x: scene.stride * (index === 0 ? -1 : 1)
                    Model
                    {
                        source: "#Cylinder"
                        position.y: -0.27
                        scale: Qt.vector3d(0.0013, 0.0054, 0.0013)
                        materials: [skin]
                    }
                }
            }
            Repeater3D
            {
                model: 2
                delegate: Node
                {
                    required property int index
                    position: Qt.vector3d(index === 0 ? -0.15 : 0.15, 0.8, 0)
                    eulerRotation.x: scene.stride * (index === 0 ? 1 : -1)
                    Model
                    {
                        source: "#Cylinder"
                        position.y: -0.35
                        scale: Qt.vector3d(0.0016, 0.0066, 0.0016)
                        materials: [dark]
                    }
                    Model
                    {
                        source: "#Cube"
                        position: Qt.vector3d(0, -0.71, -0.08)
                        scale: Qt.vector3d(0.0018, 0.0014, 0.0033)
                        materials: [dark]
                    }
                }
            }
        }
    }
}
