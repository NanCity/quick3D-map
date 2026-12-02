import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtPositioning
import Quick3DMap 1.0

Rectangle
{
    id: page
    required property var navigationSearch
    property var center
    property bool activeView: false
    property real bottomInset: 0
    readonly property real sidebarWidth: 318
    property bool cityLabelsVisible: true
    property var cityChoices: []
    readonly property var terrainSpans: [1000, 3000, 8000, 12000, 20000]
    property var pendingPlace: null
    property var loadingPlace: null
    property bool pageReady: false
    property bool cityOptionsReady: false
    signal centerRequested(var coordinate)
    color: "#e8f5ff"
    function updateNavigationCamera()
    {
        terrain.setNavigationCameraPose(navigationPanel.following ? navigator.coordinate : QtPositioning.coordinate(),
            navigationPanel.following ? navigator.heading : 0)
    }

    Component.onCompleted:
    {
        pageReady = true
        terrain.refreshFullCityOptions()
        locationSync.start()
    }
    onActiveViewChanged:
    {
        if (!pageReady)
        {
            return
        }
        if (activeView)
        {
            // 等 processingEnabled 等绑定完成更新后，再提交新的中心与城市库。
            locationSync.start()
        }
        else
        {
            navigator.pause()
            page.navigationSearch.cancel()
            locationSync.stop()
            if (loadingPlace)
            {
                // 隐藏后尚未完成的定位留待恢复，旧城市回调不能改写新的浏览位置。
                pendingPlace = loadingPlace
                loadingPlace = null
            }
            terrain.cancelCityLocation()
        }
    }
    function updateCityChoices()
    {
        if (!citySearch || !fullCityChoice)
        {
            return
        }
        var oldIndex = fullCityChoice.currentIndex
        var oldPath = oldIndex >= 0 && oldIndex < cityChoices.length ? cityChoices[oldIndex].path : ""
        var query = citySearch.text.trim().toLowerCase()
        var options = terrain.fullCityOptions
        var result = []
        var selected = -1
        for (var i = 0; i < options.length; ++i)
        {
            if (options[i].label.toLowerCase().indexOf(query) >= 0)
            {
                result.push((
                {
                    label: options[i].label,
                    sourceIndex: i,
                    path: options[i].path
                }))
                if (options[i].path === oldPath)
                {
                    selected = result.length - 1
                }
            }
        }
        cityChoices = result
        fullCityChoice.currentIndex = selected >= 0 ? selected : (result.length > 0 ? 0 : -1)
    }
    function resetView()
    {
        navigationPanel.releaseFollow()
        pendingPlace = null
        loadingPlace = null
        locationSync.stop()
        terrain.cancelCityLocation()
        terrain.resetCamera()
        if (pageReady && activeView)
        {
            locationSync.start()
        }
    }

    function locateSearchResult(result)
    {
        navigationPanel.releaseFollow()
        navigator.pause()
        terrain.cancelCityLocation()
        loadingPlace = null
        pendingPlace = result
        console.debug("[PlaceLocation] queued", result.name, result.latitude, result.longitude,
                      "active:", activeView)
        if (pageReady && activeView)
        {
            locationSync.start()
        }
    }

    function applyPendingLocation()
    {
        if (!pageReady || !activeView || loadingPlace)
        {
            return
        }
        if (terrain.fullCityOptionsLoading || !cityOptionsReady)
        {
            if (!terrain.fullCityOptionsLoading)
            {
                terrain.refreshFullCityOptions()
            }
            return
        }
        if (!pendingPlace)
        {
            // 普通进入三维也按当前地图中心选择周边数据，不依赖先搜索地名或手动选城。
            terrain.loadSurroundingData()
            return
        }
        var result = pendingPlace
        pendingPlace = null
        console.debug("[PlaceLocation] applying", result.name, result.latitude, result.longitude)
        terrain.locatePlace(Number(result.latitude), Number(result.longitude), result.regions || [])
        loadingPlace = terrain.fullCityLoading ? result : null
    }

    Timer
    {
        id: locationSync
        interval: 0
        repeat: false
        onTriggered: page.applyPendingLocation()
    }

    NavigationController
    {
        id: navigator
        mapView: terrain
    }

    FrameAnimation
    {
        running: page.activeView && navigator.running
        onTriggered:
        {
            navigator.advanceFrame()
            if (navigationPanel.following)
            {
                terrain.presentNavigationFrame()
            }
        }
    }

    TerrainView
    {
        id: terrain
        objectName: "terrainView"
        anchors.fill: parent
        anchors.bottomMargin: page.bottomInset
        // 右侧信息和设置使用独立区域，三维相机按剩余宽度居中，不在地图上覆盖面板。
        anchors.rightMargin: page.sidebarWidth
        center: page.center
        // 独立地图仅浏览地物，不依赖飞控或航迹上下文。
        vehiclePositionAvailable: false
        followVehicle: false
        processingEnabled: page.activeView
        // 三维只显示已有地形和地物模型，不加载卫星影像。
        imageryEnabled: false
        onBrowseCenterRequested: (coordinate) => page.centerRequested(coordinate)
        Component.onCompleted:
        {
            resetCamera()
        }
    }
    Connections
    {
        target: navigator
        function onPoseChanged()
        {
            page.updateNavigationCamera()
        }
    }
    Connections
    {
        target: navigationPanel
        function onFollowingChanged()
        {
            page.updateNavigationCamera()
        }
    }
    TerrainScene3D
    {
        anchors.fill: parent
        anchors.bottomMargin: page.bottomInset
        anchors.rightMargin: page.sidebarWidth
        controller: terrain
        navigation: navigator
        visible: page.activeView
    }
    PinchArea
    {
        id: gesture
        anchors.fill: parent
        anchors.bottomMargin: page.bottomInset
        anchors.rightMargin: page.sidebarWidth
        property bool pinching: false
        property real startDistance: 1950
        onPinchStarted:
        {
            pinching = true
            startDistance = terrain.followDistance
            drag.rebase = true
        }
        onPinchUpdated: (event) => {
            if (event.scale > 0)
            {
                terrain.followDistance = startDistance / event.scale
            }
        }
        onPinchFinished:
        {
            pinching = false
            drag.rebase = true
        }
        MouseArea
        {
            id: drag
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            property real lastX: 0
            property real lastY: 0
            property bool rebase: false
            property real pressX: 0
            property real pressY: 0
            property bool hasDragged: false
            // 显式声明事件参数，避免 Qt 6 使用已弃用的信号参数注入。
            onPressed: (mouse) => {
                lastX = mouse.x
                lastY = mouse.y
                pressX = mouse.x
                pressY = mouse.y
                hasDragged = false
                rebase = false
            }
            onPositionChanged: (mouse) => {
                if (gesture.pinching || rebase)
                {
                    lastX = mouse.x
                    lastY = mouse.y
                    rebase = false
                    return
                }
                if (pressed)
                {
                    // 先越过点击阈值再平移，避免选起终点时轻微手抖改变拾取位置。
                    if (!hasDragged && Math.hypot(mouse.x - pressX, mouse.y - pressY) < 6)
                    {
                        return
                    }
                    hasDragged = true
                    // 导航时左右键都绕主体观察，不能因轻触或拖动而丢失跟随目标。
                    if ((mouse.buttons & Qt.RightButton) || navigationPanel.following)
                    {
                        terrain.azimuth = (terrain.azimuth - (mouse.x - lastX) * 0.35) % 360
                        terrain.elevation = Math.max(-85, Math.min(85, terrain.elevation + (mouse.y - lastY) * 0.25))
                    }
                    else
                    {
                        terrain.panView(lastX, lastY, mouse.x, mouse.y)
                    }
                    lastX = mouse.x
                    lastY = mouse.y
                }
            }
            onReleased: terrain.finishPan()
            onClicked: (mouse) => {
                if (mouse.button === Qt.LeftButton && !hasDragged && !gesture.pinching
                    && navigationPanel.pickTarget !== "")
                {
                    navigationPanel.acceptPick(terrain.coordinateAt(mouse.x, mouse.y))
                }
            }
            onCanceled:
            {
                rebase = true
                terrain.finishPan()
            }
            onWheel: (wheel) => {
                if (wheel.angleDelta.y !== 0)
                {
                    terrain.followDistance *= wheel.angleDelta.y > 0 ? 1 / 1.2 : 1.2
                }
                wheel.accepted = true
            }
            onDoubleClicked:
            {
                if (navigationPanel.pickTarget === "")
                {
                    if (navigationPanel.following)
                    {
                        navigationPanel.focusTraveler()
                    }
                    else
                    {
                        terrain.resetCamera()
                    }
                }
            }
        }
    }
    Rectangle
    {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.margins: 16
        z: 30
        width: Math.min(380, terrain.width - 32)
        height: pickHint.implicitHeight + 24
        radius: 10
        color: "#f0142136"
        visible: navigationPanel.pickTarget !== ""
        Label
        {
            id: pickHint
            anchors.fill: parent
            anchors.margins: 12
            text: navigationPanel.selectionHint
            color: "white"
            wrapMode: Text.WordWrap
        }
    }
    Canvas
    {
        id: cityLabelOverlay
        anchors.fill: parent
        anchors.bottomMargin: page.bottomInset
        anchors.rightMargin: page.sidebarWidth
        visible: page.activeView && page.cityLabelsVisible && terrain.fullCityEnabled && terrain.sceneEnabled
        property string cachedFont: ""
        property var textWidthCache: Object.create(null)
        property int textCacheCount: 0
        function scheduleRefresh()
        {
            // 使用节流而非反复重启定时器，持续拖动时也能每 100 ms 更新标注。
            if (visible && !cityLabelRefresh.running)
            {
                cityLabelRefresh.start()
            }
        }
        function textBoxWidth(ctx, text)
        {
            var cached = textWidthCache[text]
            if (cached !== undefined)
            {
                return cached
            }
            // 全国连续浏览时限制文字缓存大小，切换字体时另行清空。
            if (textCacheCount >= 1024)
            {
                textWidthCache = Object.create(null)
                textCacheCount = 0
            }
            var result = Math.ceil(ctx.measureText(text).width) + 16
            textWidthCache[text] = result
            textCacheCount += 1
            return result
        }
        function overlapsLabel(box, buckets)
        {
            var firstColumn = Math.floor(box.left / 64)
            var lastColumn = Math.floor((box.left + box.width) / 64)
            var firstRow = Math.floor(box.top / 64)
            var lastRow = Math.floor((box.top + box.height) / 64)
            for (var row = firstRow; row <= lastRow; ++row)
            {
                for (var column = firstColumn; column <= lastColumn; ++column)
                {
                    var nearby = buckets[column + "/" + row]
                    if (!nearby)
                    {
                        continue
                    }
                    for (var i = 0; i < nearby.length; ++i)
                    {
                        var other = nearby[i]
                        if (box.left < other.left + other.width + 4 && box.left + box.width + 4 > other.left
                                && box.top < other.top + other.height + 3 && box.top + box.height + 3 > other.top)
                        {
                            return true
                        }
                    }
                }
            }
            return false
        }
        function occupyLabel(box, buckets)
        {
            // 将避让间距计入占用格；跨格文字加入所有相交格，避免漏检。
            var firstColumn = Math.floor((box.left - 4) / 64)
            var lastColumn = Math.floor((box.left + box.width + 4) / 64)
            var firstRow = Math.floor((box.top - 3) / 64)
            var lastRow = Math.floor((box.top + box.height + 3) / 64)
            for (var row = firstRow; row <= lastRow; ++row)
            {
                for (var column = firstColumn; column <= lastColumn; ++column)
                {
                    var key = column + "/" + row
                    if (!buckets[key])
                    {
                        buckets[key] = []
                    }
                    buckets[key].push(box)
                }
            }
        }
        // 屏幕叠字不拦截地图操作；每次投影后按优先级避让相邻标注。
        onPaint:
        {
            var ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            if (!visible)
            {
                return
            }
            var buckets = Object.create(null)
            var shown = 0
            var names = Object.create(null)
            // 字体名包含空格时必须加引号，使用应用已选定且安装的字体。
            var labelWindow = ApplicationWindow.window
            var labelFont = labelWindow ? '12px "' + labelWindow.font.family + '"' : "12px sans-serif"
            if (cachedFont !== labelFont)
            {
                cachedFont = labelFont
                textWidthCache = Object.create(null)
                textCacheCount = 0
            }
            ctx.font = labelFont
            ctx.textAlign = "center"
            ctx.textBaseline = "middle"
            // 后端复用坐标与排序缓存，只返回屏幕内最多 256 个候选。
            var following = navigator.running && navigationPanel.following
            var candidates = terrain.visibleSceneLabels(following ? 96 : 256)
            for (var j = 0; j < candidates.length && shown < (following ? 24 : 80); ++j)
            {
                var item = candidates[j]
                var key = item.labelKey
                if (names[key])
                {
                    continue
                }
                if (item.x < 0 || item.y < 0 || item.x > width || item.y > height)
                {
                    continue
                }
                var text = item.labelText
                var boxWidth = textBoxWidth(ctx, text)
                var box = (
                {
                    left: item.x - boxWidth / 2,
                    top: item.y - 25,
                    width: boxWidth,
                    height: 21
                })
                if (box.left < 0 || box.left + box.width > width || box.top < 0)
                {
                    continue
                }
                if (overlapsLabel(box, buckets))
                {
                    continue
                }
                occupyLabel(box, buckets)
                shown += 1
                names[key] = true
                ctx.fillStyle = item.kind === "landmark" ? "rgba(145,67,14,0.90)" : "rgba(22,42,60,0.86)"
                ctx.fillRect(box.left, box.top, box.width, box.height)
                ctx.beginPath()
                ctx.moveTo(item.x, box.top + box.height)
                ctx.lineTo(item.x, item.y)
                ctx.strokeStyle = "rgba(255,255,255,0.9)"
                ctx.lineWidth = 1
                ctx.stroke()
                ctx.beginPath()
                ctx.arc(item.x, item.y, 2, 0, Math.PI * 2)
                ctx.fillStyle = "#ffffff"
                ctx.fill()
                ctx.fillStyle = "#ffffff"
                ctx.fillText(text, item.x, box.top + box.height / 2)
            }
        }
        onVisibleChanged: requestPaint()
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
    }
    Timer
    {
        id: cityLabelRefresh
        interval: navigator.running && navigationPanel.following ? 250 : 100
        repeat: false
        onTriggered:
        {
            if (page.activeView)
            {
                cityLabelOverlay.requestPaint()
            }
        }
    }
    Connections
    {
        target: terrain
        function onCameraChanged()
        {
            cityLabelOverlay.scheduleRefresh()
        }
        function onCenterChanged()
        {
            cityLabelOverlay.scheduleRefresh()
        }
        function onStatusChanged()
        {
            cityLabelOverlay.scheduleRefresh()
        }
        function onSceneLabelsChanged()
        {
            cityLabelOverlay.scheduleRefresh()
        }
        function onSceneLayersChanged()
        {
            cityLabelOverlay.scheduleRefresh()
        }
        function onVehiclePositionAvailableChanged()
        {
            cityLabelOverlay.scheduleRefresh()
        }
        function onFullCityOptionsChanged()
        {
            page.cityOptionsReady = true
            page.updateCityChoices()
            locationSync.start()
        }
        function onFullCityChanged()
        {
            if (!terrain.fullCityLoading)
            {
                page.loadingPlace = null
            }
        }
    }
    Rectangle
    {
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 32
        width: page.sidebarWidth
        color: "#edf2f7"
        border.color: "#dbe3ed"
    }
    Rectangle
    {
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 16
        anchors.bottomMargin: 48
        width: page.sidebarWidth - 32
        radius: 12
        color: "#faffffff"
        border.color: "#cbd5e1"
        Flickable
        {
            anchors.fill: parent
            anchors.margins: 16
            contentWidth: width
            contentHeight: controls.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollIndicator.vertical: ScrollIndicator
            {
            }
            ColumnLayout
            {
                id: controls
                width: parent.width
                spacing: 10
                Label
                {
                    text: qsTr("三维地图")
                    font.pixelSize: 20
                    font.weight: Font.DemiBold
                    color: "#173454"
                }
                Label
                {
                    Layout.fillWidth: true
                    text: navigationPanel.following
                        ? qsTr("跟随视角 · 拖动环绕人 / 车\n滚轮 / 双指缩放 · 双击恢复后方")
                        : qsTr("左键平移 · 右键转动\n滚轮 / 双指缩放 · 双击复位")
                    color: "#64748b"
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                }
                NavigationPanel
                {
                    id: navigationPanel
                    Layout.fillWidth: true
                    navigation: navigator
                    mapController: terrain
                    labelSearch: page.navigationSearch
                    onSearchPlaceSelected: (place) => {
                        page.centerRequested(QtPositioning.coordinate(Number(place.latitude), Number(place.longitude)))
                        terrain.followDistance = 700
                        terrain.elevation = -35
                    }
                    onReleaseCamera:
                    {
                        if (navigator.coordinate.isValid)
                        {
                            page.centerRequested(navigator.coordinate)
                        }
                    }
                    onOverviewRequested:
                    {
                        navigationPanel.releaseFollow()
                        page.centerRequested(navigator.routeCenter)
                        terrain.elevation = -45
                        terrain.followDistance = Math.min(16000, Math.max(300,
                            navigator.routeSpan * 1.15 / Math.min(1, terrain.width / Math.max(1, terrain.height))))
                    }
                    onNanjingRequested:
                    {
                        navigationPanel.releaseFollow()
                        navigator.pause()
                        page.centerRequested(QtPositioning.coordinate(32.0417, 118.7841))
                        page.locateSearchResult((
                        {
                            name: qsTr("南京市"),
                            latitude: 32.0417,
                            longitude: 118.7841,
                            regions: ["江苏省", "南京市"]
                        }))
                    }
                    onAksuRequested:
                    {
                        navigationPanel.releaseFollow()
                        navigator.pause()
                        page.centerRequested(QtPositioning.coordinate(41.1686701, 80.2581875))
                        page.locateSearchResult((
                        {
                            name: qsTr("阿克苏市"),
                            latitude: 41.1686701,
                            longitude: 80.2581875,
                            regions: ["新疆维吾尔自治区", "阿克苏地区", "阿克苏市"]
                        }))
                    }
                }
                GroupBox
                {
                    Layout.fillWidth: true
                    title: qsTr("全国无高程地图")
                    ColumnLayout
                    {
                        width: parent.width
                        TextField
                        {
                            id: citySearch
                            Layout.fillWidth: true
                            placeholderText: qsTr("搜索已转换城市或编号")
                            onTextChanged: page.updateCityChoices()
                        }
                        ComboBox
                        {
                            id: fullCityChoice
                            Layout.fillWidth: true
                            model: page.cityChoices
                            textRole: "label"
                            onActivated:
                            {
                                // 用户选定城市后直接加载，筛选或刷新引起的索引变化不触发切城。
                                if (currentIndex >= 0 && currentIndex < page.cityChoices.length)
                                {
                                    navigationPanel.releaseFollow()
                                    navigator.pause()
                                    terrain.loadFullCity(page.cityChoices[currentIndex].sourceIndex, false)
                                }
                            }
                        }
                        Button
                        {
                            Layout.fillWidth: true
                            text: qsTr("选择城市数据库…")
                            onClicked:
                            {
                                navigationPanel.releaseFollow()
                                navigator.pause()
                                terrain.loadFullCity(fullCityChoice.currentIndex >= 0
                                    ? page.cityChoices[fullCityChoice.currentIndex].sourceIndex : 0, true)
                            }
                        }
                        CheckBox
                        {
                            text: qsTr("显示道路、建筑和地标名称")
                            checked: page.cityLabelsVisible
                            onToggled: page.cityLabelsVisible = checked
                        }
                        Label
                        {
                            Layout.fillWidth: true
                            text: terrain.fullCityStatus || qsTr("离线读取城市矢量；地面统一为零，建筑高度保留。")
                            wrapMode: Text.WordWrap
                            font.pixelSize: 12
                            color: "#245f9c"
                        }
                        Label
                        {
                            Layout.fillWidth: true
                            visible: terrain.fullCityEnabled
                            text: terrain.errorText !== "" ? terrain.errorText : terrain.sceneStatus
                            wrapMode: Text.WordWrap
                            font.pixelSize: 12
                            color: "#245f9c"
                        }
                        Label
                        {
                            Layout.fillWidth: true
                            text: qsTr("© OpenStreetMap contributors · ODbL。树列按线生成示意树；建筑分部可能与整体建筑重叠。")
                            wrapMode: Text.WordWrap
                            font.pixelSize: 11
                            color: "#8a5308"
                        }
                    }
                }
                ComboBox
                {
                    Layout.fillWidth: true
                    // 范围由后端恢复和保存，切城或重新进入页面时同步实际选项。
                    currentIndex: page.terrainSpans.indexOf(terrain.spanMeters)
                    model: page.terrainSpans.map(function(span) {
                        return qsTr("基础加载范围 %1 km").arg(span / 1000)
                    })
                    onActivated:
                    {
                        terrain.spanMeters = page.terrainSpans[currentIndex]
                        terrain.resetCamera()
                    }
                }
                Label
                {
                    Layout.fillWidth: true
                    text: qsTr("城市地物随相机视角和缩放自动加载，优先显示视野中心，并预取视野边缘。")
                    color: "#64748b"
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                }
                ComboBox
                {
                    Layout.fillWidth: true
                    model: [qsTr("贴地细分：基础 33 × 33"), qsTr("贴地细分：精细 65 × 65"), qsTr("贴地细分：高 129 × 129")]
                    currentIndex: terrain.gridSize === 129 ? 2 : (terrain.gridSize === 65 ? 1 : 0)
                    onActivated: terrain.gridSize = currentIndex === 2 ? 129 : (currentIndex === 1 ? 65 : 33)
                }
                Label
                {
                    Layout.fillWidth: true
                    text: terrain.meshDescription + qsTr("\n不使用地面高程；网格密度只影响贴地几何细分。")
                    color: "#64748b"
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                }
                ComboBox
                {
                    Layout.fillWidth: true
                    model: [qsTr("渲染：画质优先"), qsTr("渲染：均衡"), qsTr("渲染：流畅优先")]
                    currentIndex: terrain.renderQuality
                    onActivated: terrain.renderQuality = currentIndex
                }
                Label
                {
                    Layout.fillWidth: true
                    text: terrain.renderQuality === 0 ? qsTr("完整立面与阴影，4 倍抗锯齿。")
                        : terrain.renderQuality === 1 ? qsTr("简化远景立面，仅保留中心附近阴影，2 倍抗锯齿。")
                        : qsTr("简化远景立面，关闭阴影，2 倍抗锯齿。")
                    color: "#64748b"
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                }
                RowLayout
                {
                    Layout.fillWidth: true
                    Button
                    {
                        text: "+"
                        onClicked: terrain.followDistance /= 1.5
                    }
                    Button
                    {
                        text: "−"
                        onClicked: terrain.followDistance *= 1.5
                    }
                    Button
                    {
                        Layout.fillWidth: true
                        text: qsTr("复位")
                        onClicked: terrain.resetCamera()
                    }
                }
                Label
                {
                    text: qsTr("观察距离 %1 m").arg(terrain.followDistance.toFixed(0))
                    color: "#475569"
                }
                Label
                {
                    Layout.fillWidth: true
                    text: terrain.loading ? qsTr("正在生成无高程平面…")
                        : (terrain.terrainReady ? qsTr("无高程模式 · 地面参考 0 m，非实测海拔") : qsTr("尚未加载平面网格"))
                    wrapMode: Text.WordWrap
                    color: "#245f9c"
                }
                Label
                {
                    Layout.fillWidth: true
                    visible: terrain.errorText !== ""
                    text: terrain.errorText
                    color: "#b33b29"
                    wrapMode: Text.WordWrap
                }
                Button
                {
                    Layout.fillWidth: true
                    text: qsTr("重新加载地图")
                    enabled: !terrain.loading
                    onClicked: terrain.reload()
                }
                CheckBox
                {
                    text: qsTr("周边地物")
                    checked: terrain.sceneEnabled
                    onToggled: terrain.sceneEnabled = checked
                }
                Label
                {
                    Layout.fillWidth: true
                    text: terrain.sceneStatus + (terrain.sceneDetails !== "" ? "\n" + terrain.sceneDetails : "")
                    color: "#64748b"
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                }
            }
        }
    }
}
