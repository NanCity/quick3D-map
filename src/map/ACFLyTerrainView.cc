#include "ACFLyTerrainView.h"
#include "ACFLyTerrainImagery.h"
#include <QDebug>
#include <QMatrix4x4>
#include <QMap>
#include <QQuickWindow>
#include <QSettings>
#include <QtMath>
#include <array>
#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
constexpr float FollowFieldOfView = 75;
constexpr float DefaultFollowDistance = 12;
constexpr float MaximumFollowDistance = 16000;
constexpr float MotionTimeConstant = 0.08f;
constexpr float MotionPositionTolerance = 0.01f;
constexpr float MotionHeadingTolerance = 0.05f;
constexpr float MotionJumpDistance = 100;

float boundedFollowDistance(float distance, float aspect)
{
    const float halfViewTangent = std::tan(qDegreesToRadians(FollowFieldOfView * 0.5f));
    // 最近距离也留出完整机模的横向空间，窄屏下不让相机进入机身。
    const float minimum = qMax(3.0f, 1.0f + 1.4f / (halfViewTangent * qMax(0.25f, aspect)));
    return qBound(minimum, distance, MaximumFollowDistance);
}

QMatrix4x4 vehicleAttitudeMatrix(float heading, float pitch, float roll)
{
    // 局部坐标为东 +X、上 +Y、南 +Z；机头朝 -Z，正航向转向东，正俯仰抬头。
    QMatrix4x4 attitude;
    attitude.rotate(-heading, 0, 1, 0);
    attitude.rotate(pitch, 1, 0, 0);
    attitude.rotate(-roll, 0, 0, 1);
    return attitude;
}

struct FollowView
{
    QVector3D eye;
    QVector3D forward;
    QVector3D up;
};

FollowView followView(const QVector3D &target, float heading, float azimuth, float elevation, float distance,
                      bool keepTargetInView = false)
{
    const float height = qMax(0.9f, distance * 0.35f);
    const QMatrix4x4 cameraHeading = vehicleAttitudeMatrix(heading, 0, 0);
    if (keepTargetInView)
    {
        // 跟随时绕飞机移动相机并始终看向机身，不能只转视线而把飞机留在镜头外。
        QMatrix4x4 orbit = cameraHeading;
        orbit.rotate(-azimuth, 0, 1, 0);
        const float baseElevation = qRadiansToDegrees(std::atan2(height, distance));
        const float orbitElevation = qDegreesToRadians(qBound(5.0f, baseElevation - elevation, 85.0f));
        const float radius = std::hypot(distance, height);
        FollowView view;
        view.eye = target + orbit.mapVector(QVector3D(0, radius * std::sin(orbitElevation),
                                                     radius * std::cos(orbitElevation)));
        view.forward = (target - view.eye).normalized();
        view.up = orbit.mapVector(QVector3D(0, std::cos(orbitElevation), -std::sin(orbitElevation))).normalized();
        return view;
    }
    QMatrix4x4 gaze = cameraHeading;
    gaze.rotate(-azimuth, 0, 1, 0);
    const float pitch = qRadiansToDegrees(std::atan2(height, distance * 1.25f));
    gaze.rotate(elevation - pitch, 1, 0, 0);
    FollowView view;
    view.eye = target + cameraHeading.mapVector(QVector3D(0, height, distance));
    view.forward = gaze.mapVector(QVector3D(0, 0, -1)).normalized();
    view.up = gaze.mapVector(QVector3D(0, 1, 0)).normalized();
    return view;
}

}

ACFLyTerrainView::ACFLyTerrainView(QQuickItem *parent) : QQuickItem(parent)
{
    _terrainGeometry = new TerrainQuick3DGeometry(this);
    _sceneChunkModel = new TerrainSceneChunkModel(this);
    _aircraftGeometry = new TerrainQuick3DGeometry(this);
    _trackGeometry = new TerrainQuick3DGeometry(this);
    _imageryTexture = new TerrainQuick3DTexture(this);
    _aircraftVertices = ACFLyTerrainScene::aircraft();
    // 机身与四个旋翼只上传一次；动画仅改变旋翼节点，不重建整机顶点。
    QVector<Vertex> body;
    std::array<QVector<Vertex>, 4> rotors;
    std::array<QVector3D, 4> pivots;
    for (const Vertex &source : _aircraftVertices)
    {
        if (source.rotorIndex >= 0 && source.rotorIndex < int(rotors.size()))
        {
            const std::size_t index = std::size_t(source.rotorIndex);
            Vertex vertex = source;
            pivots[index] = QVector3D(source.rotorPivotX, 0, source.rotorPivotZ);
            vertex.x -= source.rotorPivotX;
            vertex.z -= source.rotorPivotZ;
            rotors[index].append(vertex);
        }
        else
        {
            body.append(source);
        }
    }
    _aircraftGeometry->setVertices(body);
    for (std::size_t index = 0; index < rotors.size(); ++index)
    {
        auto *geometry = new TerrainQuick3DGeometry(this);
        geometry->setVertices(rotors[index]);
        QVariantMap rotor;
        rotor.insert(QStringLiteral("geometry"), QVariant::fromValue(static_cast<QQuick3DGeometry *>(geometry)));
        rotor.insert(QStringLiteral("position"), QVariant::fromValue(pivots[index]));
        rotor.insert(QStringLiteral("direction"), index % 2 == 0 ? 1 : -1);
        _aircraftRotors.append(rotor);
    }
    _propellerClock.start();
    _presentationTimer.setSingleShot(true);
    _presentationTimer.setTimerType(Qt::PreciseTimer);
    connect(&_presentationTimer, &QTimer::timeout, this, &ACFLyTerrainView::synchronizePresentation);
    connect(this, &QQuickItem::widthChanged, this, &ACFLyTerrainView::schedulePresentation);
    connect(this, &QQuickItem::heightChanged, this, &ACFLyTerrainView::schedulePresentation);
    const QSettings settings;
    bool spanValid = false;
    const double savedSpan = settings.value(QStringLiteral("Map3D/spanMeters"), 8000).toDouble(&spanValid);
    if (spanValid && std::isfinite(savedSpan))
    {
        // 与地形、地物和影像共用现有 20 km 上限，恢复范围时不增加网格采样数量。
        _spanMeters = qBound(500.0, savedSpan, 20000.0);
    }
    const int size = settings.value(QStringLiteral("Map3D/gridSize"), 33).toInt();
    _gridSize = size == 65 || size == 129 ? size : 33;
    _renderQuality = qBound(0, settings.value(QStringLiteral("Map3D/renderQuality"), 0).toInt(), 2);
    _imageryQuality = qBound(0, settings.value(QStringLiteral("Map3D/imageryQuality"), 0).toInt(), 2);
    _detailedImagery = settings.value(QStringLiteral("Map3D/detailedImagery"), false).toBool();
    _fullSceneCoverage = settings.value(QStringLiteral("Map3D/fullSceneCoverage"), false).toBool();
    _reloadTimer.setSingleShot(true);
    _reloadTimer.setInterval(350);
    _imageryReloadTimer.setSingleShot(true);
    _imageryReloadTimer.setInterval(700);
    connect(&_imageryReloadTimer, &QTimer::timeout, this, [this]() {
        if (!_imageryEnabled || !_detailedImagery || !_processingEnabled || !_terrainReady || _imageryLoading)
        {
            return;
        }
        const double span = qMin(_meshSpanMeters, qMax(250.0, static_cast<double>(_followDistance) * 2.5));
        if (!_detailCenter.isValid() || _detailSpan <= 0 || span < _detailSpan * 0.65
            || span > _detailSpan * 1.6 || _center.distanceTo(_detailCenter) > _detailSpan * 0.2)
        {
            requestImagery();
        }
    });
    connect(this, &ACFLyTerrainView::cameraChanged, &_imageryReloadTimer, qOverload<>(&QTimer::start));
    connect(this, &ACFLyTerrainView::centerChanged, &_imageryReloadTimer, qOverload<>(&QTimer::start));
    connect(&_reloadTimer, &QTimer::timeout, this, &ACFLyTerrainView::requestTerrain);
    connect(this, &ACFLyTerrainView::cameraChanged, this, &ACFLyTerrainView::schedulePresentation);
    connect(this, &ACFLyTerrainView::centerChanged, this, &ACFLyTerrainView::schedulePresentation);
    const auto fitCameraDistance = [this]() {
        setFollowDistance(_followDistance);
    };
    connect(this, &QQuickItem::widthChanged, this, fitCameraDistance);
    connect(this, &QQuickItem::heightChanged, this, fitCameraDistance);
    connect(this, &ACFLyTerrainView::sceneLayersChanged, this, &ACFLyTerrainView::schedulePresentation);
    connect(this, &ACFLyTerrainView::vehicleAppearanceChanged, this, &ACFLyTerrainView::schedulePresentation);
    connect(this, &ACFLyTerrainView::vehicleArmedChanged, this, &ACFLyTerrainView::schedulePresentation);
    connect(this, &ACFLyTerrainView::vehiclePositionAvailableChanged, this, [this]() {
        if (!_vehiclePositionAvailable)
        {
            _heightReferenceTimer.stop();
        }
        else if (_vehicleGrounded)
        {
            _heightReferenceTimer.start(0);
        }
        emit vehicleHeightStatusChanged();
        schedulePresentation();
    });
    _heightReferenceTimer.setSingleShot(true);
    connect(&_heightReferenceTimer, &QTimer::timeout, this, &ACFLyTerrainView::updateHeightReference);
    connect(this, &ACFLyTerrainView::vehicleHeightInputsChanged, this, [this]() {
        // 延后一轮再读取定位、相对高度和停机状态，避免同一遥测包的绑定先后顺序影响参考值。
        if (_vehicleGrounded)
        {
            _heightReferenceTimer.start(0);
        }
        emit vehicleHeightStatusChanged();
        schedulePresentation();
    });
    _sceneSourceUrl = QSettings().value(QStringLiteral("FlightMap3D/sceneSourceUrl"),
                                      QStringLiteral("https://overpass-api.de/api/interpreter")).toUrl();
    _sceneQuery = new ACFLyTerrainScene(this);
    connect(_sceneQuery, &ACFLyTerrainScene::statusChanged, this, [this](const QString &message) {
        _sceneStatus = message;
        emit sceneStatusChanged();
    });
    connect(_sceneQuery, &ACFLyTerrainScene::updated, this,
            [this](const ACFLyTerrainScene::Mesh &mesh, const QString &message) {
        adoptSceneMesh(mesh, message, false);
    });
    connect(_sceneQuery, &ACFLyTerrainScene::completed, this,
            [this](const ACFLyTerrainScene::Mesh &mesh, const QString &message) {
        adoptSceneMesh(mesh, message, true);
    });
    connect(this, &QQuickItem::windowChanged, this, [this](QQuickWindow *window) {
        if (window && QQuickWindow::sceneGraphBackend() == QStringLiteral("software"))
        {
            reportRenderError();
        }
    });
    synchronizePresentation();
}

