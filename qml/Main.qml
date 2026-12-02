pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtPositioning
import QtCore

ApplicationWindow
{
    id: window
    visible: true
    width: 1280
    height: 800
    minimumWidth: 960
    minimumHeight: 600
    title: "quick3D-map"
    font.pixelSize: 14
    color: "#edf2f7"

    required property var placeSearch
    required property var navigationSearch
    property var viewCenter: QtPositioning.coordinate(saved.latitude, saved.longitude)
    property string locationError: ""
    property string selectedPlaceName: ""

    Settings
    {
        id: saved
        category: "Quick3DMap"
        property real latitude: 22.5429
        property real longitude: 114.0596
    }

    onClosing:
    {
        saved.latitude = viewCenter.latitude
        saved.longitude = viewCenter.longitude
        window.placeSearch.cancel()
        window.navigationSearch.cancel()
    }

    function searchPlace()
    {
        locationError = ""
        placePopup.open()
        window.placeSearch.search(placeQuery.text, viewCenter.latitude, viewCenter.longitude)
    }

    function selectPlace(result)
    {
        if (result.regionCode)
        {
            // 区域建议继续查询原关键词，不能把行政区中心误当作目标地点。
            window.placeSearch.searchInRegion(result.query, result.regionCode)
            placePopup.open()
            return
        }
        var latitude = Number(result.latitude)
        var longitude = Number(result.longitude)
        var coordinate = QtPositioning.coordinate(latitude, longitude)
        if (!coordinate.isValid || Math.abs(latitude) > 80)
        {
            locationError = qsTr("该位置超出三维地图支持范围（纬度 ±80°）。")
            return
        }
        locationError = ""
        selectedPlaceName = result.name || ""
        viewCenter = coordinate
        terrainPage.locateSearchResult(result)
        placePopup.close()
    }

    function locateCoordinate()
    {
        var latitude = Number(latitudeField.text)
        var longitude = Number(longitudeField.text)
        if (latitudeField.text.trim() === "" || longitudeField.text.trim() === ""
            || !isFinite(latitude) || !isFinite(longitude)
            || Math.abs(latitude) > 80 || Math.abs(longitude) > 180)
        {
            locationError = qsTr("请输入有效经纬度：纬度 ±80°，经度 ±180°。")
            return
        }
        selectPlace((
        {
            name: qsTr("经纬度定位"),
            latitude: latitude,
            longitude: longitude,
            regions: []
        }))
    }

    Connections
    {
        target: window.placeSearch
        function onResultsChanged()
        {
            var matches = window.placeSearch.results
            // 完全同名且唯一时直接定位；其他结果由用户在候选中选择。
            if (matches.length === 1 && !matches[0].regionCode
                && matches[0].name === placeQuery.text.trim())
            {
                window.selectPlace(matches[0])
            }
        }
    }

    header: ToolBar
    {
        ColumnLayout
        {
            anchors.fill: parent
            anchors.margins: 8
            spacing: 6
            RowLayout
            {
                Layout.fillWidth: true
                TextField
                {
                    id: placeQuery
                    Layout.fillWidth: true
                    placeholderText: qsTr("天地图查询：城市、学校、地标或地址")
                    onAccepted: window.searchPlace()
                    onTextEdited: window.placeSearch.cancel()
                }
                Button
                {
                    text: window.placeSearch.busy ? qsTr("搜索中…") : qsTr("搜索定位")
                    enabled: placeQuery.text.trim().length >= 2 && !window.placeSearch.busy
                    onClicked: window.searchPlace()
                }
                Button
                {
                    text: qsTr("候选结果")
                    onClicked: placePopup.open()
                }
            }
            RowLayout
            {
                Layout.fillWidth: true
                Label
                {
                    text: qsTr("纬度")
                }
                TextField
                {
                    id: latitudeField
                    Layout.preferredWidth: 130
                    text: window.viewCenter.latitude.toFixed(6)
                    selectByMouse: true
                    onAccepted: window.locateCoordinate()
                }
                Label
                {
                    text: qsTr("经度")
                }
                TextField
                {
                    id: longitudeField
                    Layout.preferredWidth: 130
                    text: window.viewCenter.longitude.toFixed(6)
                    selectByMouse: true
                    onAccepted: window.locateCoordinate()
                }
                Button
                {
                    text: qsTr("定位")
                    onClicked: window.locateCoordinate()
                }
                Label
                {
                    Layout.fillWidth: true
                    text: window.locationError || window.selectedPlaceName
                    color: window.locationError ? "#b33b29" : "#475569"
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                }
            }
        }
        implicitHeight: 104
    }

    TerrainPage
    {
        id: terrainPage
        anchors.fill: parent
        activeView: true
        navigationSearch: window.navigationSearch
        center: window.viewCenter
        onCenterRequested: (coordinate) => window.viewCenter = coordinate
    }

    Popup
    {
        id: placePopup
        parent: Overlay.overlay
        x: Math.max(12, (parent.width - width) / 2)
        y: window.header.height + 12
        width: Math.min(700, parent.width - 24)
        padding: 16
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        ColumnLayout
        {
            width: parent.width
            spacing: 10
            RowLayout
            {
                Layout.fillWidth: true
                Label
                {
                    Layout.fillWidth: true
                    text: qsTr("天地图地名查询与离线候选")
                    font.bold: true
                }
                BusyIndicator
                {
                    running: window.placeSearch.busy
                    visible: running
                    Layout.preferredWidth: 28
                    Layout.preferredHeight: 28
                }
                Button
                {
                    text: qsTr("取消查询")
                    enabled: window.placeSearch.busy
                    onClicked: window.placeSearch.cancel()
                }
            }
            Label
            {
                Layout.fillWidth: true
                text: window.placeSearch.status
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
            }
            ListView
            {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(window.placeSearch.results.length * 72,
                    Math.max(100, window.height - window.header.height - 210))
                model: window.placeSearch.results
                clip: true
                ScrollBar.vertical: ScrollBar
                {
                }
                delegate: ItemDelegate
                {
                    id: candidate
                    required property var modelData
                    width: ListView.view.width
                    contentItem: Label
                    {
                        text: candidate.modelData.name + (candidate.modelData.address ? "\n" + candidate.modelData.address : "")
                        textFormat: Text.PlainText
                        wrapMode: Text.WordWrap
                    }
                    onClicked: window.selectPlace(candidate.modelData)
                }
            }
            Label
            {
                Layout.fillWidth: true
                text: qsTr("查询合并附近离线名称、搜索缓存与天地图地名搜索 V2 结果；联网查询需要 Key 具备相应服务权限。© 天地图")
                wrapMode: Text.WordWrap
                font.pixelSize: 12
            }
        }
    }
}
