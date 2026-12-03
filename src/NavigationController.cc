#include "NavigationController.h"
#include "CityDataPaths.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QtMath>
#include <algorithm>
#include <cmath>

NavigationController::NavigationController(QObject *parent) : QObject(parent)
{
    _geometry = new TerrainQuick3DGeometry(this);
    _timeout.setSingleShot(true);
    _timeout.setInterval(60000);
    connect(&_timeout, &QTimer::timeout, this, [this]() {
        fail(tr("离线算路超时，请重新规划"));
        _worker.kill();
    });
    connect(&_worker, &QProcess::started, this, &NavigationController::sendRequest);
    connect(&_worker, &QProcess::readyReadStandardOutput, this, &NavigationController::readResponse);
    connect(&_worker, &QProcess::readyReadStandardError, this, [this]() {
        _diagnostics.append(_worker.readAllStandardError());
        _diagnostics = _diagnostics.right(16384);
    });
    connect(&_worker, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        if (_busy)
        {
            fail(tr("离线引擎启动或通信失败：%1").arg(_worker.errorString()));
        }
    });
    connect(&_worker, &QProcess::finished, this, [this](int, QProcess::ExitStatus) {
        readResponse();
        if (_busy)
        {
            fail(tr("离线引擎已退出，请检查 Python 和本地路网。%1")
                 .arg(QString::fromUtf8(_diagnostics.right(1200))));
        }
    });
}

NavigationController::~NavigationController()
{
    if (_worker.state() != QProcess::NotRunning)
    {
        _worker.kill();
        _worker.waitForFinished(1000);
    }
}

TerrainMapView *NavigationController::mapView() const
{
    return _map.data();
}

void NavigationController::setMapView(TerrainMapView *view)
{
    if (_map == view)
    {
        return;
    }
    if (_map)
    {
        disconnect(_map, nullptr, this, nullptr);
    }
    _map = view;
    if (_map)
    {
        connect(_map, &TerrainMapView::terrainSurfaceChanged, this, &NavigationController::rebuildGeometry);
    }
    rebuildGeometry();
}

QString NavigationController::mode() const
{
    return _mode;
}

void NavigationController::setMode(const QString &mode)
{
    if ((mode != QStringLiteral("auto") && mode != QStringLiteral("pedestrian")) || _mode == mode)
    {
        return;
    }
    invalidate();
    _mode = mode;
    _status = tr("方式已切换，请重新规划路线");
    emit changed();
}

bool NavigationController::busy() const
{
    return _busy;
}

bool NavigationController::hasStart() const
{
    return _start.isValid();
}

bool NavigationController::hasEnd() const
{
    return _end.isValid();
}

bool NavigationController::hasRoute() const
{
    return _route.size() >= 2;
}

bool NavigationController::running() const
{
    return _running;
}

QString NavigationController::status() const
{
    return _status;
}

QGeoCoordinate NavigationController::startCoordinate() const
{
    return _start;
}

QGeoCoordinate NavigationController::endCoordinate() const
{
    return _end;
}

QGeoCoordinate NavigationController::coordinate() const
{
    return _coordinate.isValid() ? _coordinate : _start;
}

QString NavigationController::startName() const
{
    return _startName;
}

QString NavigationController::endName() const
{
    return _endName;
}

QVector3D NavigationController::startPosition() const
{
    return _map && hasStart() ? _map->scenePosition(_start, 0.6) : QVector3D();
}

QVector3D NavigationController::endPosition() const
{
    return _map && hasEnd() ? _map->scenePosition(_end, 0.6) : QVector3D();
}

QVector3D NavigationController::travelerPosition() const
{
    const QGeoCoordinate point = coordinate();
    return _map && point.isValid() ? _map->scenePosition(point, 0.6) : QVector3D();
}

float NavigationController::heading() const
{
    return _heading;
}

double NavigationController::distance() const
{
    return _distance;
}

double NavigationController::duration() const
{
    return _duration;
}

double NavigationController::progress() const
{
    return _progress;
}

QGeoCoordinate NavigationController::routeCenter() const
{
    return _routeCenter;
}

double NavigationController::routeSpan() const
{
    return _routeSpan;
}

double NavigationController::traveledDistance() const
{
    return _distance * _progress;
}

double NavigationController::playbackSpeed() const
{
    return _speed;
}

void NavigationController::setPlaybackSpeed(double speed)
{
    if (!std::isfinite(speed))
    {
        return;
    }
    _speed = qBound(1.0, speed, 100.0);
    emit changed();
}

