#include "ACFLyTerrainImagery.h"
#include "TileService.h"
#include <QNetworkReply>
#include <QPointer>

#include <QBuffer>
#include <QDebug>
#include <QImageReader>
#include <QNetworkRequest>
#include <QPainter>
#include <QtMath>
#include <cmath>

ACFLyTerrainImagery::ACFLyTerrainImagery(QObject *parent) : QObject(parent)
{
    TileService::configureCache(&_network, QStringLiteral("imagery"));
    _deadline.setSingleShot(true);
    _deadline.setInterval(30000);
    connect(&_deadline, &QTimer::timeout, this, &ACFLyTerrainImagery::finish);
}

ACFLyTerrainImagery::~ACFLyTerrainImagery()
{
    cancel();
}

QPointF ACFLyTerrainImagery::project(const QGeoCoordinate &coordinate)
{
    const double latitude = qBound(-85.05112878, coordinate.latitude(), 85.05112878);
    const double sine = std::sin(qDegreesToRadians(latitude));
    return QPointF((coordinate.longitude() + 180) / 360,
                   0.5 - std::log((1 + sine) / (1 - sine)) / (4 * M_PI));
}

void ACFLyTerrainImagery::cancel()
{
    _running = false;
    _deadline.stop();
    _pending.clear();
    const auto replies = _active;
    _active.clear();
    for (auto *reply : replies)
    {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
}

void ACFLyTerrainImagery::request(const QGeoCoordinate &center, double span, const QString &mapType, int quality)
{
    _fallbacks = 0;
    requestAtZoom(center, span, mapType, quality, 20);
}

void ACFLyTerrainImagery::requestAtZoom(const QGeoCoordinate &center, double span, const QString &mapType, int quality, int maximumZoom)
{
    cancel();
    _atlas = QImage();
    _bounds = QRectF();
    _mapType = mapType;
    _center = center;
    _span = span;
    _quality = quality;
    _placeholderTiles = 0;
    _total = 0;
    _finished = 0;
    _available = 0;
    _running = true;
    if (!center.isValid() || !std::isfinite(span) || span <= 0 || span > 20000 || std::abs(center.latitude()) > 80
        || (mapType != QStringLiteral("Bing Satellite") && mapType != QStringLiteral("Bing Hybrid")))
    {
        finish();
        return;
    }

    const double metersPerDegree = 111319.490793;
    const double longitudeScale = metersPerDegree * std::cos(qDegreesToRadians(center.latitude()));
    const double halfLatitude = span / (2 * metersPerDegree);
    const double halfLongitude = span / (2 * longitudeScale);
    const QPointF northWest = project(QGeoCoordinate(center.latitude() + halfLatitude, center.longitude()));
    const QPointF southEast = project(QGeoCoordinate(center.latitude() - halfLatitude, center.longitude()));
    const double left = northWest.x() - halfLongitude / 360;
    const double right = northWest.x() + halfLongitude / 360;
    int x0 = 0;
    int y0 = 0;
    int columns = 0;
    int rows = 0;
    // 清晰度只增加纹理预算，不伪造源影像细节；并发仍保持 4，避免瞬时请求过多。
    const int maximumAxis = quality <= 0 ? 6 : (quality == 1 ? 12 : 16);
    _deadline.setInterval(quality <= 0 ? 30000 : 90000);
    for (_zoom = qBound(1, maximumZoom, 20); _zoom >= 1; --_zoom)
    {
        const int count = 1 << _zoom;
        x0 = static_cast<int>(std::floor(left * count));
        y0 = qBound(0, static_cast<int>(std::floor(northWest.y() * count)), count - 1);
        const int x1 = static_cast<int>(std::floor(right * count));
        const int y1 = qBound(0, static_cast<int>(std::floor(southEast.y() * count)), count - 1);
        columns = x1 - x0 + 1;
        rows = y1 - y0 + 1;
        if (columns > 0 && rows > 0 && columns <= maximumAxis && rows <= maximumAxis)
        {
            break;
        }
    }
    if (_zoom < 1)
    {
        finish();
        return;
    }
    const double count = 1 << _zoom;
    _bounds = QRectF(x0 / count, y0 / count, columns / count, rows / count);
    _atlas = QImage(columns * 256, rows * 256, QImage::Format_ARGB32_Premultiplied);
    if (_atlas.isNull())
    {
        finish();
        return;
    }
    _atlas.fill(Qt::transparent);
    for (int row = 0; row < rows; ++row)
    {
        for (int column = 0; column < columns; ++column)
        {
            Tile tile;
            // 日期变更线两侧的请求横坐标环绕，图集列号仍保持连续。
            const int worldTiles = 1 << _zoom;
            tile.x = ((x0 + column) % worldTiles + worldTiles) % worldTiles;
            tile.y = y0 + row;
            tile.column = column;
            tile.row = row;
            _pending.enqueue(tile);
        }
    }
    _total = _pending.size();
    _deadline.start();
    pump();
}

void ACFLyTerrainImagery::queuePump()
{
    if (_pumpQueued || !_running)
    {
        return;
    }
    _pumpQueued = true;
    QTimer::singleShot(0, this, [this]() {
        _pumpQueued = false;
        pump();
    });
}

void ACFLyTerrainImagery::pump()
{
    if (!_running)
    {
        return;
    }
    while (_active.size() < 4 && !_pending.isEmpty())
    {
        const Tile tile = _pending.dequeue();
        const QNetworkRequest request = TileService::imageryRequest(_zoom, tile.x, tile.y, _mapType);
        if (request.url().isEmpty())
        {
            ++_finished;
            continue;
        }
        auto *reply = _network.get(request);
        // 响应过大时在解码前终止，取消和析构仍由本区域请求统一管理。
        connect(reply, &QNetworkReply::readyRead, this, [reply]() {
            if (reply->bytesAvailable() > 2 * 1024 * 1024)
            {
                reply->abort();
            }
        });
        _active.insert(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, tile]() {
            tileFinished(reply, tile);
        });
        // 无效请求可能在构造期间同步结束，必须补收这类结果。
        if (reply->isFinished())
        {
            const QPointer<QNetworkReply> guard(reply);
            QTimer::singleShot(0, this, [this, guard, tile]() {
                if (guard)
                {
                    tileFinished(guard.data(), tile);
                }
            });
        }
    }
    emit progress(_finished, _total);
    if (_pending.isEmpty() && _active.isEmpty())
    {
        finish();
    }
}

