pragma ComponentBehavior: Bound

import QtQuick
import QtQuick3D

View3D
{
    id: terrainScene
    required property var controller
    property var navigation: null
    readonly property var viewState: controller.renderState
    readonly property int renderQuality: controller.renderQuality
    // 类型化中间属性只在相机确实移动时通知分块，旋翼角度变化不触发全场景距离计算。
    readonly property vector3d cameraPosition: viewState.cameraPosition
    readonly property vector3d viewCenterPosition: viewState.viewCenterPosition
    readonly property real cameraReach: viewState.cameraReach
    readonly property real propellerAngle: viewState.propellerAngle
    readonly property real facadeDistance: renderQuality === 1 ? 2000 : 800
    readonly property real shadowDistance: renderQuality === 1 ? 3000 : 1000
    readonly property bool closeNavigation: viewState.navigationFollowing === true && cameraReach < 300
    objectName: "terrainQuick3DView"
    Loader3D
    {
        active: terrainScene.navigation !== null
        sourceComponent: Component
        {
            NavigationScene
            {
                navigation: terrainScene.navigation
                viewState: terrainScene.viewState
                viewportHeight: terrainScene.height
                visible: terrainScene.controller.terrainReady
            }
        }
    }
    camera: mapCamera
    environment: SceneEnvironment
    {
        backgroundMode: SceneEnvironment.Color
        clearColor: "#e8f5ff"
        antialiasingMode: SceneEnvironment.MSAA
        antialiasingQuality: terrainScene.renderQuality === 0 ? SceneEnvironment.High : SceneEnvironment.Medium
        tonemapMode: SceneEnvironment.TonemapModeLinear
    }

    PerspectiveCamera
    {
        id: mapCamera
        position: terrainScene.cameraPosition
        rotation: terrainScene.viewState.cameraRotation
        fieldOfView: terrainScene.viewState.fieldOfView
        fieldOfViewOrientation: PerspectiveCamera.Vertical
        clipNear: terrainScene.viewState.clipNear
        clipFar: terrainScene.viewState.clipFar
        frustumCullingEnabled: true
    }

    DirectionalLight
    {
        eulerRotation: Qt.vector3d(-48, -35, 0)
        color: "#fff2df"
        ambientColor: "#7b8794"
        brightness: 0.9
        castsShadow: terrainScene.renderQuality !== 2
        shadowFactor: 45
        shadowMapQuality: Light.ShadowMapQualityMedium
        // 随相机到目标的距离扩展，远景相机仍能看到目标附近的阴影。
        shadowMapFar: terrainScene.closeNavigation ? Math.min(terrainScene.viewState.clipFar, 250)
            : terrainScene.renderQuality === 0 ? terrainScene.viewState.clipFar
            : Math.min(terrainScene.viewState.clipFar, terrainScene.cameraReach + terrainScene.shadowDistance + 3000)
    }

    // 使用网格自带颜色，保留高程着色和地物材质，不创建卫星纹理。
    TerrainSurfaceMaterial
    {
        id: groundMaterial
        // 零高程平板仅填充背景，不写深度，避免与厘米级贴地道路竞争采样点。
        depthDrawMode: Material.NeverDepthDraw
    }
    TerrainSurfaceMaterial
    {
        id: surfaceMaterial
    }
    TerrainSurfaceMaterial
    {
        id: buildingMaterial
        buildingFacades: true
    }
    CustomMaterial
    {
        id: roadMaterial
        property real overlayDepthBias: 0.000002
        shadingMode: CustomMaterial.Unshaded
        vertexShader: "shaders/overlay.vert"
        fragmentShader: "shaders/overlay.frag"
        cullMode: Material.NoCulling
    }
    // 水面和中心线共用稳定的覆盖材质，深度偏移只作用于显示，不抬高地面或飞行器。
    CustomMaterial
    {
        id: waterMaterial
        shadingMode: CustomMaterial.Unshaded
        vertexShader: "shaders/water.vert"
        fragmentShader: "shaders/water.frag"
        cullMode: Material.NoCulling
    }
    DefaultMaterial
    {
        id: vehicleMaterial
        vertexColorsEnabled: true
        diffuseColor: "white"
        cullMode: Material.NoCulling
    }
    DefaultMaterial
    {
        id: trackMaterial
        lighting: DefaultMaterial.NoLighting
        vertexColorsEnabled: true
        diffuseColor: "white"
        cullMode: Material.NoCulling
    }

    Model
    {
        geometry: terrainScene.controller.terrainGeometry
        // 复用两个三角形，只平移和缩放地面显示范围，不增加网格与城市地物加载量。
        position: terrainScene.viewState.groundPosition
        scale: terrainScene.viewState.groundScale
        visible: terrainScene.controller.terrainReady
        // 不透明物体从近到远排序；固定让背景先画，转向时不能覆盖后续道路。
        depthBias: -1000000
        materials: [groundMaterial]
        castsShadows: false
    }
    Repeater3D
    {
        model: terrainScene.controller.sceneChunkModel
        delegate: Model
        {
            required property var chunkGeometry
            required property int chunkLayer
            required property vector3d chunkPosition
            required property vector3d chunkScale
            required property vector3d chunkCenter
            required property real chunkRadius
            readonly property real cameraDistance: chunkLayer === 0 && (terrainScene.renderQuality !== 0 || terrainScene.closeNavigation)
                ? Math.max(0, chunkCenter.minus(terrainScene.cameraPosition).length() - chunkRadius) : 0
            readonly property real focusDistance: (terrainScene.renderQuality === 1 || terrainScene.closeNavigation)
                && (chunkLayer === 0 || chunkLayer === 2)
                ? Math.max(0,
                Math.hypot(chunkCenter.x - terrainScene.viewCenterPosition.x,
                    chunkCenter.z - terrainScene.viewCenterPosition.z) - chunkRadius) : 0
            geometry: chunkGeometry
            position: chunkPosition
            scale: chunkScale
            visible: terrainScene.controller.terrainReady && terrainScene.controller.sceneEnabled
                && (chunkLayer === 0 ? terrainScene.controller.buildingsVisible
                    : chunkLayer === 1 ? terrainScene.controller.roadsVisible
                    : chunkLayer === 2 ? terrainScene.controller.vegetationVisible : terrainScene.controller.waterVisible)
            // 远处仅切换立面材质，轮廓、高度与缓存网格保持一致。
            materials: [chunkLayer === 0 && ((terrainScene.renderQuality === 0 && !terrainScene.closeNavigation)
                || cameraDistance < terrainScene.facadeDistance) ? buildingMaterial
                : chunkLayer === 1 ? roadMaterial
                : chunkLayer === 3 || chunkLayer === 4 ? waterMaterial : surfaceMaterial]
            castsShadows: (chunkLayer === 0 || chunkLayer === 2) && (terrainScene.closeNavigation
                ? terrainScene.renderQuality !== 2 && focusDistance < 300
                : terrainScene.renderQuality === 0
                    || (terrainScene.renderQuality === 1 && focusDistance < terrainScene.shadowDistance))
            receivesShadows: chunkLayer !== 1 && chunkLayer !== 3 && chunkLayer !== 4
        }
    }
    Model
    {
        geometry: terrainScene.controller.trackGeometry
        visible: terrainScene.controller.terrainReady && terrainScene.viewState.trackVisible
        materials: [trackMaterial]
        castsShadows: false
        receivesShadows: false
    }
    Node
    {
        visible: terrainScene.viewState.aircraftVisible
        position: terrainScene.viewState.aircraftPosition
        rotation: terrainScene.viewState.aircraftRotation
        scale: terrainScene.viewState.aircraftScale
        Model
        {
            geometry: terrainScene.controller.aircraftGeometry
            materials: [vehicleMaterial]
        }
        Repeater3D
        {
            model: terrainScene.controller.aircraftRotors
            delegate: Model
            {
                required property var modelData
                geometry: modelData.geometry
                position: modelData.position
                eulerRotation.y: terrainScene.propellerAngle * modelData.direction
                materials: [vehicleMaterial]
            }
        }
    }
}
