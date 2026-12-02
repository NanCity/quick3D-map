pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

GroupBox
{
    id: panel
    required property var navigation
    required property var mapController
    property string pickTarget: ""
    property string selectionHint: ""
    property bool followCamera: true
    property bool cameraEngaged: false
    readonly property bool following: followCamera && cameraEngaged && navigation.hasRoute
    signal releaseCamera()
    signal overviewRequested()
    signal nanjingRequested()
    title: qsTr("离线导航 · 南京")

    function coordinateText(coordinate, available)
    {
        return available ? coordinate.latitude.toFixed(5) + ", " + coordinate.longitude.toFixed(5)
            : qsTr("未选择")
    }

    function releaseFollow()
    {
        if (following)
        {
            releaseCamera()
        }
        cameraEngaged = false
    }

    function focusTraveler()
    {
        cameraEngaged = followCamera
        if (followCamera)
        {
            // 以真实尺寸近距离观察人或车，镜头位于行进方向后方，并持续看向主体。
            mapController.azimuth = 0
            mapController.followDistance = navigation.mode === "auto" ? 18 : 7
            mapController.elevation = -6
        }
    }

    function beginPick(target)
    {
        releaseFollow()
        navigation.pause()
        pickTarget = target
        selectionHint = qsTr("在地图上单击选择%1，拖动仍可平移").arg(target === "start" ? qsTr("起点") : qsTr("终点"))
    }

    function acceptPick(point)
    {
        if (!point.valid)
        {
            selectionHint = qsTr("此处没有可选地面，请点击地图地面")
            return
        }
        var selectingStart = pickTarget === "start"
        navigation.selectPoint(selectingStart, point.latitude, point.longitude)
        if (selectingStart && !navigation.hasEnd)
        {
            beginPick("end")
        }
        else
        {
            pickTarget = ""
            selectionHint = ""
            if (navigation.hasStart && navigation.hasEnd)
            {
                navigation.plan()
            }
        }
    }

    function selectViewCenter(target)
    {
        beginPick(target)
        acceptPick(mapController.coordinateAt(mapController.width / 2, mapController.height / 2))
    }

    Connections
    {
        target: panel.navigation
        function onChanged()
        {
            if (!panel.navigation.hasRoute)
            {
                panel.cameraEngaged = false
            }
        }
        function onRouteReady()
        {
            panel.overviewRequested()
        }
    }

    ColumnLayout
    {
        width: parent.width
        spacing: 8
        Button
        {
            Layout.fillWidth: true
            text: qsTr("定位南京离线区域")
            onClicked: panel.nanjingRequested()
        }
        RowLayout
        {
            Layout.fillWidth: true
            Button
            {
                Layout.fillWidth: true
                text: qsTr("驾车")
                highlighted: panel.navigation.mode === "auto"
                onClicked:
                {
                    panel.releaseFollow()
                    panel.navigation.mode = "auto"
                    if (panel.navigation.hasStart && panel.navigation.hasEnd)
                    {
                        panel.navigation.plan()
                    }
                }
            }
            Button
            {
                Layout.fillWidth: true
                text: qsTr("步行")
                highlighted: panel.navigation.mode === "pedestrian"
                onClicked:
                {
                    panel.releaseFollow()
                    panel.navigation.mode = "pedestrian"
                    if (panel.navigation.hasStart && panel.navigation.hasEnd)
                    {
                        panel.navigation.plan()
                    }
                }
            }
        }
        RowLayout
        {
            Layout.fillWidth: true
            Button
            {
                Layout.fillWidth: true
                text: panel.pickTarget === "start" ? qsTr("正在选起点…") : qsTr("选择起点")
                highlighted: panel.pickTarget === "start"
                onClicked: panel.beginPick("start")
            }
            Button
            {
                text: qsTr("取中心")
                ToolTip.visible: hovered
                ToolTip.text: qsTr("将视图中心地面设为起点，可先用顶部搜索定位")
                onClicked: panel.selectViewCenter("start")
            }
        }
        Label
        {
            Layout.fillWidth: true
            text: qsTr("起：") + panel.coordinateText(panel.navigation.startCoordinate, panel.navigation.hasStart)
            color: "#078359"
            font.pixelSize: 12
            wrapMode: Text.WrapAnywhere
        }
        RowLayout
        {
            Layout.fillWidth: true
            Button
            {
                Layout.fillWidth: true
                text: panel.pickTarget === "end" ? qsTr("正在选终点…") : qsTr("选择终点")
                highlighted: panel.pickTarget === "end"
                onClicked: panel.beginPick("end")
            }
            Button
            {
                text: qsTr("取中心")
                ToolTip.visible: hovered
                ToolTip.text: qsTr("将视图中心地面设为终点")
                onClicked: panel.selectViewCenter("end")
            }
        }
        Label
        {
            Layout.fillWidth: true
            text: qsTr("终：") + panel.coordinateText(panel.navigation.endCoordinate, panel.navigation.hasEnd)
            color: "#cf334c"
            font.pixelSize: 12
            wrapMode: Text.WrapAnywhere
        }
        RowLayout
        {
            Layout.fillWidth: true
            Button
            {
                Layout.fillWidth: true
                text: panel.navigation.busy ? qsTr("规划中…") : qsTr("规划路线")
                enabled: panel.navigation.hasStart && panel.navigation.hasEnd && !panel.navigation.busy
                onClicked:
                {
                    panel.releaseFollow()
                    panel.pickTarget = ""
                    panel.selectionHint = ""
                    panel.navigation.plan()
                }
            }
            Button
            {
                text: qsTr("交换")
                enabled: panel.navigation.hasStart || panel.navigation.hasEnd
                onClicked:
                {
                    panel.releaseFollow()
                    panel.pickTarget = ""
                    panel.selectionHint = ""
                    panel.navigation.swapPoints()
                    if (panel.navigation.hasStart && panel.navigation.hasEnd)
                    {
                        panel.navigation.plan()
                    }
                }
            }
        }
        Label
        {
            Layout.fillWidth: true
            visible: panel.navigation.hasRoute
            text: (panel.navigation.distance / 1000).toFixed(2) + qsTr(" km · 预计 ")
                + Math.max(1, Math.round(panel.navigation.duration / 60)) + qsTr(" 分钟")
            font.bold: true
            color: "#173454"
        }
        ProgressBar
        {
            Layout.fillWidth: true
            visible: panel.navigation.hasRoute
            value: panel.navigation.progress
        }
        RowLayout
        {
            Layout.fillWidth: true
            Button
            {
                Layout.fillWidth: true
                text: panel.navigation.running ? qsTr("暂停")
                    : panel.navigation.progress > 0 && panel.navigation.progress < 1 ? qsTr("继续") : qsTr("出发")
                highlighted: !panel.navigation.running
                enabled: panel.navigation.hasRoute && !panel.navigation.busy
                onClicked:
                {
                    panel.pickTarget = ""
                    panel.selectionHint = ""
                    if (panel.navigation.running)
                    {
                        panel.navigation.pause()
                    }
                    else
                    {
                        panel.focusTraveler()
                        panel.navigation.depart()
                    }
                }
            }
            Button
            {
                text: qsTr("重播")
                enabled: panel.navigation.hasRoute
                onClicked:
                {
                    panel.navigation.stop()
                    panel.focusTraveler()
                    panel.navigation.depart()
                }
            }
        }
        RowLayout
        {
            Layout.fillWidth: true
            Label
            {
                text: qsTr("动画倍速")
            }
            ComboBox
            {
                Layout.fillWidth: true
                model: ["1×", "5×", "20×", "50×"]
                currentIndex: 0
                onActivated: panel.navigation.playbackSpeed = [1, 5, 20, 50][currentIndex]
            }
        }
        CheckBox
        {
            text: qsTr("镜头跟随人 / 车")
            checked: panel.followCamera
            onToggled:
            {
                if (!checked)
                {
                    panel.releaseFollow()
                }
                panel.followCamera = checked
                if (checked && panel.navigation.hasRoute)
                {
                    panel.focusTraveler()
                }
            }
        }
        RowLayout
        {
            Layout.fillWidth: true
            Button
            {
                Layout.fillWidth: true
                text: qsTr("路线全览")
                enabled: panel.navigation.hasRoute
                onClicked: panel.overviewRequested()
            }
            Button
            {
                text: qsTr("清除")
                onClicked:
                {
                    panel.releaseFollow()
                    panel.pickTarget = ""
                    panel.selectionHint = ""
                    panel.navigation.clear()
                }
            }
        }
        Button
        {
            Layout.fillWidth: true
            visible: panel.pickTarget !== ""
            text: qsTr("退出选点")
            onClicked:
            {
                panel.pickTarget = ""
                panel.selectionHint = ""
            }
        }
        Label
        {
            Layout.fillWidth: true
            text: panel.selectionHint || panel.navigation.status
            textFormat: Text.PlainText
            color: "#475569"
            wrapMode: Text.WrapAnywhere
            font.pixelSize: 12
        }
        Label
        {
            Layout.fillWidth: true
            text: qsTr("起终点会吸附到附近可通行道路。行进为路线动画，不使用实时定位。")
            color: "#64748b"
            wrapMode: Text.WordWrap
            font.pixelSize: 11
        }
    }
}
