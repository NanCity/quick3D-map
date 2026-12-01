pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import AksuMap 1.0

ApplicationWindow
{
    id: window
    visible: true
    width: 1280
    height: 800
    title: "阿克苏 / 南京 · 城市漫游"
    color: "#e8eee7"
    font.pixelSize: 16
    readonly property bool compact: width < 720
    property bool labelsVisible: true

    CityView
    {
        id: city
        anchors.fill: parent
        vehiclePositionAvailable: false
        followVehicle: false
        processingEnabled: true
        imageryEnabled: false
        onBrowseCenterRequested: (coordinate) => {
            // 只允许浏览所选城市周边，切换后不继续使用上一城市的经纬度边界。
            const inAksu = coordinate.latitude >= 40.98 && coordinate.latitude <= 41.36
                && coordinate.longitude >= 79.99 && coordinate.longitude <= 80.53
            const inNanjing = coordinate.latitude >= 31.2 && coordinate.latitude <= 32.7
                && coordinate.longitude >= 118.2 && coordinate.longitude <= 119.3
            if (cityIndex === 0 ? inAksu : inNanjing)
            {
                center = coordinate
            }
        }
    }

    TerrainScene3D
    {
        anchors.fill: parent
        controller: city
    }

    PinchArea
    {
        id: gesture
        anchors.fill: parent
        property real initialDistance: 4300
        property bool pinching: false
        onPinchStarted:
        {
            pinching = true
            initialDistance = city.followDistance
        }
        onPinchUpdated: (event) => {
            if (event.scale > 0)
            {
                city.followDistance = Math.max(120, Math.min(12000, initialDistance / event.scale))
            }
        }
        onPinchFinished: pinching = false

        MouseArea
        {
            id: mouseArea
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            property real lastX: 0
            property real lastY: 0
            onPressed: (mouse) => {
                lastX = mouse.x
                lastY = mouse.y
            }
            onPositionChanged: (mouse) => {
                if (pressed && !gesture.pinching)
                {
                    if (mouse.buttons & Qt.RightButton)
                    {
                        city.azimuth = (city.azimuth - (mouse.x - lastX) * 0.35) % 360
                        city.elevation = Math.max(-55, Math.min(12, city.elevation + (mouse.y - lastY) * 0.25))
                    }
                    else
                    {
                        city.panView(lastX, lastY, mouse.x, mouse.y)
                    }
                }
                lastX = mouse.x
                lastY = mouse.y
            }
            onReleased: city.finishPan()
            onCanceled: city.finishPan()
            onWheel: (wheel) => {
                city.followDistance = Math.max(120, Math.min(12000,
                    city.followDistance * Math.pow(0.85, wheel.angleDelta.y / 120)))
            }
        }
    }

    CityLabels
    {
        anchors.fill: parent
        controller: city
        fontFamily: window.font.family
        visible: window.labelsVisible && city.terrainReady && city.sceneEnabled
        // 浮动控件先占据避让区域，避免标注被遮挡后仍挤占可显示配额。
        excludedRects: [Qt.rect(panel.x, panel.y, panel.width, panel.height),
                        Qt.rect(navigationControls.x, navigationControls.y, navigationControls.width, navigationControls.height),
                        Qt.rect(mapStatus.x, mapStatus.y, mapStatus.width, mapStatus.height)]
    }

    Rectangle
    {
        id: panel
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.margins: 20
        width: window.compact ? 204 : 252
        height: Math.min(controls.implicitHeight + 32, Math.max(160, parent.height - mapStatus.height - 40))
        radius: 12
        color: "#f5faf8f2"
        border.color: "#d5d9ca"

        ScrollView
        {
            id: panelScroll
            anchors.fill: parent
            anchors.margins: 16
            clip: true
            contentWidth: availableWidth
            ColumnLayout
            {
                id: controls
                width: panelScroll.availableWidth
                spacing: 8
                Label
                {
                    text: city.cityIndex === 0 ? "探索阿克苏" : "探索南京"
                    font.pixelSize: 21
                    font.bold: true
                    color: "#213c35"
                }
                Label
                {
                    text: city.cityIndex === 0 ? "新疆 · 塔里木盆地北缘" : "江苏 · 长江下游"
                    color: "#64736b"
                    font.pixelSize: 14
                }
                ComboBox
                {
                    Layout.fillWidth: true
                    model: ["阿克苏市", "南京市"]
                    currentIndex: city.cityIndex
                    Accessible.name: "选择城市"
                    onActivated: (index) => city.selectCity(index)
                }
                RowLayout
                {
                    Layout.fillWidth: true
                    Button
                    {
                        text: "回到城区"
                        Layout.fillWidth: true
                        onClicked: city.home()
                    }
                    Button
                    {
                        text: "俯视"
                        onClicked:
                        {
                            city.azimuth = 0
                            city.elevation = -50
                        }
                    }
                }
                Label
                {
                    text: "地图图层"
                    color: "#64736b"
                    font.pixelSize: 14
                    Layout.topMargin: 8
                }
                CheckBox
                {
                    text: "地图标注"
                    checked: window.labelsVisible
                    onToggled: window.labelsVisible = checked
                }
                CheckBox
                {
                    text: "建筑"
                    checked: true
                    onToggled: city.buildingsVisible = checked
                }
                CheckBox
                {
                    text: "道路"
                    checked: true
                    onToggled: city.roadsVisible = checked
                }
                CheckBox
                {
                    text: "绿地与树木"
                    checked: true
                    visible: !window.compact
                    onToggled: city.vegetationVisible = checked
                }
                CheckBox
                {
                    text: "河流与水面"
                    checked: true
                    visible: !window.compact
                    onToggled: city.waterVisible = checked
                }
                Label
                {
                    text: "浏览范围"
                    color: "#64736b"
                    font.pixelSize: 14
                    visible: !window.compact
                }
                ComboBox
                {
                    Layout.fillWidth: true
                    model: ["4 公里", "8 公里", "12 公里"]
                    currentIndex: 1
                    visible: !window.compact
                    onActivated: (index) => {
                        city.spanMeters = [4000, 8000, 12000][index]
                        city.followDistance = city.spanMeters * 0.54
                    }
                }
                Label
                {
                    text: "OSM 源数据 · " + (city.cityIndex === 0 ? "569" : "70,449")
                        + " 栋建筑\n建筑高度含估算，地面为平面。"
                    font.pixelSize: 14
                    color: "#64736b"
                    wrapMode: Text.WordWrap
                    Layout.fillWidth: true
                    Layout.topMargin: 8
                    visible: !window.compact
                }
            }
        }
    }

    Column
    {
        id: navigationControls
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        anchors.rightMargin: 20
        spacing: 8
        Button
        {
            text: "+"
            font.pixelSize: 24
            width: 48
            height: 48
            Accessible.name: "放大地图"
            onClicked: city.followDistance = Math.max(120, city.followDistance * 0.75)
        }
        Button
        {
            text: "−"
            font.pixelSize: 24
            width: 48
            height: 48
            Accessible.name: "缩小地图"
            onClicked: city.followDistance = Math.min(12000, city.followDistance / 0.75)
        }
        Button
        {
            text: "↻"
            font.pixelSize: 24
            width: 48
            height: 48
            Accessible.name: "旋转视角"
            onClicked: city.azimuth = (city.azimuth + 30) % 360
        }
    }

    Rectangle
    {
        id: mapStatus
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: statusLabel.implicitHeight + 20
        color: "#edf9faf4"
        Label
        {
            id: statusLabel
            anchors.fill: parent
            anchors.margins: 10
            font.pixelSize: 14
            color: city.errorText ? "#963a2d" : "#34564a"
            text: city.errorText || city.sceneStatus || "正在生成城市三维地图…"
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }
    }
}