ACFLyTerrainView::~ACFLyTerrainView()
{
    _presentationTimer.stop();
    cancelScene();
    cancelImagery();
    cancelTerrainReload();
}

QQuick3DGeometry *ACFLyTerrainView::terrainGeometry() const
{
    return _terrainGeometry;
}

QQuick3DGeometry *ACFLyTerrainView::aircraftGeometry() const
{
    return _aircraftGeometry;
}

QVariantList ACFLyTerrainView::aircraftRotors() const
{
    return _aircraftRotors;
}

QQuick3DGeometry *ACFLyTerrainView::trackGeometry() const
{
    return _trackGeometry;
}

QQuick3DTextureData *ACFLyTerrainView::imageryTexture() const
{
    return _imageryTexture;
}

QVariantList ACFLyTerrainView::sceneChunks() const
{
    return _sceneChunks;
}

QAbstractItemModel *ACFLyTerrainView::sceneChunkModel() const
{
    return _sceneChunkModel;
}

QVariantMap ACFLyTerrainView::renderState() const
{
    return _renderState;
}

void ACFLyTerrainView::schedulePresentation()
{
    // 界面线程合并同一轮属性更新；静止场景不启用常驻刷新，也不等待仿真线程。
    if (_processingEnabled && !_presentationTimer.isActive())
    {
        _presentationTimer.start(0);
    }
}

void ACFLyTerrainView::rebuildSceneChunks()
{
    QHash<QString, TerrainQuick3DGeometry *> geometries;
    QVariantList chunks;
    constexpr float ChunkSize = 1000;
    int created = 0;
    int reused = 0;
    if (!_scene.tiles.isEmpty())
    {
        for (const auto &tile : _scene.tiles)
        {
            const QVector3D offset = localPosition(tile.center, 0);
            // 经度米制尺度随纬度变化；只缩放模型，不重写或重新上传已缓存的顶点。
            const QVector3D scale(std::cos(qDegreesToRadians(_meshCenter.latitude()))
                / std::cos(qDegreesToRadians(tile.center.latitude())), 1, 1);
            for (int layer = 0; layer < ACFLyTerrainScene::LayerCount; ++layer)
            {
                const auto &vertices = tile.mesh->layers[layer];
                if (vertices.isEmpty())
                {
                    continue;
                }
                const QString key = tile.key + QLatin1Char('/') + QString::number(layer);
                auto *geometry = _chunkGeometries.value(key, nullptr);
                if (!geometry)
                {
                    geometry = new TerrainQuick3DGeometry(this);
                    geometry->setVertices(vertices, layer == ACFLyTerrainScene::Waterways);
                    ++created;
                }
                else
                {
                    ++reused;
                }
                geometries.insert(key, geometry);
                QVariantMap chunk;
                chunk.insert(QStringLiteral("key"), key);
                chunk.insert(QStringLiteral("layer"), layer);
                chunk.insert(QStringLiteral("geometry"), QVariant::fromValue(static_cast<QQuick3DGeometry *>(geometry)));
                chunk.insert(QStringLiteral("position"), QVariant::fromValue(offset));
                chunk.insert(QStringLiteral("scale"), QVariant::fromValue(scale));
                chunks.append(chunk);
            }
        }
    }
    else
    {
        for (int layer = 0; layer < ACFLyTerrainScene::LayerCount; ++layer)
        {
            QMap<quint64, QVector<Vertex>> groups;
            const auto &vertices = _scene.layers[layer];
            const bool lines = layer == ACFLyTerrainScene::Waterways;
            const qsizetype primitiveSize = lines ? 2 : 3;
            for (qsizetype index = 0; index + primitiveSize <= vertices.size(); index += primitiveSize)
            {
                float centerX = 0;
                float centerZ = 0;
                for (qsizetype corner = 0; corner < primitiveSize; ++corner)
                {
                    centerX += vertices[index + corner].x;
                    centerZ += vertices[index + corner].z;
                }
                const int x = int(std::floor(centerX / (primitiveSize * ChunkSize)));
                const int z = int(std::floor(centerZ / (primitiveSize * ChunkSize)));
                const quint64 key = (quint64(quint32(x)) << 32) | quint32(z);
                auto &group = groups[key];
                for (qsizetype corner = 0; corner < primitiveSize; ++corner)
                {
                    group.append(vertices[index + corner]);
                }
            }
            for (auto iterator = groups.cbegin(); iterator != groups.cend(); ++iterator)
            {
                const QString key = QString::number(layer) + QLatin1Char('/') + QString::number(iterator.key());
                auto *geometry = _chunkGeometries.value(key, nullptr);
                if (!geometry)
                {
                    geometry = new TerrainQuick3DGeometry(this);
                    ++created;
                }
                else
                {
                    ++reused;
                }
                // 相同分块通过内容指纹复用 GPU 网格；实际包围盒允许 Quick 3D 独立裁剪。
                geometry->setVertices(iterator.value(), lines);
                geometries.insert(key, geometry);
                QVariantMap chunk;
                chunk.insert(QStringLiteral("key"), key);
                chunk.insert(QStringLiteral("layer"), layer);
                chunk.insert(QStringLiteral("geometry"), QVariant::fromValue(static_cast<QQuick3DGeometry *>(geometry)));
                chunk.insert(QStringLiteral("position"), QVariant::fromValue(QVector3D()));
                chunk.insert(QStringLiteral("scale"), QVariant::fromValue(QVector3D(1, 1, 1)));
                chunks.append(chunk);
            }
        }
    }
    // 按实际包围盒判定远景，避免大分块中心很远却错误简化相机附近的建筑。
    for (QVariant &value : chunks)
    {
        QVariantMap chunk = value.toMap();
        const auto *geometry = geometries.value(chunk.value(QStringLiteral("key")).toString());
        const QVector3D scale = chunk.value(QStringLiteral("scale")).value<QVector3D>();
        const QVector3D offset = chunk.value(QStringLiteral("position")).value<QVector3D>();
        const QVector3D lower = geometry->boundsMin() * scale;
        const QVector3D upper = geometry->boundsMax() * scale;
        chunk.insert(QStringLiteral("center"), QVariant::fromValue(offset + (lower + upper) * 0.5f));
        chunk.insert(QStringLiteral("radius"), (upper - lower).length() * 0.5f);
        value = chunk;
    }
    const auto previous = _chunkGeometries;
    _chunkGeometries = geometries;
    _sceneChunkModel->synchronize(chunks);
    if (_sceneChunks != chunks)
    {
        _sceneChunks = chunks;
        emit sceneChunksChanged();
    }
    for (auto iterator = previous.cbegin(); iterator != previous.cend(); ++iterator)
    {
        if (!geometries.contains(iterator.key()))
        {
            // Repeater3D 释放委托可晚一轮，先清空 GPU 数据，避免退役水域分块继续留在画面中。
            iterator.value()->setVertices(QVector<Vertex>());
            iterator.value()->deleteLater();
        }
    }
    qDebug() << "[TerrainQuick3D] scene chunks:" << chunks.size() << "created:" << created << "reused:" << reused;
}

void ACFLyTerrainView::rebuildTrackGeometry()
{
    QVector<Vertex> vertices;
    for (const QVariant &segment : _flightPath)
    {
        Vertex previous;
        bool hasPrevious = false;
        for (const QVariant &value : segment.toList())
        {
            const QGeoCoordinate coordinate = value.value<QGeoCoordinate>();
            const double ground = groundAltitudeAt(coordinate);
            if (!std::isfinite(ground) || !std::isfinite(coordinate.altitude()))
            {
                hasPrevious = false;
                continue;
            }
            // 航迹沿记录高度绘制，只在贴地时留出间隙，不能整体高于飞机半米。
            const QVector3D point = localPosition(coordinate,
                qMax(ground + ACFLyTerrainScene::VehicleGroundClearance, coordinate.altitude()));
            Vertex vertex;
            vertex.x = point.x();
            vertex.y = point.y();
            vertex.z = point.z();
            vertex.r = 1;
            vertex.g = 0.45f;
            vertex.b = 0.05f;
            if (hasPrevious)
            {
                vertices.append(previous);
                vertices.append(vertex);
            }
            previous = vertex;
            hasPrevious = true;
        }
    }
    _trackGeometry->setVertices(vertices, true);
}