QQuick3DGeometry *NavigationController::routeGeometry() const
{
    return _geometry;
}

void NavigationController::invalidate()
{
    // 每次修改地点或方式都使旧响应失效，后台未结束的请求不能覆盖新路线。
    ++_requestId;
    _timeout.stop();
    _running = false;
    _busy = false;
    _request.clear();
    _route.clear();
    _lengths.clear();
    _distance = 0;
    _duration = 0;
    _progress = 0;
    _coordinate = QGeoCoordinate();
    _geometry->setVertices(QVector<TerrainScene::Vertex>());
    emit poseChanged();
}

void NavigationController::selectPoint(bool start, double latitude, double longitude, const QString &name)
{
    const QGeoCoordinate point(latitude, longitude);
    if (!point.isValid() || !std::isfinite(latitude) || !std::isfinite(longitude))
    {
        return;
    }
    invalidate();
    if (start)
    {
        _start = point;
        _startName = name.simplified().left(200);
    }
    else
    {
        _end = point;
        _endName = name.simplified().left(200);
    }
    _status = hasStart() && hasEnd() ? tr("起终点已设置，可规划路线") : tr("请继续选择另一个地点");
    emit changed();
    emit poseChanged();
}

void NavigationController::swapPoints()
{
    invalidate();
    qSwap(_start, _end);
    qSwap(_startName, _endName);
    _status = tr("已交换起终点");
    emit changed();
    emit poseChanged();
}

void NavigationController::plan()
{
    if (_busy || !hasStart() || !hasEnd())
    {
        return;
    }
    invalidate();
    if (_start.distanceTo(_end) < 2)
    {
        fail(tr("起点和终点过近，请重新选择"));
        return;
    }
    const QString data = CityDataPaths::findDirectory(QStringLiteral("exports/navigation"));
    const QString tools = CityDataPaths::findDirectory(QStringLiteral("tools"));
    const QString script = QDir(tools).filePath(QStringLiteral("offline_navigation_worker.py"));
    if (data.isEmpty() || tools.isEmpty() || !QFileInfo::exists(script))
    {
        fail(tr("未找到城市离线路网或算路工具，请检查数据目录"));
        return;
    }
    QString python = qEnvironmentVariable("QUICK3D_MAP_PYTHON");
    if (python.isEmpty())
    {
        python = QStandardPaths::findExecutable(QStringLiteral("python"));
    }
    if (python.isEmpty())
    {
        python = QStandardPaths::findExecutable(QStringLiteral("python3"));
    }
    if (python.isEmpty())
    {
        fail(tr("未找到 Python，可通过 QUICK3D_MAP_PYTHON 指定解释器路径"));
        return;
    }
    QJsonArray locations;
    const QGeoCoordinate endpoints[] =
    {
        _start, _end
    };
    for (const QGeoCoordinate &coordinate : endpoints)
    {
        QJsonObject location;
        location.insert(QStringLiteral("lat"), coordinate.latitude());
        location.insert(QStringLiteral("lon"), coordinate.longitude());
        locations.append(location);
    }
    QJsonObject request;
    request.insert(QStringLiteral("id"), double(_requestId));
    request.insert(QStringLiteral("mode"), _mode);
    request.insert(QStringLiteral("locations"), locations);
    _request = QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n';
    _busy = true;
    _status = tr("正在使用本地离线路网规划…");
    _timeout.setInterval(_start.distanceTo(_end) > 250000 ? 180000 : 60000);
    _timeout.start();
    emit changed();
    if (_worker.state() == QProcess::NotRunning)
    {
        _output.clear();
        _diagnostics.clear();
        _worker.setProgram(python);
        _worker.setArguments(QStringList() << QStringLiteral("-u") << script << QStringLiteral("--data") << data);
        _worker.setWorkingDirectory(QFileInfo(tools).absolutePath());
        _worker.start();
    }
    else if (_worker.state() == QProcess::Running)
    {
        sendRequest();
    }
}

void NavigationController::sendRequest()
{
    if (_busy && !_request.isEmpty())
    {
        if (_worker.write(_request) != _request.size())
        {
            fail(tr("无法向离线引擎提交请求"));
        }
        _request.clear();
    }
}

