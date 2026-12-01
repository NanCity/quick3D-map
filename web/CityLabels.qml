pragma ComponentBehavior: Bound

import QtQuick

Canvas
{
    id: overlay
    required property var controller
    required property string fontFamily
    property var excludedRects: []
    property string cachedFont: ""
    property var textWidthCache: Object.create(null)
    property int textCacheCount: 0

    function scheduleRefresh()
    {
        // 节流而非不断重启，持续拖动时仍以最多 10 Hz 跟随相机更新。
        if (visible && !refreshTimer.running)
        {
            refreshTimer.start()
        }
    }

    function textBoxWidth(ctx, text)
    {
        var cached = textWidthCache[text]
        if (cached !== undefined)
        {
            return cached
        }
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
        // 将间距计入所有相交的格子，跨格标注也能正确避让。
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

    // Canvas 不接收鼠标或触摸事件，标注覆盖处仍可拖动、缩放地图。
    onPaint:
    {
        var ctx = getContext("2d")
        if (!ctx)
        {
            return
        }
        ctx.clearRect(0, 0, width, height)
        if (!visible)
        {
            return
        }
        var labelFont = '14px "' + fontFamily + '"'
        if (cachedFont !== labelFont)
        {
            cachedFont = labelFont
            textWidthCache = Object.create(null)
            textCacheCount = 0
        }
        ctx.font = labelFont
        ctx.textAlign = "center"
        ctx.textBaseline = "middle"
        var buckets = Object.create(null)
        for (var r = 0; r < excludedRects.length; ++r)
        {
            var rect = excludedRects[r]
            var reserved = (
            {
                left: rect.x,
                top: rect.y,
                width: rect.width,
                height: rect.height
            })
            occupyLabel(reserved, buckets)
        }
        var names = Object.create(null)
        var shown = 0
        // 复用核心的屏幕投影、图层过滤和优先级，地标优先于道路及普通建筑。
        var candidates = controller.visibleSceneLabels(256)
        for (var j = 0; j < candidates.length && shown < 80; ++j)
        {
            var item = candidates[j]
            if (names[item.labelKey])
            {
                continue
            }
            var boxWidth = textBoxWidth(ctx, item.labelText)
            var box = (
            {
                left: item.x - boxWidth / 2,
                top: item.y - 28,
                width: boxWidth,
                height: 24
            })
            if (box.left < 0 || box.left + box.width > width || box.top < 0
                || box.top + box.height > height || overlapsLabel(box, buckets))
            {
                continue
            }
            occupyLabel(box, buckets)
            names[item.labelKey] = true
            shown += 1
            ctx.fillStyle = item.kind === "landmark" ? "rgba(145,67,14,0.92)" : "rgba(22,42,60,0.88)"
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
            ctx.fillText(item.labelText, item.x, box.top + box.height / 2)
        }
    }

    onVisibleChanged:
    {
        if (visible)
        {
            requestPaint()
        }
        else
        {
            refreshTimer.stop()
        }
    }
    onWidthChanged: scheduleRefresh()
    onHeightChanged: scheduleRefresh()
    onFontFamilyChanged: scheduleRefresh()
    onExcludedRectsChanged: scheduleRefresh()
    Component.onCompleted: scheduleRefresh()

    Timer
    {
        id: refreshTimer
        interval: 100
        repeat: false
        onTriggered: overlay.requestPaint()
    }

    Connections
    {
        target: overlay.controller
        function onRenderStateChanged()
        {
            overlay.scheduleRefresh()
        }
        function onSceneLabelsChanged()
        {
            overlay.scheduleRefresh()
        }
        function onSceneLayersChanged()
        {
            overlay.scheduleRefresh()
        }
        function onStatusChanged()
        {
            overlay.scheduleRefresh()
        }
    }
}