bool ACFLyTerrainView::updateVehicleMotion(bool showAircraft, const QVector3D &position, float heading)
{
    const qint64 elapsed = _motionClock.isValid() ? _motionClock.nsecsElapsed() : 0;
    _motionClock.start();
    const QVector3D delta = position - _displayVehiclePosition;
    // 回放位置已按时间轴插值，二次平滑会让机模在升降和拖动时偏离同一时刻的航迹。
    if (_replayActive || !showAircraft || !_motionReady || elapsed > 2000000000LL
        || delta.lengthSquared() > MotionJumpDistance * MotionJumpDistance)
    {
        _displayVehiclePosition = position;
        _displayHeading = heading;
        _motionReady = showAircraft;
        _motionPending = false;
        return false;
    }
    // 保留原有显示平滑和航向最短转角，只更新绘制值，不回写动力学或遥测。
    const float seconds = qMin(float(elapsed / 1000000000.0), _motionPending ? 0.05f : 1.0f / 60.0f);
    const float blend = 1.0f - std::exp(-seconds / MotionTimeConstant);
    const QVector3D previous = _displayVehiclePosition;
    _displayVehiclePosition += delta * blend;
    if (blend > 0 && previous == _displayVehiclePosition)
    {
        _displayVehiclePosition = position;
    }
    _displayHeading = std::remainder(_displayHeading + std::remainder(heading - _displayHeading, 360.0f) * blend, 360.0f);
    const bool positionPending = (position - _displayVehiclePosition).lengthSquared()
        > MotionPositionTolerance * MotionPositionTolerance;
    const bool headingPending = std::abs(std::remainder(heading - _displayHeading, 360.0f)) > MotionHeadingTolerance;
    if (!positionPending)
    {
        _displayVehiclePosition = position;
    }
    if (!headingPending)
    {
        _displayHeading = heading;
    }
    _motionPending = positionPending || headingPending;
    return _motionPending;
}

void ACFLyTerrainView::synchronizePresentation()
{
    const bool meshChanged = _presentedMeshRevision != _meshRevision;
    if (meshChanged)
    {
        _terrainGeometry->setVertices(_terrainVertices);
        _presentedMeshRevision = _meshRevision;
        _motionReady = false;
    }
    const bool sceneChanged = _presentedSceneRevision != _sceneRevision;
    if (sceneChanged || (meshChanged && !_scene.tiles.isEmpty()))
    {
        rebuildSceneChunks();
        _presentedSceneRevision = _sceneRevision;
    }
    // 地物补块不会改变零高程地面和航迹，避免每批建筑到达都重建整条轨迹。
    if (meshChanged || _presentedTrackRevision != _flightPathRevision)
    {
        rebuildTrackGeometry();
        _presentedTrackRevision = _flightPathRevision;
    }
    if (_presentedImageRevision != _imageryRevision)
    {
        _imageryTexture->setImage(_imageryImage);
        _presentedImageRevision = _imageryRevision;
    }
    if (_presentedMotionResetRevision != _motionResetRevision)
    {
        _motionReady = false;
        _presentedMotionResetRevision = _motionResetRevision;
    }
    const bool showAircraft = _processingEnabled && _terrainReady && _vehiclePositionAvailable && _focusCoordinate.isValid();
    const float heading = std::isfinite(_vehicleHeading) ? std::remainder(_vehicleHeading, 360.0f) : 0;
    const bool motionPending = updateVehicleMotion(showAircraft, displayVehiclePosition(), heading);
    const SimulationTerrain surface = terrainSurface();
    if (showAircraft)
    {
        const double ground = surface.altitudeAtLocal(_displayVehiclePosition.x(), _displayVehiclePosition.z());
        if (std::isfinite(ground))
        {
            // 平滑后的水平位置可能经过坡面，必须在相机和机模使用前再次限制显示高度。
            _displayVehiclePosition.setY(qMax(_displayVehiclePosition.y(), float(ground - _baseAltitude)));
        }
    }
    const bool following = _followVehicle && showAircraft;
    const QVector3D target = following ? _displayVehiclePosition : displayViewCenter();
    const float aspect = width() > 0 && height() > 0 ? float(width() / height()) : 1;
    const float azimuth = std::isfinite(_azimuth) ? std::remainder(_azimuth, 360.0f) : 0;
    const float elevation = std::isfinite(_elevation) ? qBound(-85.0f, _elevation, 85.0f) : 0;
    const FollowView view = followView(target, following ? _displayHeading : 0, azimuth, elevation,
                                       boundedFollowDistance(_followDistance, aspect), following);
    const float reach = (view.eye - target).length();
    const float verticalExtent = float(qMax(std::abs(_minimumAltitude - _baseAltitude), std::abs(_maximumAltitude - _baseAltitude)));
    const float farPlane = qMax(2000.0f, reach + float(_terrainReady ? _meshSpanMeters : _spanMeters) * 2
                               + std::abs(target.y()) + verticalExtent + 1500);
    QMatrix4x4 camera;
    camera.lookAt(view.eye, view.eye + view.forward, view.up);
    const QQuaternion cameraRotation = QQuaternion::fromRotationMatrix(camera.inverted().toGenericMatrix<3, 3>());
    const QMatrix4x4 attitude = vehicleAttitudeMatrix(_displayHeading,
        std::isfinite(_vehiclePitch) ? qBound(-90.0f, _vehiclePitch, 90.0f) : 0,
        std::isfinite(_vehicleRoll) ? qBound(-180.0f, _vehicleRoll, 180.0f) : 0);
    const float minimumPixels = std::isfinite(_vehicleMinimumPixelSize) ? qBound(0.0f, _vehicleMinimumPixelSize, 256.0f) : 0;
    const float metersPerPixel = 2 * (view.eye - _displayVehiclePosition).length()
        * std::tan(qDegreesToRadians(FollowFieldOfView * 0.5f)) / qMax(1.0f, float(height()));
    const float scale = qMax(1.0f, minimumPixels * metersPerPixel / 2.28f);
    float lift = 0;
    if (showAircraft)
    {
        QMatrix4x4 aircraft;
        aircraft.translate(_displayVehiclePosition);
        aircraft *= attitude;
        aircraft.scale(scale);
        for (const Vertex &vertex : _aircraftVertices)
        {
            const QVector3D point = aircraft.map(QVector3D(vertex.x, vertex.y, vertex.z));
            if (_replayActive)
            {
                // 按当前姿态和远景缩放后的最低顶点抬升机模，让航迹贴近底部；只调整绘制。
                lift = qMax(lift, _displayVehiclePosition.y() - point.y());
            }
            const double ground = surface.altitudeAtLocal(point.x(), point.z());
            if (std::isfinite(ground))
            {
                lift = qMax(lift, float(ground - _baseAltitude + ACFLyTerrainScene::VehicleGroundClearance) - point.y());
            }
        }
    }
    const bool propellersSpinning = showAircraft && _vehicleArmed;
    float propellerAngle = 0;
    if (propellersSpinning)
    {
        constexpr double PropellerDegreesPerSecond = 18000.0;
        propellerAngle = float(std::fmod(_propellerClock.elapsed() * PropellerDegreesPerSecond / 1000.0, 360.0));
    }
    QVariantMap state;
    state.insert(QStringLiteral("cameraPosition"), QVariant::fromValue(view.eye));
    state.insert(QStringLiteral("viewCenterPosition"), QVariant::fromValue(target));
    state.insert(QStringLiteral("cameraReach"), reach);
    state.insert(QStringLiteral("cameraRotation"), QVariant::fromValue(cameraRotation));
    // 远景同步扩大近裁面，减少贴地水域与 DEM 的深度量化冲突，近距离仍保留机模。
    state.insert(QStringLiteral("clipNear"), qMax(0.1f, reach / 100));
    state.insert(QStringLiteral("clipFar"), farPlane);
    state.insert(QStringLiteral("fieldOfView"), FollowFieldOfView);
    state.insert(QStringLiteral("aircraftVisible"), showAircraft);
    state.insert(QStringLiteral("trackVisible"), !_trackGeometry->vertexData().isEmpty());
    state.insert(QStringLiteral("aircraftPosition"), QVariant::fromValue(_displayVehiclePosition + QVector3D(0, lift, 0)));
    state.insert(QStringLiteral("aircraftRotation"), QVariant::fromValue(QQuaternion::fromRotationMatrix(attitude.toGenericMatrix<3, 3>())));
    state.insert(QStringLiteral("aircraftScale"), QVariant::fromValue(QVector3D(scale, scale, scale)));
    state.insert(QStringLiteral("propellerAngle"), propellerAngle);
    state.insert(QStringLiteral("imageryTransform"), QVariant::fromValue(imageryTransform()));
    state.insert(QStringLiteral("imageryAvailable"), _imageryEnabled && imageryReady());
    if (_renderState != state)
    {
        _renderState = state;
        emit renderStateChanged();
    }
    if (_processingEnabled && (motionPending || propellersSpinning))
    {
        _presentationTimer.start(16);
    }
}