void NavigationController::readResponse()
{
    _output.append(_worker.readAllStandardOutput());
    if (_output.size() > 16 * 1024 * 1024)
    {
        fail(tr("离线引擎返回的数据过大"));
        _worker.kill();
        _output.clear();
        return;
    }
    qsizetype newline = -1;
    while ((newline = _output.indexOf('\n')) >= 0)
    {
        const QByteArray line = _output.left(newline);
        _output.remove(0, newline + 1);
        QJsonParseError error;
        const QJsonDocument document = QJsonDocument::fromJson(line, &error);
        if (error.error != QJsonParseError::NoError || !document.isObject())
        {
            continue;
        }
        const QJsonObject response = document.object();
        if (response.value(QStringLiteral("fatal")).toBool())
        {
            fail(response.value(QStringLiteral("error")).toString());
            continue;
        }
        if (!_busy || response.value(QStringLiteral("id")).toDouble(-1) != double(_requestId))
        {
            continue;
        }
        _timeout.stop();
        if (response.contains(QStringLiteral("error")))
        {
            fail(response.value(QStringLiteral("error")).toString());
        }
        else
        {
            adoptRoute(response);
        }
    }
}

void NavigationController::fail(const QString &message)
{
    _busy = false;
    _timeout.stop();
    _status = message;
    emit changed();
}

void NavigationController::adoptRoute(const QJsonObject &response)
{
    const QJsonArray coordinates = response.value(QStringLiteral("coordinates")).toArray();
    _distance = response.value(QStringLiteral("distance")).toDouble();
    _duration = response.value(QStringLiteral("duration")).toDouble();
    if (coordinates.size() < 2 || coordinates.size() > 100000 || !std::isfinite(_distance)
        || !std::isfinite(_duration) || _distance <= 0 || _duration <= 0)
    {
        fail(tr("离线引擎返回了无效路线"));
        return;
    }
    for (const QJsonValue &value : coordinates)
    {
        const QJsonArray point = value.toArray();
        const QGeoCoordinate coordinate(point.size() >= 2 ? point[1].toDouble(1000) : 1000,
                                        point.size() >= 2 ? point[0].toDouble(1000) : 1000);
        if (!coordinate.isValid())
        {
            _route.clear();
            _lengths.clear();
            fail(tr("路线中存在无效坐标"));
            return;
        }
        const double segment = _route.isEmpty() ? 0 : _route.last().distanceTo(coordinate);
        if (!_route.isEmpty() && segment < 0.02)
        {
            continue;
        }
        _lengths.append((_lengths.isEmpty() ? 0 : _lengths.last()) + segment);
        _route.append(coordinate);
    }
    if (!hasRoute() || _lengths.last() <= 0)
    {
        _route.clear();
        _lengths.clear();
        fail(tr("未找到有效的行进路线"));
        return;
    }
    _busy = false;
    _progress = 0;
    double south = 90;
    double north = -90;
    double west = 180;
    double east = -180;
    for (const QGeoCoordinate &coordinate : _route)
    {
        south = qMin(south, coordinate.latitude());
        north = qMax(north, coordinate.latitude());
        west = qMin(west, coordinate.longitude());
        east = qMax(east, coordinate.longitude());
    }
    _routeCenter = QGeoCoordinate((south + north) * 0.5, (west + east) * 0.5);
    _routeSpan = QGeoCoordinate(south, west).distanceTo(QGeoCoordinate(north, east));
    _heading = float(_route[0].azimuthTo(_route[1]));
    _status = tr("%1路线已就绪，点击“出发”播放行进动画").arg(response.value(QStringLiteral("city")).toString());
    rebuildGeometry();
    emit routeReady();
}

