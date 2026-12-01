#pragma once

#include <QGeoCoordinate>
#include <QImage>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointF>
#include <QQueue>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QTimer>

class QNetworkReply;

// 一次区域影像请求：复用地图瓦片缓存，限制并发与图集尺寸，不持有飞行控制对象。
class ACFLyTerrainImagery : public QObject
{
    Q_OBJECT
public:
    explicit ACFLyTerrainImagery(QObject *parent = nullptr);
    ~ACFLyTerrainImagery() override;
    void request(const QGeoCoordinate &center, double span, const QString &mapType, int quality = 0);
    void cancel();
    static QPointF project(const QGeoCoordinate &coordinate);

signals:
    void progress(int completed, int total);
    void completed(const QImage &image, const QRectF &worldBounds, int available, int total);

private:
    struct Tile
    {
        int x = 0;
        int y = 0;
        int column = 0;
        int row = 0;
    };
    void pump();
    void queuePump();
    void tileFinished(QNetworkReply *reply, const Tile &tile);
    void finish();
    void requestAtZoom(const QGeoCoordinate &center, double span, const QString &mapType, int quality, int maximumZoom);

    QNetworkAccessManager _network;
    QTimer _deadline;
    QQueue<Tile> _pending;
    QSet<QNetworkReply *> _active;
    QImage _atlas;
    QRectF _bounds;
    QString _mapType;
    QGeoCoordinate _center;
    double _span = 0;
    int _quality = 0;
    int _fallbacks = 0;
    int _placeholderTiles = 0;
    int _zoom = 0;
    int _total = 0;
    int _finished = 0;
    int _available = 0;
    bool _running = false;
    bool _pumpQueued = false;
};