QGeoCoordinate ACFLyTerrainView::center() const
{
    return _center;
}
void ACFLyTerrainView::setCenter(const QGeoCoordinate &center)
{
    const QGeoCoordinate horizontalCenter(center.latitude(), center.longitude());
    if (_center == horizontalCenter)
    {
        return;
    }
    const bool positionJumped = _center.isValid() && horizontalCenter.isValid()
        && _center.distanceTo(horizontalCenter) > qMax(1000.0, _spanMeters);
    _center = horizontalCenter;
    emit centerChanged();
    if (positionJumped && _processingEnabled)
    {
        // 切换飞机或定位大幅跳变时，立即改查新区域；普通连续移动不取消在途查询。
        reload();
    }
    else
    {
        ensureTerrainCoverage();
    }
}
QGeoCoordinate ACFLyTerrainView::focusCoordinate() const
{
    return _focusCoordinate;
}
QVariantList ACFLyTerrainView::flightPath() const
{
    return _flightPath;
}
void ACFLyTerrainView::setFlightPath(const QVariantList &segments)
{
    if (_flightPath == segments)
    {
        return;
    }
    _flightPath = segments;
    ++_flightPathRevision;
    emit flightPathChanged();
    schedulePresentation();
}
void ACFLyTerrainView::setFocusCoordinate(const QGeoCoordinate &coordinate)
{
    // 定位丢失时保留最后的相机目标；海拔变化只更新相机，不重新查询整片高程。
    if (!coordinate.isValid() || _focusCoordinate == coordinate)
    {
        return;
    }
    _focusCoordinate = coordinate;
    if (_vehicleGrounded)
    {
        _heightReferenceTimer.start(0);
    }
    emit focusCoordinateChanged();
    emit vehicleHeightStatusChanged();
    schedulePresentation();
}
bool ACFLyTerrainView::processingEnabled() const
{
    return _processingEnabled;
}
void ACFLyTerrainView::setProcessingEnabled(bool enabled)
{
    if (_processingEnabled == enabled)
    {
        return;
    }
    _processingEnabled = enabled;
    ++_motionResetRevision;
    emit processingEnabledChanged();
    if (enabled)
    {
        // 2D/3D 往返保留同一区域的平面、影像和地物，避免重复读盘与重建网格。
        const bool reusable = _terrainReady && !_terrainReloadPending && _errorText.isEmpty() && _center.isValid()
            && _meshCenter.distanceTo(_center) <= _meshSpanMeters * 0.25
            && qFuzzyCompare(_meshSpanMeters, _spanMeters) && _meshGridSize == _gridSize;
        if (reusable)
        {
            if (_imageryEnabled && (_imageryReloadPending || !imageryReady()))
            {
                requestImagery();
            }
            if (_sceneEnabled && (!_scene.valid || _sceneReloadPending))
            {
                requestScene(false, false, true);
            }
            qDebug() << "[TerrainPerformance] reused scene on resume; center:" << _meshCenter;
            schedulePresentation();
        }
        else
        {
            reload();
        }
    }
    else
    {
        _presentationTimer.stop();
        _motionReady = false;
        _imageryReloadTimer.stop();
        _heightReferenceTimer.stop();
        cancelTerrainReload();
        cancelImagery();
        cancelScene();
        _loading = false;
        emit imageryStatusChanged();
        emit sceneStatusChanged();
        emit statusChanged();
    }
}
double ACFLyTerrainView::spanMeters() const
{
    return _spanMeters;
}
void ACFLyTerrainView::setSpanMeters(double span)
{
    if (!std::isfinite(span))
    {
        return;
    }
    span = qBound(500.0, span, 20000.0);
    if (qFuzzyCompare(_spanMeters, span))
    {
        return;
    }
    _spanMeters = span;
    QSettings().setValue(QStringLiteral("Map3D/spanMeters"), span);
    emit spanMetersChanged();
    reload();
}
int ACFLyTerrainView::gridSize() const
{
    return _gridSize;
}
void ACFLyTerrainView::setGridSize(int size)
{
    if ((size != 33 && size != 65 && size != 129) || size == _gridSize)
    {
        return;
    }
    _gridSize = size;
    QSettings().setValue(QStringLiteral("Map3D/gridSize"), size);
    emit qualityChanged();
    reload();
}
int ACFLyTerrainView::renderQuality() const
{
    return _renderQuality;
}

void ACFLyTerrainView::setRenderQuality(int quality)
{
    quality = qBound(0, quality, 2);
    if (_renderQuality == quality)
    {
        return;
    }
    // 档位只调整显示开销，已有城市分块和数据库无需重新加载。
    _renderQuality = quality;
    QSettings().setValue(QStringLiteral("Map3D/renderQuality"), quality);
    emit renderQualityChanged();
}