void NavigationController::rebuildGeometry()
{
    QVector<TerrainScene::Vertex> vertices;
    if (_map && _map->terrainReady() && hasRoute())
    {
        QVector<QVector3D> points;
        points.reserve(_route.size());
        for (const QGeoCoordinate &coordinate : _route)
        {
            points.append(_map->scenePosition(coordinate, 0.35));
        }
        // 使用贴地三角带而非每段一个 QML 对象；转弯处共享斜接边，限制尖角长度。
        QVector<QVector3D> offsets;
        offsets.reserve(points.size());
        for (qsizetype index = 0; index < points.size(); ++index)
        {
            const QVector3D before = (points[index] - points[qMax(qsizetype(0), index - 1)]).normalized();
            const QVector3D after = (points[qMin(points.size() - 1, index + 1)] - points[index]).normalized();
            QVector3D tangent = (before + after).normalized();
            if (tangent.lengthSquared() < 0.01f)
            {
                tangent = after.lengthSquared() > 0 ? after : before;
            }
            QVector3D normal(-tangent.z(), 0, tangent.x());
            normal.normalize();
            const QVector3D reference(-after.z(), 0, after.x());
            const float denominator = std::abs(QVector3D::dotProduct(normal, reference));
            const float halfWidth = _mode == QStringLiteral("auto") ? 2.4f : 1.2f;
            offsets.append(normal * qMin(halfWidth * 2, halfWidth / qMax(0.5f, denominator)));
        }
        vertices.reserve((points.size() - 1) * 6);
        auto add = [&vertices](const QVector3D &point) {
            TerrainScene::Vertex vertex;
            vertex.x = point.x();
            vertex.y = point.y();
            vertex.z = point.z();
            vertex.r = 0.10f;
            vertex.g = 0.48f;
            vertex.b = 1.0f;
            vertices.append(vertex);
        };
        for (qsizetype index = 1; index < points.size(); ++index)
        {
            const QVector3D a = points[index - 1] + offsets[index - 1];
            const QVector3D b = points[index - 1] - offsets[index - 1];
            const QVector3D c = points[index] + offsets[index];
            const QVector3D d = points[index] - offsets[index];
            add(a);
            add(b);
            add(c);
            add(c);
            add(b);
            add(d);
        }
    }
    _geometry->setVertices(vertices);
    // 原点重定位只换算位置，不能把已平滑的行进朝向突然重置为路段朝向。
    updatePose(0);
    emit changed();
}

void NavigationController::updatePose(float headingBlend)
{
    if (!hasRoute())
    {
        emit poseChanged();
        return;
    }
    const double length = _lengths.last() * _progress;
    const auto next = std::upper_bound(_lengths.cbegin(), _lengths.cend(), length);
    const qsizetype index = qBound(qsizetype(1), qsizetype(next - _lengths.cbegin()), _route.size() - 1);
    const double segment = _lengths[index] - _lengths[index - 1];
    const double fraction = qBound(0.0, (length - _lengths[index - 1]) / segment, 1.0);
    const QGeoCoordinate &from = _route[index - 1];
    const QGeoCoordinate &to = _route[index];
    // 短路段按米制累计长度定位，倍速与刷新率变化均不会跳过路线终点。
    _coordinate = QGeoCoordinate(from.latitude() + (to.latitude() - from.latitude()) * fraction,
                                from.longitude() + (to.longitude() - from.longitude()) * fraction);
    const float targetHeading = float(from.azimuthTo(to));
    _heading += std::remainder(targetHeading - _heading, 360.0f) * headingBlend;
    emit poseChanged();
}

void NavigationController::advance()
{
    if (!_running)
    {
        return;
    }
    if (!hasRoute() || _duration <= 0)
    {
        stop();
        return;
    }
    // 由渲染帧推进，使用高精度实际时间；转向平滑按时间衰减，不随刷新率改变。
    const double seconds = double(_clock.nsecsElapsed()) / 1000000000.0;
    _clock.restart();
    _progress = qMin(1.0, _progress + seconds * _speed / _duration);
    updatePose(float(1 - std::exp(-seconds / 0.08)));
    if (_progress >= 1)
    {
        _running = false;
        _status = tr("已到达终点，可再次出发");
        emit changed();
    }
}

void NavigationController::advanceFrame()
{
    advance();
}

void NavigationController::depart()
{
    if (!hasRoute() || _busy || running())
    {
        return;
    }
    if (_progress >= 1)
    {
        _progress = 0;
        _heading = float(_route[0].azimuthTo(_route[1]));
    }
    updatePose();
    _clock.start();
    _running = true;
    _status = tr("正在播放行进动画");
    emit changed();
}

void NavigationController::pause()
{
    if (!running())
    {
        return;
    }
    advance();
    _running = false;
    if (_progress < 1)
    {
        _status = tr("已暂停，可继续出发");
    }
    emit changed();
}

void NavigationController::stop()
{
    _running = false;
    _progress = 0;
    if (hasRoute())
    {
        _heading = float(_route[0].azimuthTo(_route[1]));
    }
    updatePose();
    _status = tr("已回到路线起点");
    emit changed();
}

void NavigationController::clear()
{
    invalidate();
    _start = QGeoCoordinate();
    _end = QGeoCoordinate();
    _startName.clear();
    _endName.clear();
    _status = tr("请在南京或阿克苏地图设置起点和终点");
    emit changed();
}