void ACFLyTerrainImagery::tileFinished(QNetworkReply *reply, const Tile &tile)
{
    if (!_running || !_active.remove(reply))
    {
        return;
    }
    if (reply->error() == QNetworkReply::NoError && reply->isReadable())
    {
        QByteArray bytes = reply->readAll();
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        const QSize size = reader.size();
        if (bytes.size() <= 2 * 1024 * 1024 && size.width() > 0
            && size.width() == size.height() && size.width() <= 1024)
        {
            const QImage image = reader.read();
            if (TileService::isPlaceholderTile(image))
            {
                ++_placeholderTiles;
            }
            else if (!image.isNull())
            {
                QPainter painter(&_atlas);
                painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
                painter.drawImage(QRect(tile.column * 256, tile.row * 256, 256, 256), image);
                ++_available;
            }
        }
    }
    reply->disconnect(this);
    reply->deleteLater();
    ++_finished;
    emit progress(_finished, _total);
    queuePump();
}

void ACFLyTerrainImagery::finish()
{
    if (!_running)
    {
        return;
    }
    qDebug() << "[TerrainImagery] completed; zoom:" << _zoom << "available:" << _available << "total:" << _total
        << "placeholders:" << _placeholderTiles << "fallback:" << _fallbacks;
    if (_placeholderTiles > 0 && _fallbacks < 3 && _zoom > 1)
    {
        // 整个识别区域统一回退层级，保持地理范围和采样尺度一致，最多重试三级。
        ++_fallbacks;
        requestAtZoom(_center, _span, _mapType, _quality, _zoom - 1);
        return;
    }
    const QImage image = _available > 0 ? _atlas.convertToFormat(QImage::Format_RGBA8888_Premultiplied) : QImage();
    const QRectF bounds = _bounds;
    const int available = _available;
    const int total = _total;
    cancel();
    // 透明的缺图区域由渲染器保留高程着色，不拉伸邻近瓦片填补缺失位置。
    emit completed(image, bounds, available, total);
}
