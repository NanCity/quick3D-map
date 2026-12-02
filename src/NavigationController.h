#pragma once

#include "map/TerrainMapView.h"
#include <QElapsedTimer>
#include <QPointer>
#include <QProcess>
#include <QTimer>

// 离线算路与动画状态独立于地图地物加载；帧更新只改变模型位置，不重新上传路线网格。
class NavigationController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(TerrainMapView *mapView READ mapView WRITE setMapView NOTIFY changed)
    Q_PROPERTY(QString mode READ mode WRITE setMode NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool hasStart READ hasStart NOTIFY changed)
    Q_PROPERTY(bool hasEnd READ hasEnd NOTIFY changed)
    Q_PROPERTY(bool hasRoute READ hasRoute NOTIFY changed)
    Q_PROPERTY(bool running READ running NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QGeoCoordinate startCoordinate READ startCoordinate NOTIFY changed)
    Q_PROPERTY(QGeoCoordinate endCoordinate READ endCoordinate NOTIFY changed)
    Q_PROPERTY(QString startName READ startName NOTIFY changed)
    Q_PROPERTY(QString endName READ endName NOTIFY changed)
    Q_PROPERTY(QGeoCoordinate coordinate READ coordinate NOTIFY poseChanged)
    Q_PROPERTY(QVector3D startPosition READ startPosition NOTIFY changed)
    Q_PROPERTY(QVector3D endPosition READ endPosition NOTIFY changed)
    Q_PROPERTY(QVector3D travelerPosition READ travelerPosition NOTIFY poseChanged)
    Q_PROPERTY(float heading READ heading NOTIFY poseChanged)
    Q_PROPERTY(double distance READ distance NOTIFY changed)
    Q_PROPERTY(double duration READ duration NOTIFY changed)
    Q_PROPERTY(QGeoCoordinate routeCenter READ routeCenter NOTIFY changed)
    Q_PROPERTY(double routeSpan READ routeSpan NOTIFY changed)
    Q_PROPERTY(double progress READ progress NOTIFY poseChanged)
    Q_PROPERTY(double traveledDistance READ traveledDistance NOTIFY poseChanged)
    Q_PROPERTY(double playbackSpeed READ playbackSpeed WRITE setPlaybackSpeed NOTIFY changed)
    Q_PROPERTY(QQuick3DGeometry *routeGeometry READ routeGeometry CONSTANT)

public:
    explicit NavigationController(QObject *parent = nullptr);
    ~NavigationController() override;
    TerrainMapView *mapView() const;
    void setMapView(TerrainMapView *view);
    QString mode() const;
    void setMode(const QString &mode);
    bool busy() const;
    bool hasStart() const;
    bool hasEnd() const;
    bool hasRoute() const;
    bool running() const;
    QString status() const;
    QGeoCoordinate startCoordinate() const;
    QGeoCoordinate endCoordinate() const;
    QString startName() const;
    QString endName() const;
    QGeoCoordinate coordinate() const;
    QVector3D startPosition() const;
    QVector3D endPosition() const;
    QVector3D travelerPosition() const;
    float heading() const;
    double distance() const;
    double duration() const;
    QGeoCoordinate routeCenter() const;
    double routeSpan() const;
    double progress() const;
    double traveledDistance() const;
    double playbackSpeed() const;
    void setPlaybackSpeed(double speed);
    QQuick3DGeometry *routeGeometry() const;

    Q_INVOKABLE void selectPoint(bool start, double latitude, double longitude, const QString &name = QString());
    Q_INVOKABLE void swapPoints();
    Q_INVOKABLE void plan();
    Q_INVOKABLE void depart();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void clear();
    Q_INVOKABLE void advanceFrame();

signals:
    void changed();
    void poseChanged();
    void routeReady();

private:
    void invalidate();
    void sendRequest();
    void readResponse();
    void fail(const QString &message);
    void adoptRoute(const QJsonObject &response);
    void rebuildGeometry();
    void updatePose(float headingBlend = 1);
    void advance();
    QPointer<TerrainMapView> _map;
    TerrainQuick3DGeometry *_geometry = nullptr;
    QProcess _worker;
    QTimer _timeout;
    bool _running = false;
    QElapsedTimer _clock;
    QByteArray _output;
    QByteArray _diagnostics;
    QByteArray _request;
    quint64 _requestId = 0;
    bool _busy = false;
    QString _mode = QStringLiteral("auto");
    QString _status = QStringLiteral("请在南京或阿克苏地图设置起点和终点");
    QGeoCoordinate _start;
    QGeoCoordinate _end;
    QString _startName;
    QString _endName;
    QGeoCoordinate _coordinate;
    QGeoCoordinate _routeCenter;
    double _routeSpan = 0;
    QVector<QGeoCoordinate> _route;
    QVector<double> _lengths;
    double _distance = 0;
    double _duration = 0;
    double _progress = 0;
    double _speed = 1;
    float _heading = 0;
};
