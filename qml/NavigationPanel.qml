pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

GroupBox
{
    id: panel
    required property var navigation
    required property var mapController
    required property var labelSearch
    readonly property string sourceDatabase: mapController.cityDatabase
    property bool labelQuerySubmitted: false
    property string pickTarget: ""
    property string selectionHint: ""
    property bool followCamera: true
    property bool cameraEngaged: false
    readonly property bool following: followCamera && cameraEngaged && navigation.hasRoute
    signal releaseCamera()
    signal overviewRequested()
    signal nanjingRequested()
    signal aksuRequested()
    signal searchPlaceSelected(var place)
    title: qsTr("离线导航 · 南京 / 阿克苏")
    onSourceDatabaseChanged:
    {
        // 切城后撤掉旧候选和在途查询，不能把上一个城市的同名地点当成新城市的结果。
        if (labelSearch)
        {
            labelSearch.cancel()
        }
        labelQuerySubmitted = false
        if (labelPopup)
        {
            labelPopup.close()
        }
    }

    function searchLabels()
    {
        labelQuerySubmitted = true
        labelSearch.searchMapLabels(labelQuery.text, sourceDatabase,
            mapController.center.latitude, mapController.center.longitude)
    }

    function useSearchResult(start, place)
    {
        if (place.database !== sourceDatabase)
        {
            labelSearch.cancel()
            return
        }
        releaseFollow()
        navigation.pause()
        pickTarget = ""
        selectionHint = ""
        navigation.selectPoint(start, Number(place.latitude), Number(place.longitude), place.name)
        labelPopup.close()
        searchPlaceSelected(place)
        if (navigation.hasStart && navigation.hasEnd)
        {
            navigation.plan()
        }
    }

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
        RowLayout
        {
            Layout.fillWidth: true
            Button
            {
                Layout.fillWidth: true
                text: qsTr("定位南京")
                onClicked: panel.nanjingRequested()
            }
            Button
            {
                Layout.fillWidth: true
                text: qsTr("定位阿克苏")
                onClicked: panel.aksuRequested()
            }
        }
        Button
        {
            Layout.fillWidth: true
            text: panel.sourceDatabase !== "" ? qsTr("按地图地名设置起终点") : qsTr("加载城市后搜索地名")
            enabled: panel.sourceDatabase !== ""
            onClicked:
            {
                panel.releaseFollow()
                panel.navigation.pause()
                labelPopup.open()
                labelQuery.forceActiveFocus()
            }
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
            text: qsTr("起：") + (panel.navigation.startName || panel.coordinateText(panel.navigation.startCoordinate, panel.navigation.hasStart))
            textFormat: Text.PlainText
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
            text: qsTr("终：") + (panel.navigation.endName || panel.coordinateText(panel.navigation.endCoordinate, panel.navigation.hasEnd))
            textFormat: Text.PlainText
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

    Popup
    {
        id: labelPopup
        parent: Overlay.overlay
        width: Math.min(660, parent.width - 32)
        height: Math.min(580, parent.height - 32)
        x: (parent.width - width) / 2
        y: (parent.height - height) / 2
        padding: 16
        modal: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        onClosed:
        {
            if (panel.labelSearch.busy)
            {
                panel.labelSearch.cancel()
                panel.labelQuerySubmitted = false
            }
        }
        ColumnLayout
        {
            anchors.fill: parent
            spacing: 10
            RowLayout
            {
                Layout.fillWidth: true
                Label
                {
                    Layout.fillWidth: true
                    text: qsTr("搜索地图地名")
                    font.bold: true
                    font.pixelSize: 18
                }
                Button
                {
                    text: qsTr("关闭")
                    onClicked: labelPopup.close()
                }
            }
            Label
            {
                Layout.fillWidth: true
                text: qsTr("离线搜索当前城市已收录的建筑、道路和地标，可输入名称或别名。")
                wrapMode: Text.WordWrap
                color: "#475569"
            }
            RowLayout
            {
                Layout.fillWidth: true
                TextField
                {
                    id: labelQuery
                    Layout.fillWidth: true
                    placeholderText: qsTr("输入地图上的名称，至少 2 个字")
                    maximumLength: 120
                    selectByMouse: true
                    onAccepted: panel.searchLabels()
                    onTextEdited:
                    {
                        panel.labelQuerySubmitted = false
                        panel.labelSearch.cancel()
                    }
                }
                Button
                {
                    text: panel.labelSearch.busy ? qsTr("搜索中…") : qsTr("搜索")
                    enabled: !panel.labelSearch.busy && labelQuery.text.trim().length >= 2 && panel.sourceDatabase !== ""
                    onClicked: panel.searchLabels()
                }
            }
            Label
            {
                Layout.fillWidth: true
                text: panel.labelQuerySubmitted ? panel.labelSearch.status : qsTr("输入关键词后搜索，同名地点可根据距离和坐标选择。")
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                color: "#475569"
            }
            ListView
            {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 8
                model: panel.labelSearch.results
                ScrollBar.vertical: ScrollBar
                {
                }
                delegate: Frame
                {
                    id: resultRow
                    required property var modelData
                    width: ListView.view.width
                    implicitHeight: resultLayout.implicitHeight + topPadding + bottomPadding
                    contentItem: ColumnLayout
                    {
                        id: resultLayout
                        spacing: 5
                        Label
                        {
                            Layout.fillWidth: true
                            text: resultRow.modelData.name
                            textFormat: Text.PlainText
                            font.bold: true
                            wrapMode: Text.WordWrap
                        }
                        Label
                        {
                            Layout.fillWidth: true
                            text: resultRow.modelData.kind + qsTr(" · 距当前视图 ")
                                + (resultRow.modelData.distance >= 1000
                                    ? (resultRow.modelData.distance / 1000).toFixed(1) + " km"
                                    : Math.round(resultRow.modelData.distance) + " m")
                                + "\n" + Number(resultRow.modelData.latitude).toFixed(5)
                                + ", " + Number(resultRow.modelData.longitude).toFixed(5)
                                + (resultRow.modelData.matchedName !== resultRow.modelData.name
                                    ? qsTr("\n匹配别名：") + resultRow.modelData.matchedName : "")
                            textFormat: Text.PlainText
                            color: "#64748b"
                            font.pixelSize: 12
                            wrapMode: Text.WrapAnywhere
                        }
                        RowLayout
                        {
                            Layout.fillWidth: true
                            Button
                            {
                                Layout.fillWidth: true
                                text: qsTr("设为起点")
                                onClicked: panel.useSearchResult(true, resultRow.modelData)
                            }
                            Button
                            {
                                Layout.fillWidth: true
                                text: qsTr("设为终点")
                                onClicked: panel.useSearchResult(false, resultRow.modelData)
                            }
                        }
                    }
                }
            }
            Label
            {
                Layout.fillWidth: true
                text: qsTr("搜索位置为地物轮廓附近，不一定是入口；导航会吸附到附近可通行道路。南京至阿克苏驾车会自动使用已生成的连续路网，步行保留区域距离限制。")
                wrapMode: Text.WordWrap
                font.pixelSize: 11
                color: "#64748b"
            }
        }
    }
}