int ACFLyTerrainView::imageryQuality() const
{
    return _imageryQuality;
}
void ACFLyTerrainView::setImageryQuality(int quality)
{
    quality = qBound(0, quality, 2);
    if (_imageryQuality == quality)
    {
        return;
    }
    _imageryQuality = quality;
    QSettings().setValue(QStringLiteral("Map3D/imageryQuality"), quality);
    emit qualityChanged();
    requestImagery();
}
bool ACFLyTerrainView::detailedImagery() const
{
    return _detailedImagery;
}
void ACFLyTerrainView::setDetailedImagery(bool enabled)
{
    if (_detailedImagery == enabled)
    {
        return;
    }
    _detailedImagery = enabled;
    QSettings().setValue(QStringLiteral("Map3D/detailedImagery"), enabled);
    emit qualityChanged();
    requestImagery();
}
bool ACFLyTerrainView::fullSceneCoverage() const
{
    return _fullSceneCoverage;
}
void ACFLyTerrainView::setFullSceneCoverage(bool enabled)
{
    if (_fullSceneCoverage == enabled)
    {
        return;
    }
    _fullSceneCoverage = enabled;
    QSettings().setValue(QStringLiteral("Map3D/fullSceneCoverage"), enabled);
    emit qualityChanged();
    requestScene();
}
QString ACFLyTerrainView::meshDescription() const
{
    return _terrainReady ? tr("全国无高程地图 · 地面 2 个三角形 · 贴地采样 %1 × %1").arg(_meshGridSize) : QString();
}
void ACFLyTerrainView::setLocalBuildings(const QJsonObject &geojson)
{
    if (_localBuildings == geojson)
    {
        return;
    }
    _localBuildings = geojson;
    // 删除最后一栋本地建筑后，即使区域没有在线缓存，也不能继续显示旧几何。
    clearScene();
    requestScene();
}
void ACFLyTerrainView::setLocalVegetation(const QJsonObject &geojson)
{
    if (_localVegetation == geojson)
    {
        return;
    }
    _localVegetation = geojson;
    // 包括删除最后一个要素的情形，防止缓存缺失时残留旧树冠。
    clearScene();
    requestScene();
}
void ACFLyTerrainView::setOfflineScene(const QJsonObject &scene)
{
    _offlineScene = scene;
    clearScene();
    requestScene();
}
void ACFLyTerrainView::setCityDatabase(const QString &path)
{
    if (_cityDatabase == path)
    {
        return;
    }
    const bool borderChanged = _cityDatabase.isEmpty() != path.isEmpty();
    _cityDatabase = path;
    cancelScene();
    clearScene();
    // 旧城市元数据可能没有 terrain_mode；运行时统一使用平面，不再按元数据恢复 DEM。
    if (borderChanged && _terrainReady && !_terrainReloadPending)
    {
        // 自动匹配城市可能晚于首个平面完成，补建承托边缘分块的显示余量。
        reload();
    }
    requestScene();
}
bool ACFLyTerrainView::loading() const
{
    return _loading;
}
bool ACFLyTerrainView::terrainReady() const
{
    return _terrainReady;
}
bool ACFLyTerrainView::flatTerrain() const
{
    return true;
}
QString ACFLyTerrainView::errorText() const
{
    return _errorText;
}
double ACFLyTerrainView::minimumAltitude() const
{
    return _minimumAltitude;
}
double ACFLyTerrainView::maximumAltitude() const
{
    return _maximumAltitude;
}
bool ACFLyTerrainView::imageryEnabled() const
{
    return _imageryEnabled;
}
void ACFLyTerrainView::setImageryEnabled(bool enabled)
{
    if (_imageryEnabled == enabled)
    {
        return;
    }
    _imageryEnabled = enabled;
    emit imageryEnabledChanged();
    if (enabled)
    {
        requestImagery();
    }
    else
    {
        cancelImagery();
        _imageryStatus = tr("当前使用无高程平面底色");
        emit imageryStatusChanged();
    }
    schedulePresentation();
}
QString ACFLyTerrainView::imageryMapType() const
{
    return _imageryMapType;
}
void ACFLyTerrainView::setImageryMapType(const QString &mapType)
{
    if (_imageryMapType == mapType)
    {
        return;
    }
    cancelImagery();
    _imageryMapType = mapType;
    // 更换图源立即移除旧图源纹理，防止界面来源标记与影像内容不一致。
    _imageryImage = QImage();
    _imageryBounds = QRectF();
    ++_imageryRevision;
    emit imageryMapTypeChanged();
    requestImagery();
    schedulePresentation();
}
bool ACFLyTerrainView::imageryLoading() const
{
    return _imageryLoading;
}
bool ACFLyTerrainView::imageryReady() const
{
    return !_imageryImage.isNull();
}
QString ACFLyTerrainView::imageryStatus() const
{
    return _imageryStatus;
}
void ACFLyTerrainView::cancelImagery()
{
    ++_imageryRequestRevision;
    if (_imageryQuery)
    {
        _imageryQuery->disconnect(this);
        _imageryQuery->cancel();
        _imageryQuery->deleteLater();
        _imageryQuery = nullptr;
    }
    _imageryLoading = false;
}
void ACFLyTerrainView::requestImagery(bool reuseCurrentRequest)
{
    // 平面网格同步生成，影像只使用已经提交的网格范围。
    const double terrainSpan = _meshSpanMeters;
    const QGeoCoordinate imageCenter = _detailedImagery ? _center : _meshCenter;
    const double imageSpan = _detailedImagery
        ? qMin(terrainSpan, qMax(250.0, static_cast<double>(_followDistance) * 2.5)) : terrainSpan;
    const bool canRequest = _imageryEnabled && _processingEnabled && _terrainReady && !_renderFailed;
    if (reuseCurrentRequest && canRequest && imageCenter == _detailCenter && qFuzzyCompare(imageSpan, _detailSpan)
        && (_imageryLoading || (!_imageryReloadPending && imageryReady())))
    {
        return;
    }
    _imageryReloadPending = true;
    cancelImagery();
    if (!canRequest)
    {
        _imageryStatus = _imageryEnabled ? tr("等待平面网格加载后获取卫星影像") : tr("当前使用无高程平面底色");
        emit imageryStatusChanged();
        return;
    }
    const quint64 revision = _imageryRequestRevision;
    _imageryLoading = true;
    _imageryStatus = tr("正在加载卫星影像…");
    emit imageryStatusChanged();
    _imageryQuery = new ACFLyTerrainImagery(this);
    connect(_imageryQuery.data(), &ACFLyTerrainImagery::progress, this, [this, revision](int done, int total) {
        if (revision == _imageryRequestRevision)
        {
            _imageryStatus = tr("卫星影像 %1/%2").arg(done).arg(total);
            emit imageryStatusChanged();
        }
    });
    connect(_imageryQuery.data(), &ACFLyTerrainImagery::completed, this,
            [this, revision](const QImage &image, const QRectF &bounds, int available, int total) {
        if (revision != _imageryRequestRevision || !_processingEnabled || !_imageryEnabled)
        {
            return;
        }
        cancelImagery();
        if (!image.isNull())
        {
            _imageryImage = image;
            _imageryBounds = bounds;
            _imageryReloadPending = false;
            ++_imageryRevision;
        }
        _imageryStatus = total == 0 ? tr("当前图源无可用卫星图层，请检查地图设置")
            : (available == total ? tr("卫星影像已加载 · %1").arg(_imageryMapType)
                                  : tr("卫星影像 %1/%2，缺失区保留平面底色").arg(available).arg(total));
        emit imageryStatusChanged();
        schedulePresentation();
        if (_detailedImagery)
        {
            _imageryReloadTimer.start();
        }
    });
    // 近景只更新相机附近的影像；纹理仍保留地理边界，不能拉伸覆盖整个 DEM。
    _detailCenter = imageCenter;
    _detailSpan = imageSpan;
    _imageryQuery->request(_detailCenter, _detailSpan, _imageryMapType, _imageryQuality);
}
QVector4D ACFLyTerrainView::imageryTransform() const
{
    if (_imageryBounds.isEmpty() || !_meshCenter.isValid())
    {
        return QVector4D();
    }
    QPointF origin = ACFLyTerrainImagery::project(_meshCenter);
    // 图集可跨越 ±180°，将地形原点移到图集所在的同一个世界周期。
    origin.rx() += std::round(_imageryBounds.center().x() - origin.x());
    return QVector4D((origin.x() - _imageryBounds.left()) / _imageryBounds.width(),
                     (origin.y() - _imageryBounds.top()) / _imageryBounds.height(),
                     1 / _imageryBounds.width(), 1 / _imageryBounds.height());
}
bool ACFLyTerrainView::sceneEnabled() const
{
    return _sceneEnabled;
}
void ACFLyTerrainView::setSceneEnabled(bool enabled)
{
    if (_sceneEnabled == enabled)
    {
        return;
    }
    _sceneEnabled = enabled;
    emit sceneEnabledChanged();
    if (enabled)
    {
        requestScene(false, false, true);
    }
    else
    {
        cancelScene();
        _sceneStatus = tr("周边地物已隐藏");
        emit sceneStatusChanged();
    }
    schedulePresentation();
}
bool ACFLyTerrainView::sceneLoading() const
{
    return _sceneLoading;
}
QString ACFLyTerrainView::sceneStatus() const
{
    return _sceneStatus;
}
QString ACFLyTerrainView::sceneDetails() const
{
    return _sceneDetails;
}
QVariantList ACFLyTerrainView::sceneLabels() const
{
    return _scene.labels.toVariantList();
}
QUrl ACFLyTerrainView::sceneSourceUrl() const
{
    return _sceneSourceUrl;
}
void ACFLyTerrainView::setSceneSourceUrl(const QUrl &url)
{
    if (_sceneSourceUrl == url)
    {
        return;
    }
    // 只接受用户配置的 HTTP(S) 服务，不读取地物内容内的 URL 或执行外部资源。
    if ((url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https"))
        || url.host().isEmpty() || !url.userInfo().isEmpty())
    {
        _sceneStatus = tr("请输入有效的 HTTP(S) 地物服务地址");
        emit sceneStatusChanged();
        return;
    }
    cancelScene();
    clearScene();
    _sceneSourceUrl = url;
    QSettings().setValue(QStringLiteral("FlightMap3D/sceneSourceUrl"), url);
    emit sceneSourceUrlChanged();
    requestScene();
}
void ACFLyTerrainView::cancelScene()
{
    if (_sceneLoading)
    {
        // 隐藏页面或再次拖动会取消补块，恢复时即使旧分块仍可见也必须补完缺失区域。
        _sceneReloadPending = true;
    }
    if (_sceneQuery)
    {
        _sceneQuery->cancel();
    }
    _sceneLoading = false;
}

void ACFLyTerrainView::adoptSceneMesh(const ACFLyTerrainScene::Mesh &mesh, const QString &message, bool complete)
{
    _sceneLoading = !complete;
    _sceneReloadPending = !complete || !mesh.valid;
    _sceneStatus = message;
    if (mesh.valid)
    {
        const bool labelsChanged = _scene.labels != mesh.labels;
        _scene = mesh;
        ++_sceneRevision;
        if (labelsChanged)
        {
            // 单纯补齐几何且名称未变化时，不重新整理和绘制整批标注。
            ++_sceneLabelRevision;
            emit sceneLabelsChanged();
        }
        _sceneDetails = tr("估算高度建筑 %1 · 示意树 %2 · 跳过地物 %3；树形和道路宽度为简化表达")
            .arg(mesh.estimatedBuildings).arg(mesh.symbolicTrees).arg(mesh.skipped);
        if (!mesh.tiles.isEmpty())
        {
            _sceneDetails += tr("；跨块地物按片段计数");
        }
        // 分批快照可以立即显示，但不能冒充完整缓存；隐藏后恢复时仍需继续补块。
        _sceneMemoryCache = CachedScene();
        if (complete)
        {
            _sceneMemoryCache.mesh = _scene;
            _sceneMemoryCache.status = _sceneStatus;
            _sceneMemoryCache.details = _sceneDetails;
        }
    }
    else if (_scene.tiles.isEmpty())
    {
        clearScene();
    }
    else
    {
        _sceneStatus += tr(" · 增量加载未完成，保留已加载分块");
    }
    emit sceneStatusChanged();
    schedulePresentation();
}
void ACFLyTerrainView::clearScene()
{
    _sceneReloadPending = true;
    _sceneMemoryCache = CachedScene();
    const bool hadLabels = !_scene.labels.isEmpty();
    _scene = ACFLyTerrainScene::Mesh();
    ++_sceneRevision;
    if (hadLabels)
    {
        ++_sceneLabelRevision;
        emit sceneLabelsChanged();
    }
    _sceneDetails.clear();
    // 在新平面原点提交前同步撤掉旧分块，不等待下一轮呈现定时器清理。
    rebuildSceneChunks();
    _presentedSceneRevision = _sceneRevision;
    schedulePresentation();
}
void ACFLyTerrainView::requestScene(bool allowNetwork, bool forceRefresh, bool useMemoryCache)
{
    cancelScene();
    if (!useMemoryCache)
    {
        // 更换地形、来源或手工轮廓时，旧网格快照不能继续复用。
        _sceneMemoryCache = CachedScene();
    }
    if (!_sceneEnabled || !_processingEnabled || !_terrainReady || _renderFailed)
    {
        _sceneStatus = _sceneEnabled ? tr("等待地形加载后读取周边地物") : tr("周边地物已隐藏");
        emit sceneStatusChanged();
        return;
    }
    if (_loading || _reloadTimer.isActive()
        || (!_cityDatabase.isEmpty() && _meshCenter.distanceTo(_center) > _meshSpanMeters * 0.25))
    {
        // 切城或更换 DEM 时，旧地形仍可显示，但不能据其原点查询新城市的地物。
        _sceneStatus = tr("等待当前位置的地形加载完成后读取本地地物");
        qDebug() << "[FullCity] scene deferred; requested center:" << _center << "mesh center:" << _meshCenter
                 << "terrain loading:" << _loading << "database:" << _cityDatabase;
        emit sceneStatusChanged();
        return;
    }
    const auto &cached = _sceneMemoryCache;
    if (useMemoryCache && cached.mesh.valid && !_sceneReloadPending)
    {
        const bool labelsChanged = _scene.labels != cached.mesh.labels;
        _scene = cached.mesh;
        ++_sceneRevision;
        if (labelsChanged)
        {
            ++_sceneLabelRevision;
            emit sceneLabelsChanged();
        }
        _sceneStatus = tr("内存恢复 · %1").arg(cached.status);
        _sceneDetails = cached.details;
        qDebug() << "[TerrainScene] memory cache hit; buildings:" << _scene.buildings << "trees:" << _scene.trees;
        emit sceneStatusChanged();
        schedulePresentation();
        return;
    }
    ACFLyTerrainScene::Surface surface;
    surface.center = _meshCenter;
    surface.span = _meshSpanMeters;
    surface.baseAltitude = _baseAltitude;
    surface.gridSize = _meshGridSize;
    surface.heights = _meshHeights;
    surface.localBuildings = _localBuildings;
    surface.localVegetation = _localVegetation;
    surface.offlineScene = _offlineScene;
    surface.cityDatabase = _cityDatabase;
    surface.flatTerrain = flatTerrain();
    for (const auto &tile : _scene.tiles)
    {
        surface.retainedTileKeys.insert(tile.key);
    }
    if (!_offlineScene.isEmpty() || !_cityDatabase.isEmpty())
    {
        // 城市预览使用独立的城市矢量来源，避免叠加其他地物来源。
        surface.localBuildings = QJsonObject();
        surface.localVegetation = QJsonObject();
    }
    surface.fullCoverage = _fullSceneCoverage;
    _sceneLoading = true;
    _sceneReloadPending = true;
    emit sceneStatusChanged();
    _sceneQuery->request(surface, _sceneSourceUrl, allowNetwork, forceRefresh);
}
void ACFLyTerrainView::loadScene()
{
    // 周边地物只读取全市数据库或本地缓存，不再由界面触发联网下载。
    requestScene(false);
}
void ACFLyTerrainView::refreshScene()
{
    // 显式刷新才清理分块缓存；普通拖动与恢复显示继续使用已有网格。
    clearScene();
    requestScene(false, true);
}
void ACFLyTerrainView::cancelTerrainReload()
{
    // 平面生成没有异步高程请求，只需取消尚未触发的延迟重建。
    _reloadTimer.stop();
}
void ACFLyTerrainView::reload()
{
    // 隐藏期间修改来源也必须记住重载需求；恢复显示时不能误用旧区域的网格。
    _terrainReloadPending = true;
    cancelTerrainReload();
    // 新平面提交之前先终止旧地物任务，避免异步结果套用到不同的坐标原点。
    cancelScene();
    emit sceneStatusChanged();
    if (_renderFailed)
    {
        return;
    }
    // 后台补充周边地形时保留已加载网格和相机方位，避免飞机移动导致画面反复清空。
    _errorText.clear();
    _loading = _processingEnabled;
    emit statusChanged();
    if (_processingEnabled)
    {
        _reloadTimer.start();
    }
}
void ACFLyTerrainView::ensureTerrainCoverage()
{
    if (!_processingEnabled || _renderFailed || !_center.isValid() || _loading || _reloadTimer.isActive())
    {
        return;
    }
    if (!_errorText.isEmpty())
    {
        // 同一区域查询失败后等待重试或离开该区域，不随每个遥测包重复请求。
        if (!_requestCenter.isValid() || _requestCenter.distanceTo(_center) <= _spanMeters * 0.25)
        {
            return;
        }
    }
    else if (_terrainReady && _meshCenter.distanceTo(_center) <= _meshSpanMeters * 0.25)
    {
        return;
    }
    reload();
}
QObject *ACFLyTerrainView::vehicleIdentity() const
{
    return _vehicleIdentity.data();
}
void ACFLyTerrainView::setVehicleIdentity(QObject *vehicle)
{
    if (_vehicleIdentity == vehicle)
    {
        return;
    }
    if (_vehicleIdentity)
    {
        disconnect(_vehicleIdentity.data(), nullptr, this, nullptr);
    }
    _vehicleIdentity = vehicle;
    ++_motionResetRevision;
    clearHeightReference();
    if (vehicle)
    {
        connect(vehicle, &QObject::destroyed, this, [this]() {
            _vehicleIdentity = nullptr;
            clearHeightReference();
            emit vehicleIdentityChanged();
        });
        _heightReferenceTimer.start(0);
    }
    emit vehicleIdentityChanged();
}
bool ACFLyTerrainView::groundAlignmentEnabled() const
{
    return _groundAlignmentEnabled;
}
void ACFLyTerrainView::setGroundAlignmentEnabled(bool enabled)
{
    if (_groundAlignmentEnabled == enabled)
    {
        return;
    }
    _groundAlignmentEnabled = enabled;
    ++_motionResetRevision;
    if (enabled)
    {
        _heightReferenceTimer.start(0);
    }
    emit groundAlignmentEnabledChanged();
    emit vehicleHeightStatusChanged();
    schedulePresentation();
}
void ACFLyTerrainView::clearHeightReference()
{
    _heightReferenceTimer.stop();
    _referenceGroundAltitude = std::numeric_limits<double>::quiet_NaN();
    _referenceRelativeAltitude = std::numeric_limits<double>::quiet_NaN();
    _referenceAltitudeOffset = std::numeric_limits<double>::quiet_NaN();
    emit vehicleHeightStatusChanged();
    schedulePresentation();
}
double ACFLyTerrainView::groundAltitudeAt(const QGeoCoordinate &coordinate) const
{
    return terrainSurface().altitudeAt(coordinate);
}

SimulationTerrain ACFLyTerrainView::terrainSurface() const
{
    SimulationTerrain surface;
    if (_terrainReady)
    {
        surface.center = _meshCenter;
        surface.span = _meshSpanMeters;
        surface.gridSize = _meshGridSize;
        surface.heights = _meshHeights;
    }
    return surface;
}
void ACFLyTerrainView::updateHeightReference()
{
    if (!_processingEnabled || !_vehiclePositionAvailable || !_groundAlignmentEnabled || !_vehicleIdentity || !_vehicleGrounded)
    {
        return;
    }
    const double ground = groundAltitudeAt(_focusCoordinate);
    if (!std::isfinite(ground))
    {
        return;
    }
    // 只在停机时建立显示用参考；飞行中固定此起飞地面，不随脚下山坡重新贴地。
    _referenceGroundAltitude = ground;
    _referenceRelativeAltitude = _vehicleRelativeAltitude;
    _referenceAltitudeOffset = std::isfinite(_focusCoordinate.altitude())
        ? ground - _focusCoordinate.altitude() : std::numeric_limits<double>::quiet_NaN();
    emit vehicleHeightStatusChanged();
    schedulePresentation();
}
QString ACFLyTerrainView::vehicleHeightStatus() const
{
    if (!_vehiclePositionAvailable)
    {
        return tr("地图浏览 · 无有效无人机定位");
    }
    if (!_groundAlignmentEnabled)
    {
        return tr("使用原始遥测海拔定位，未做地面校准");
    }
    if (_vehicleGrounded && std::isfinite(groundAltitudeAt(_focusCoordinate)))
    {
        return tr("停机贴合零高程平面 · 仅调整三维显示");
    }
    if (std::isfinite(_referenceGroundAltitude) && std::isfinite(_referenceRelativeAltitude)
        && std::isfinite(_vehicleRelativeAltitude))
    {
        return tr("起飞地面＋相对高度 · 仅调整三维显示");
    }
    if (std::isfinite(_referenceAltitudeOffset))
    {
        return tr("海拔已按停机地面参考校准 · 仅调整三维显示");
    }
    return std::isfinite(_focusCoordinate.altitude()) ? tr("使用遥测海拔，尚未建立停机地面参考")
                                                    : tr("高度数据不可用，暂按零高程平面显示");
}
double ACFLyTerrainView::groundAltitudeAtCoordinate(const QGeoCoordinate &coordinate) const
{
    // 无高程地图的地面参考为零，并非实测海拔；未加载时仍返回无效值。
    return _terrainReady && coordinate.isValid() ? groundAltitudeAt(coordinate)
                                               : std::numeric_limits<double>::quiet_NaN();
}

QVector3D ACFLyTerrainView::displayVehiclePosition() const
{
    if (!_vehiclePositionAvailable || !_terrainReady || !_meshCenter.isValid() || !_focusCoordinate.isValid())
    {
        return QVector3D();
    }
    const double ground = groundAltitudeAt(_focusCoordinate);
    double altitude = _focusCoordinate.altitude();
    if (_groundAlignmentEnabled)
    {
        if (_vehicleGrounded && std::isfinite(ground))
        {
            altitude = ground;
        }
        else if (std::isfinite(_referenceGroundAltitude) && std::isfinite(_referenceRelativeAltitude)
                 && std::isfinite(_vehicleRelativeAltitude))
        {
            altitude = _referenceGroundAltitude + _vehicleRelativeAltitude - _referenceRelativeAltitude;
        }
        else if (std::isfinite(altitude) && std::isfinite(_referenceAltitudeOffset))
        {
            altitude += _referenceAltitudeOffset;
        }
    }
    if (!std::isfinite(altitude))
    {
        altitude = std::isfinite(ground) ? ground : _baseAltitude;
    }
    if (std::isfinite(ground))
    {
        // 遥测误差也可能把相机目标带入地下；显示限于地表以上，原始高度仍保留供诊断。
        altitude = qMax(altitude, ground);
    }
    return localPosition(_focusCoordinate, altitude);
}
QVector3D ACFLyTerrainView::displayViewCenter() const
{
    if (_followVehicle && _vehiclePositionAvailable && _focusCoordinate.isValid())
    {
        return displayVehiclePosition();
    }
    if (!_terrainReady || !_center.isValid())
    {
        return QVector3D();
    }
    double altitude = groundAltitudeAt(_center);
    if (!std::isfinite(altitude))
    {
        // 新区域高程返回前沿用已有地形中心的观察高度，不将其当成新区域的测量值。
        altitude = groundAltitudeAt(_meshCenter);
    }
    return localPosition(_center, std::isfinite(altitude) ? altitude : _baseAltitude);
}

void ACFLyTerrainView::panView(float fromX, float fromY, float toX, float toY)
{
    if (!_processingEnabled || !_center.isValid() || (_followVehicle && _vehiclePositionAvailable)
        || width() <= 0 || height() <= 0 || !std::isfinite(fromX) || !std::isfinite(fromY)
        || !std::isfinite(toX) || !std::isfinite(toY))
    {
        return;
    }
    const float aspect = static_cast<float>(width() / height());
    const float distance = boundedFollowDistance(_followDistance, aspect);
    const QVector3D target = displayViewCenter();
    const FollowView view = followView(target, 0, _azimuth, _elevation, distance);
    const QVector3D right = QVector3D::crossProduct(view.forward, view.up).normalized();
    const float tangent = std::tan(qDegreesToRadians(FollowFieldOfView * 0.5f));
    auto groundHit = [&](float x, float y, QVector3D &point) {
        const QVector3D ray = view.forward + right * ((2 * x / width() - 1) * tangent * aspect)
            + view.up * ((1 - 2 * y / height()) * tangent);
        if (ray.y() >= -0.0001f)
        {
            return false;
        }
        const float length = (target.y() - view.eye.y()) / ray.y();
        if (length <= 0 || length > distance * 10)
        {
            return false;
        }
        point = view.eye + ray * length;
        return true;
    };
    QVector3D start;
    QVector3D end;
    QVector3D delta;
    const bool hit = groundHit(fromX, fromY, start) && groundHit(toX, toY, end);
    if (hit)
    {
        delta = start - end;
    }
    if (!hit || delta.length() > distance * 0.5f)
    {
        // 天空或接近地平线的拖动使用有限比例，避免射线近平行地面时发生巨大跳转。
        const float metersPerPixel = 2 * (view.eye - target).length() * tangent / height();
        const QVector3D north = QVector3D(view.forward.x(), 0, view.forward.z()).normalized();
        delta = right * ((fromX - toX) * metersPerPixel)
            + north * ((toY - fromY) * metersPerPixel / qMax(0.2f, std::abs(view.forward.y())));
    }
    const double metersPerDegree = 111319.490793;
    const double longitudeScale = metersPerDegree * std::cos(qDegreesToRadians(_center.latitude()));
    const QGeoCoordinate coordinate(qBound(-80.0, _center.latitude() - delta.z() / metersPerDegree, 80.0),
                                    std::remainder(_center.longitude() + delta.x() / longitudeScale, 360.0));
    if (coordinate.isValid())
    {
        // 由宿主页更新地图中心，保持 QML 中心绑定的唯一来源。
        emit browseCenterRequested(coordinate);
    }
}

void ACFLyTerrainView::finishPan()
{
    if ((_followVehicle && _vehiclePositionAvailable) || !_processingEnabled || !_center.isValid())
    {
        return;
    }
    if (_loading && _requestCenter.isValid() && _requestCenter.distanceTo(_center) > _spanMeters * 0.25)
    {
        // 连续拖动结束后直接查询最终区域，避免等待已离开的旧区域超时。
        reload();
    }
    else
    {
        ensureTerrainCoverage();
    }
}
float ACFLyTerrainView::followDistance() const
{
    return _followDistance;
}
void ACFLyTerrainView::setFollowDistance(float distance)
{
    if (!std::isfinite(distance))
    {
        return;
    }
    const float aspect = width() > 0 && height() > 0 ? static_cast<float>(width() / height()) : 1.0f;
    distance = boundedFollowDistance(distance, aspect);
    if (qFuzzyCompare(_followDistance, distance))
    {
        return;
    }
    _followDistance = distance;
    emit cameraChanged();
}
void ACFLyTerrainView::resetCamera()
{
    ++_motionResetRevision;
    _azimuth = 0;
    _elevation = 0;
    const float aspect = width() > 0 && height() > 0 ? static_cast<float>(width() / height()) : 1.0f;
    _followDistance = boundedFollowDistance(DefaultFollowDistance, aspect);
    emit cameraChanged();
}
void ACFLyTerrainView::reportRenderError()
{
    _renderFailed = true;
    cancelTerrainReload();
    cancelImagery();
    cancelScene();
    emit imageryStatusChanged();
    emit sceneStatusChanged();
    _loading = false;
    _terrainReady = false;
    _errorText = tr("当前图形环境无法初始化三维渲染，请返回 2D 地图。");
    emit statusChanged();
}


void ACFLyTerrainView::requestTerrain()
{
    if (!_processingEnabled)
    {
        return;
    }
    const QGeoCoordinate sampleCenter = _center;
    const double sampleSpan = _spanMeters;
    const int sampleGridSize = _gridSize;
    _requestCenter = sampleCenter;
    qDebug() << "[FullCity] requesting terrain; center:" << sampleCenter << "span:" << sampleSpan
             << "grid:" << sampleGridSize << "database:" << _cityDatabase;
    if (!sampleCenter.isValid() || std::abs(sampleCenter.latitude()) > 80)
    {
        _loading = false;
        _errorText = tr("请选择南北纬 80°以内的有效地图位置。");
        emit statusChanged();
        return;
    }
    // 全国统一零高程，包括未选择城市及旧版城市库；不创建 HGT、缓存或在线 DEM 查询。
    const QList<double> heights(sampleGridSize * sampleGridSize, 0.0);
    buildMesh(heights, sampleCenter, sampleSpan, sampleGridSize);
    _terrainReady = true;
    _terrainReloadPending = false;
    _loading = false;
    _errorText.clear();
    setProperty("terrainQueryError", QString());
    qDebug() << "[FullCity] flat map; no DEM/HGT queried; database:" << _cityDatabase;
    emit terrainSurfaceChanged();
    updateHeightReference();
    emit vehicleHeightStatusChanged();
    requestImagery(true);
    requestScene();
    emit statusChanged();
    schedulePresentation();
}

QVector3D ACFLyTerrainView::localPosition(const QGeoCoordinate &coordinate, double altitude) const
{
    const double metersPerDegree = 111319.490793;
    return QVector3D(std::remainder(coordinate.longitude() - _meshCenter.longitude(), 360.0)
                         * metersPerDegree * std::cos(qDegreesToRadians(_meshCenter.latitude())),
                     altitude - _baseAltitude, -((coordinate.latitude() - _meshCenter.latitude()) * metersPerDegree));
}

void ACFLyTerrainView::buildMesh(const QList<double> &heights,
                               const QGeoCoordinate &sampleCenter, double sampleSpan, int sampleGridSize)
{
    // 平面与地物必须共用本次请求的坐标原点和范围。
    _meshCenter = sampleCenter;
    _meshSpanMeters = sampleSpan;
    _meshGridSize = sampleGridSize;
    _meshHeights = heights.mid(0, _meshGridSize * _meshGridSize);
    // 城市分块具有独立地理原点，平面平移时保留网格并更新模型变换；旧流程仍清理局部网格。
    if (_scene.tiles.isEmpty())
    {
        clearScene();
    }
    _terrainVertices.clear();
    _minimumAltitude = std::numeric_limits<double>::max();
    _maximumAltitude = std::numeric_limits<double>::lowest();
    for (int i = 0; i < _meshGridSize * _meshGridSize; ++i)
    {
        _minimumAltitude = qMin(_minimumAltitude, heights[i]);
        _maximumAltitude = qMax(_maximumAltitude, heights[i]);
    }
    _baseAltitude = (_minimumAltitude + _maximumAltitude) * 0.5;
    const double range = qMax(1.0, _maximumAltitude - _minimumAltitude);
    const double worldY = ACFLyTerrainImagery::project(_meshCenter).y();
    const double longitudeScale = 111319.490793 * std::cos(qDegreesToRadians(_meshCenter.latitude()));
    // 显示平面额外承托边缘的完整城市分块；查询和仿真采样仍使用所选范围。
    const double visualSpan = _meshSpanMeters
        + (_cityDatabase.isEmpty() ? 0.0 : 2 * ACFLyTerrainScene::CityTileSpanMeters);
    auto position = [this, &heights, visualSpan](int row, int column) {
        return QVector3D(visualSpan * (static_cast<double>(column) / (_meshGridSize - 1) - 0.5),
                         heights[row * _meshGridSize + column] - _baseAltitude,
                         visualSpan * (static_cast<double>(row) / (_meshGridSize - 1) - 0.5));
    };
    auto triangle = [this, range, worldY, longitudeScale](const QVector3D &a, const QVector3D &b, const QVector3D &c) {
        QVector3D normal = QVector3D::crossProduct(b - a, c - a).normalized();
        if (normal.y() < 0)
        {
            normal = -normal;
        }
        const float shade = 0.6f + 0.4f * qMax(0.0f, QVector3D::dotProduct(normal, QVector3D(-0.4f, 0.85f, 0.3f).normalized()));
        const QVector3D points[] =
        {
            a, b, c
        };
        for (const QVector3D &p : points)
        {
            const float height = static_cast<float>((p.y() + _baseAltitude - _minimumAltitude) / range);
            Vertex vertex;
            vertex.x = p.x();
            vertex.y = p.y();
            vertex.z = p.z();
            vertex.r = (0.45f + 0.42f * height) * shade;
            vertex.g = (0.66f + 0.16f * height) * shade;
            vertex.b = (0.43f + 0.28f * height) * shade;
            const QGeoCoordinate coordinate(_meshCenter.latitude() - p.z() / 111319.490793, _meshCenter.longitude());
            // 使用相对墨卡托坐标，避免高缩放时绝对世界坐标转换为 float 丢失精度。
            vertex.u = static_cast<float>(p.x() / longitudeScale / 360);
            vertex.v = static_cast<float>(ACFLyTerrainImagery::project(coordinate).y() - worldY);
            vertex.lighting = shade;
            vertex.imagery = 1;
            _terrainVertices.append(vertex);
        }
    };
    // 全国零高程只需两个三角形；仍保留采样网格供地物贴地与仿真查询使用。
    _terrainVertices.reserve(6);
    const int edge = _meshGridSize - 1;
    const QVector3D a = position(0, 0);
    const QVector3D b = position(0, edge);
    const QVector3D c = position(edge, 0);
    const QVector3D d = position(edge, edge);
    triangle(a, c, b);
    triangle(b, c, d);
    ++_meshRevision;
}

QVariantMap ACFLyTerrainView::coordinateAt(float x, float y, bool includeBuildings, bool includeVegetation) const
{
    QVariantMap result;
    result.insert(QStringLiteral("valid"), false);
    if (!_terrainReady || width() <= 0 || height() <= 0 || !std::isfinite(x) || !std::isfinite(y)
        || x < 0 || y < 0 || x > width() || y > height() || (_followVehicle && _vehiclePositionAvailable))
    {
        return result;
    }
    const float aspect = static_cast<float>(width() / height());
    const FollowView view = followView(displayViewCenter(), 0, _azimuth, _elevation, boundedFollowDistance(_followDistance, aspect));
    const QVector3D right = QVector3D::crossProduct(view.forward, view.up).normalized();
    const float tangent = std::tan(qDegreesToRadians(FollowFieldOfView * 0.5f));
    const QVector3D direction = (view.forward + right * ((2 * x / width() - 1) * tangent * aspect)
        + view.up * ((1 - 2 * y / height()) * tangent)).normalized();
    double nearest = std::numeric_limits<double>::max();
    // 射线先与显示平面求交，再按选项检测建筑或植被的实际网格。
    auto intersect = [&](const QVector<Vertex> &vertices, const QVector3D &scale = QVector3D(1, 1, 1),
                         const QVector3D &offset = QVector3D()) {
        for (int i = 0; i + 2 < vertices.size(); i += 3)
        {
            const QVector3D a = offset + QVector3D(vertices[i].x * scale.x(), vertices[i].y * scale.y(), vertices[i].z * scale.z());
            const QVector3D b = offset + QVector3D(vertices[i + 1].x * scale.x(), vertices[i + 1].y * scale.y(), vertices[i + 1].z * scale.z());
            const QVector3D c = offset + QVector3D(vertices[i + 2].x * scale.x(), vertices[i + 2].y * scale.y(), vertices[i + 2].z * scale.z());
            const QVector3D edge = b - a;
            const QVector3D other = c - a;
            const QVector3D p = QVector3D::crossProduct(direction, other);
            const double determinant = QVector3D::dotProduct(edge, p);
            if (std::abs(determinant) < 0.000001)
            {
                continue;
            }
            const QVector3D offset = view.eye - a;
            const double u = QVector3D::dotProduct(offset, p) / determinant;
            const QVector3D q = QVector3D::crossProduct(offset, edge);
            const double v = QVector3D::dotProduct(direction, q) / determinant;
            const double distance = QVector3D::dotProduct(other, q) / determinant;
            if (u >= -0.000001 && v >= -0.000001 && u + v <= 1.000001 && distance > 0 && distance < nearest)
            {
                nearest = distance;
            }
        }
    };
    intersect(_terrainVertices);
    if (includeBuildings && _sceneEnabled && _buildingsVisible)
    {
        intersect(_scene.layers[ACFLyTerrainScene::Buildings]);
    }
    if (includeVegetation && _sceneEnabled && _vegetationVisible)
    {
        intersect(_scene.layers[ACFLyTerrainScene::Vegetation]);
    }
    for (const auto &tile : _scene.tiles)
    {
        const QVector3D offset = localPosition(tile.center, 0);
        const QVector3D scale(std::cos(qDegreesToRadians(_meshCenter.latitude()))
            / std::cos(qDegreesToRadians(tile.center.latitude())), 1, 1);
        if (includeBuildings && _sceneEnabled && _buildingsVisible)
        {
            intersect(tile.mesh->layers[ACFLyTerrainScene::Buildings], scale, offset);
        }
        if (includeVegetation && _sceneEnabled && _vegetationVisible)
        {
            intersect(tile.mesh->layers[ACFLyTerrainScene::Vegetation], scale, offset);
        }
    }
    if (!std::isfinite(nearest) || nearest == std::numeric_limits<double>::max())
    {
        return result;
    }
    const QVector3D hit = view.eye + direction * nearest;
    const double longitudeScale = 111319.490793 * std::cos(qDegreesToRadians(_meshCenter.latitude()));
    result.insert(QStringLiteral("valid"), true);
    result.insert(QStringLiteral("latitude"), _meshCenter.latitude() - hit.z() / 111319.490793);
    result.insert(QStringLiteral("longitude"), std::remainder(_meshCenter.longitude() + hit.x() / longitudeScale, 360.0));
    result.insert(QStringLiteral("altitude"), hit.y() + _baseAltitude);
    return result;
}

QVariantMap ACFLyTerrainView::screenPoint(double latitude, double longitude) const
{
    return screenPointAtHeight(latitude, longitude, 0.5);
}

QVariantMap ACFLyTerrainView::screenPointAtHeight(double latitude, double longitude, double height) const
{
    QVariantMap point;
    point.insert(QStringLiteral("latitude"), latitude);
    point.insert(QStringLiteral("longitude"), longitude);
    point.insert(QStringLiteral("height"), height);
    QVariantList points;
    points.append(point);
    return screenPointsAtHeights(points).first().toMap();
}

QVariantList ACFLyTerrainView::screenPointsAtHeights(const QVariantList &points) const
{
    QVariantList results;
    results.reserve(points.size());
    if (points.isEmpty())
    {
        return results;
    }
    QMatrix4x4 viewProjection;
    if (!labelProjection(viewProjection))
    {
        // 返回等长结果，让调用方始终按输入顺序关联标注。
        for (qsizetype index = 0; index < points.size(); ++index)
        {
            results.append(QVariantMap());
        }
        return results;
    }
    // 同一批标注共用投影矩阵和地面采样数据。
    const SimulationTerrain surface = terrainSurface();
    for (const QVariant &value : points)
    {
        const QVariantMap point = value.toMap();
        bool latitudeValid = false;
        bool longitudeValid = false;
        bool heightValid = false;
        const double latitude = point.value(QStringLiteral("latitude")).toDouble(&latitudeValid);
        const double longitude = point.value(QStringLiteral("longitude")).toDouble(&longitudeValid);
        const double offset = point.value(QStringLiteral("height")).toDouble(&heightValid);
        const QGeoCoordinate coordinate(latitude, longitude);
        const double ground = surface.altitudeAt(coordinate);
        QVariantMap result;
        if (latitudeValid && longitudeValid && heightValid && coordinate.isValid()
            && std::isfinite(ground) && std::isfinite(offset))
        {
            const QVector4D p = viewProjection * QVector4D(localPosition(coordinate, ground + offset), 1);
            if (p.w() > 0)
            {
                result.insert(QStringLiteral("valid"), true);
                result.insert(QStringLiteral("x"), (p.x() / p.w() + 1) * width() * 0.5);
                result.insert(QStringLiteral("y"), (1 - p.y() / p.w()) * height() * 0.5);
            }
        }
        results.append(result);
    }
    return results;
}

bool ACFLyTerrainView::labelProjection(QMatrix4x4 &matrix) const
{
    if (!_terrainReady || width() <= 0 || height() <= 0 || (_followVehicle && _vehiclePositionAvailable))
    {
        return false;
    }
    const float aspect = float(width() / height());
    const float azimuth = std::isfinite(_azimuth) ? std::remainder(_azimuth, 360.0f) : 0;
    const float elevation = std::isfinite(_elevation) ? qBound(-85.0f, _elevation, 85.0f) : 0;
    const FollowView view = followView(displayViewCenter(), 0, azimuth, elevation,
                                       boundedFollowDistance(_followDistance, aspect));
    QMatrix4x4 camera;
    camera.lookAt(view.eye, view.eye + view.forward, view.up);
    QMatrix4x4 projection;
    projection.perspective(FollowFieldOfView, aspect, 0.1f, 100000.0f);
    matrix = projection * camera;
    return true;
}

void ACFLyTerrainView::rebuildSceneLabelCache() const
{
    if (_labelSceneRevision == _sceneLabelRevision && _labelMeshRevision == _meshRevision)
    {
        return;
    }
    _sceneLabelCache.clear();
    _labelSceneRevision = _sceneLabelRevision;
    _labelMeshRevision = _meshRevision;
    const SimulationTerrain surface = terrainSurface();
    _sceneLabelCache.reserve(_scene.labels.size());
    // 只在地物或地面原点变化时解析、排序和换算坐标，拖动相机复用这些结果。
    for (const auto &value : _scene.labels)
    {
        const QVariantMap properties = value.toObject().toVariantMap();
        bool latitudeValid = false;
        bool longitudeValid = false;
        bool heightValid = false;
        const double latitude = properties.value(QStringLiteral("latitude")).toDouble(&latitudeValid);
        const double longitude = properties.value(QStringLiteral("longitude")).toDouble(&longitudeValid);
        const double offset = properties.value(QStringLiteral("height")).toDouble(&heightValid);
        const QGeoCoordinate coordinate(latitude, longitude);
        const double ground = surface.altitudeAt(coordinate);
        const QString name = properties.value(QStringLiteral("name")).toString();
        if (!latitudeValid || !longitudeValid || !heightValid || !coordinate.isValid()
            || !std::isfinite(ground) || !std::isfinite(offset) || name.isEmpty())
        {
            continue;
        }
        SceneLabel label;
        label.position = localPosition(coordinate, ground + offset);
        const QString kind = properties.value(QStringLiteral("kind")).toString();
        const QString layer = properties.value(QStringLiteral("layer")).toString();
        label.priority = kind == QStringLiteral("landmark") ? 0 : (kind == QStringLiteral("road") ? 1 : 2);
        label.layer = layer == QStringLiteral("buildings") ? ACFLyTerrainScene::Buildings
            : layer == QStringLiteral("roads") ? ACFLyTerrainScene::Roads
            : layer == QStringLiteral("green_areas") ? ACFLyTerrainScene::Vegetation : -1;
        // 绘制结果只携带文字、样式与屏幕位置，不向 QML 反复传回经纬度等原始字段。
        label.properties.insert(QStringLiteral("kind"), kind);
        label.properties.insert(QStringLiteral("labelKey"), kind + QLatin1Char(':') + name);
        label.properties.insert(QStringLiteral("labelText"), name.size() > 24 ? name.left(24) + QStringLiteral("…") : name);
        _sceneLabelCache.append(label);
    }
    std::stable_sort(_sceneLabelCache.begin(), _sceneLabelCache.end(), [](const SceneLabel &a, const SceneLabel &b) {
        return a.priority < b.priority;
    });
}

QVariantList ACFLyTerrainView::visibleSceneLabels(int limit) const
{
    QVariantList results;
    QMatrix4x4 projection;
    limit = qBound(0, limit, 256);
    if (!_sceneEnabled || limit == 0 || !labelProjection(projection))
    {
        return results;
    }
    rebuildSceneLabelCache();
    results.reserve(qMin(qsizetype(limit), _sceneLabelCache.size()));
    for (const SceneLabel &label : _sceneLabelCache)
    {
        if ((label.layer == ACFLyTerrainScene::Buildings && !_buildingsVisible)
            || (label.layer == ACFLyTerrainScene::Roads && !_roadsVisible)
            || (label.layer == ACFLyTerrainScene::Vegetation && !_vegetationVisible))
        {
            continue;
        }
        const QVector4D p = projection * QVector4D(label.position, 1);
        // 在应用候选上限之前剔除屏幕外标注，避免远处名称占满近景候选配额。
        if (!(p.w() > 0) || !std::isfinite(p.w()) || !std::isfinite(p.x()) || !std::isfinite(p.y())
            || p.x() < -p.w() || p.x() > p.w() || p.y() < -p.w() || p.y() > p.w())
        {
            continue;
        }
        QVariantMap properties = label.properties;
        properties.insert(QStringLiteral("x"), (p.x() / p.w() + 1) * width() * 0.5);
        properties.insert(QStringLiteral("y"), (1 - p.y() / p.w()) * height() * 0.5);
        results.append(properties);
        if (results.size() >= limit)
        {
            break;
        }
    }
    return results;
}
