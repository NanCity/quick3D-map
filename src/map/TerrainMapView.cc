#include "TerrainMapView.h"
#include "TerrainImagery.h"
#include <QDebug>
#include <QLoggingCategory>
#include <QMatrix4x4>
#include <QMap>
#include <QPainterPath>
#include <QPolygonF>
#include <QQuickWindow>
#include <QSettings>
#include <QtMath>
#include <array>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace
{
Q_LOGGING_CATEGORY(lcTerrainPerformance, "quick3d.map.performance", QtWarningMsg)

constexpr float FollowFieldOfView = 75;
constexpr float DefaultFollowDistance = 12;
constexpr float MaximumFollowDistance = 16000;
constexpr float MotionTimeConstant = 0.08f;
constexpr float MotionPositionTolerance = 0.01f;
constexpr float MotionHeadingTolerance = 0.05f;
constexpr float MotionJumpDistance = 100;
constexpr double MetersPerDegree = 111319.490793;

QPolygonF groundHull(QVector<QPointF> points)
{
    std::sort(points.begin(), points.end(), [](const QPointF &a, const QPointF &b) {
        return a.x() == b.x() ? a.y() < b.y() : a.x() < b.x();
    });
    points.erase(std::unique(points.begin(), points.end()), points.end());
    if (points.size() < 3)
    {
        return QPolygonF();
    }
    const auto cross = [](const QPointF &a, const QPointF &b, const QPointF &c) {
        return (b.x() - a.x()) * (c.y() - a.y()) - (b.y() - a.y()) * (c.x() - a.x());
    };
    QPolygonF hull;
    for (const auto &point : points)
    {
        while (hull.size() >= 2 && cross(hull[hull.size() - 2], hull.last(), point) <= 0)
        {
            hull.removeLast();
        }
        hull.append(point);
    }
    const qsizetype lowerSize = hull.size();
    for (qsizetype index = points.size() - 2; index >= 0; --index)
    {
        while (hull.size() > lowerSize && cross(hull[hull.size() - 2], hull.last(), points[index]) <= 0)
        {
            hull.removeLast();
        }
        hull.append(points[index]);
    }
    hull.removeLast();
    return hull.size() >= 3 ? hull : QPolygonF();
}

QString cityTileId(const QPoint &tile)
{
    return QStringLiteral("%1/%2").arg(tile.y()).arg(tile.x());
}

float boundedFollowDistance(float distance, float aspect)
{
    const float halfViewTangent = std::tan(qDegreesToRadians(FollowFieldOfView * 0.5f));
    // 最近距离也留出完整机模的横向空间，窄屏下不让相机进入机身。
    const float minimum = qMax(3.0f, 1.0f + 1.4f / (halfViewTangent * qMax(0.25f, aspect)));
    return qBound(minimum, distance, MaximumFollowDistance);
}

float cameraNearPlane(float reach, bool navigationFollowing)
{
    // 导航镜头位于主体数米之外，近裁面保留半米可改善贴地层深度精度。
    return qMax(navigationFollowing ? 0.5f : 0.1f, reach / 100);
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
        // 跟随时绕目标移动相机并始终看向目标，环绕操作也不能让主体离开画面中心。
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

TerrainMapView::TerrainMapView(QQuickItem *parent) : QQuickItem(parent)
{
    _terrainGeometry = new TerrainQuick3DGeometry(this);
    _sceneChunkModel = new TerrainSceneChunkModel(this);
    _aircraftGeometry = new TerrainQuick3DGeometry(this);
    _trackGeometry = new TerrainQuick3DGeometry(this);
    _imageryTexture = new TerrainQuick3DTexture(this);
    _aircraftVertices = TerrainScene::aircraft();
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
    connect(&_presentationTimer, &QTimer::timeout, this, &TerrainMapView::synchronizePresentation);
    connect(this, &QQuickItem::widthChanged, this, &TerrainMapView::schedulePresentation);
    connect(this, &QQuickItem::heightChanged, this, &TerrainMapView::schedulePresentation);
    _sceneViewTimer.setSingleShot(true);
    _sceneViewTimer.setInterval(120);
    connect(&_sceneViewTimer, &QTimer::timeout, this, &TerrainMapView::updateSceneView);
    connect(this, &TerrainMapView::cameraChanged, this, &TerrainMapView::scheduleSceneViewUpdate);
    connect(this, &TerrainMapView::centerChanged, this, &TerrainMapView::scheduleSceneViewUpdate);
    connect(this, &QQuickItem::widthChanged, this, &TerrainMapView::scheduleSceneViewUpdate);
    connect(this, &QQuickItem::heightChanged, this, &TerrainMapView::scheduleSceneViewUpdate);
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
    connect(this, &TerrainMapView::cameraChanged, &_imageryReloadTimer, qOverload<>(&QTimer::start));
    connect(this, &TerrainMapView::centerChanged, &_imageryReloadTimer, qOverload<>(&QTimer::start));
    connect(&_reloadTimer, &QTimer::timeout, this, &TerrainMapView::requestTerrain);
    connect(this, &TerrainMapView::cameraChanged, this, &TerrainMapView::schedulePresentation);
    connect(this, &TerrainMapView::centerChanged, this, &TerrainMapView::schedulePresentation);
    const auto fitCameraDistance = [this]() {
        setFollowDistance(_followDistance);
    };
    connect(this, &QQuickItem::widthChanged, this, fitCameraDistance);
    connect(this, &QQuickItem::heightChanged, this, fitCameraDistance);
    connect(this, &TerrainMapView::sceneLayersChanged, this, &TerrainMapView::schedulePresentation);
    connect(this, &TerrainMapView::vehicleAppearanceChanged, this, &TerrainMapView::schedulePresentation);
    connect(this, &TerrainMapView::vehicleArmedChanged, this, &TerrainMapView::schedulePresentation);
    connect(this, &TerrainMapView::vehiclePositionAvailableChanged, this, [this]() {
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
    connect(&_heightReferenceTimer, &QTimer::timeout, this, &TerrainMapView::updateHeightReference);
    connect(this, &TerrainMapView::vehicleHeightInputsChanged, this, [this]() {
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
    _sceneQuery = new TerrainScene(this);
    connect(_sceneQuery, &TerrainScene::statusChanged, this, [this](const QString &message) {
        _sceneStatus = message;
        emit sceneStatusChanged();
    });
    connect(_sceneQuery, &TerrainScene::updated, this,
            [this](const TerrainScene::Mesh &mesh, const QString &message) {
        adoptSceneMesh(mesh, message, false);
    });
    connect(_sceneQuery, &TerrainScene::completed, this,
            [this](const TerrainScene::Mesh &mesh, const QString &message) {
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

TerrainMapView::~TerrainMapView()
{
    _presentationTimer.stop();
    cancelScene();
    cancelImagery();
    cancelTerrainReload();
}

QQuick3DGeometry *TerrainMapView::terrainGeometry() const
{
    return _terrainGeometry;
}

QQuick3DGeometry *TerrainMapView::aircraftGeometry() const
{
    return _aircraftGeometry;
}

QVariantList TerrainMapView::aircraftRotors() const
{
    return _aircraftRotors;
}

QQuick3DGeometry *TerrainMapView::trackGeometry() const
{
    return _trackGeometry;
}

QQuick3DTextureData *TerrainMapView::imageryTexture() const
{
    return _imageryTexture;
}

QVariantList TerrainMapView::sceneChunks() const
{
    return _sceneChunks;
}

QAbstractItemModel *TerrainMapView::sceneChunkModel() const
{
    return _sceneChunkModel;
}

QVariantMap TerrainMapView::renderState() const
{
    return _renderState;
}

void TerrainMapView::schedulePresentation()
{
    // 界面线程合并同一轮属性更新；静止场景不启用常驻刷新，也不等待仿真线程。
    if (_processingEnabled && !_presentationTimer.isActive())
    {
        _presentationTimer.start(0);
    }
}

void TerrainMapView::rebuildSceneChunks()
{
    QElapsedTimer timer;
    timer.start();
    _sceneChunksPending = false;
    QHash<QString, TerrainQuick3DGeometry *> geometries;
    QVariantList chunks;
    QSet<QString> tileNamespaces;
    // 已显示数量可直接作为下一批容量下界，避免每轮补块重新扩容与重建哈希桶。
    geometries.reserve(_chunkGeometries.size() + 4);
    chunks.reserve(_sceneChunks.size() + 4);
    constexpr float ChunkSize = 1000;
    int created = 0;
    int reused = 0;
    qint64 uploadedBytes = 0;
    if (!_scene.tiles.isEmpty())
    {
        for (const auto &tile : _scene.tiles)
        {
            QString tileKey = tile.key;
            if (tileKey.endsWith(QStringLiteral("/preview")))
            {
                tileKey.chop(8);
            }
            tileNamespaces.insert(tileKey.section(QLatin1Char('/'), 0, -3));
            const QVector3D offset = localPosition(tile.center, 0);
            // 经度米制尺度随纬度变化；只缩放模型，不重写或重新上传已缓存的顶点。
            const QVector3D scale(std::cos(qDegreesToRadians(_meshCenter.latitude()))
                / std::cos(qDegreesToRadians(tile.center.latitude())), 1, 1);
            for (int layer = 0; layer < TerrainScene::LayerCount; ++layer)
            {
                const auto &vertices = tile.mesh->layers[layer];
                if (vertices.isEmpty())
                {
                    continue;
                }
                const auto &batches = tile.mesh->renderLayers[layer];
                for (qsizetype batch = 0; batch < batches.size(); ++batch)
                {
                    const QString key = tile.key + QLatin1Char('/') + QString::number(layer)
                        + QLatin1Char('/') + QString::number(batch);
                    auto *geometry = _chunkGeometries.value(key, nullptr);
                    if (!geometry)
                    {
                        // 每轮最多提交四个小网格，并限制界面线程的提交时间和缓冲量。
                        // 已显示的块仍完整复用；下一轮从最新场景继续，不排队保存过期快照。
                        if (created > 0 && (created >= 4 || timer.elapsed() >= 4
                            || uploadedBytes + batches[batch]->vertices.size() + batches[batch]->indices.size() > 2 * 1024 * 1024))
                        {
                            _sceneChunksPending = true;
                            continue;
                        }
                        geometry = new TerrainQuick3DGeometry(this);
                        geometry->setPreparedVertices(*batches[batch]);
                        uploadedBytes += batches[batch]->vertices.size() + batches[batch]->indices.size();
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
    }
    else
    {
        for (int layer = 0; layer < TerrainScene::LayerCount; ++layer)
        {
            QMap<quint64, QVector<Vertex>> groups;
            const auto &vertices = _scene.layers[layer];
            const bool lines = layer == TerrainScene::Waterways;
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
    qint64 retainedRoadBytes = 0;
    int retainedChunks = 0;
    if (!_scene.tiles.isEmpty() && _sceneChunkBaseAltitude == _baseAltitude)
    {
        // 邮箱中的阶段快照、被取消的请求都未必包含全部旧预取块；缺块不等于道路已经失效。
        // 只要分块仍在当前镜头或最近一次请求的范围内，就继续显示同来源的旧网格。
        // 转向时镜头范围先于新快照更新，已显示的路面不会被提前撤走再补回。
        for (const QVariant &value : _sceneChunks)
        {
            QVariantMap chunk = value.toMap();
            const QString key = chunk.value(QStringLiteral("key")).toString();
            if (geometries.contains(key))
            {
                continue;
            }
            const QString tileKey = key.section(QLatin1Char('/'), 0, -3);
            const QString tileId = tileKey.section(QLatin1Char('/'), -2);
            const bool wanted = _desiredCityTiles.contains(tileId) || _requestedCityTiles.contains(tileId);
            // 建筑预览不能与整块建筑重叠，来源、缓存版本或分辨率改变时也不能跨代保留。
            if (tileKey.endsWith(QStringLiteral("/preview"))
                || !tileNamespaces.contains(tileKey.section(QLatin1Char('/'), 0, -3))
                || !wanted)
            {
                continue;
            }
            auto *geometry = _chunkGeometries.value(key, nullptr);
            if (!geometry)
            {
                continue;
            }
            if (_sceneChunkOrigin != _meshCenter)
            {
                bool rowValid = false;
                bool columnValid = false;
                const int row = tileKey.section(QLatin1Char('/'), -2, -2).toInt(&rowValid);
                const int column = tileKey.section(QLatin1Char('/'), -1).toInt(&columnValid);
                const double latitudeStep = TerrainScene::CityTileSpanMeters / MetersPerDegree;
                const double latitude = (row + 0.5) * latitudeStep;
                const double longitudeStep = latitudeStep / std::cos(qDegreesToRadians(latitude));
                const QGeoCoordinate center(latitude, -180 + (column + 0.5) * longitudeStep);
                if (!rowValid || !columnValid || !center.isValid())
                {
                    continue;
                }
                // 导航原点平移后，旧 GPU 网格仍使用自身的瓦片原点，只重算模型变换。
                chunk.insert(QStringLiteral("position"), QVariant::fromValue(localPosition(center, 0)));
                chunk.insert(QStringLiteral("scale"), QVariant::fromValue(QVector3D(
                    std::cos(qDegreesToRadians(_meshCenter.latitude())) / std::cos(qDegreesToRadians(latitude)), 1, 1)));
            }
            const bool road = chunk.value(QStringLiteral("layer")).toInt() == TerrainScene::Roads;
            if (road && !_desiredCityTiles.contains(tileId))
            {
                // 镜头外的预取道路可以限制总量；镜头内的路面必须保留，避免反复撤走、补回。
                const qint64 bytes = geometry->vertexData().size() + geometry->indexData().size();
                if (retainedRoadBytes + bytes > 32 * 1024 * 1024)
                {
                    continue;
                }
                retainedRoadBytes += bytes;
            }
            geometries.insert(key, geometry);
            chunks.append(chunk);
            ++retainedChunks;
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
    _sceneChunkOrigin = _meshCenter;
    _sceneChunkBaseAltitude = _baseAltitude;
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
    qCDebug(lcTerrainPerformance) << "[TerrainQuick3D] scene chunks:" << chunks.size() << "created:" << created << "reused:" << reused
             << "retained:" << retainedChunks << "submit ms:" << timer.elapsed() << "upload bytes:" << uploadedBytes
             << "pending:" << _sceneChunksPending;
}

void TerrainMapView::rebuildTrackGeometry()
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
                qMax(ground + TerrainScene::VehicleGroundClearance, coordinate.altitude()));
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

bool TerrainMapView::updateVehicleMotion(bool showAircraft, const QVector3D &position, float heading)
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

void TerrainMapView::synchronizePresentation()
{
    const bool meshChanged = _presentedMeshRevision != _meshRevision;
    if (meshChanged)
    {
        _terrainGeometry->setVertices(_terrainVertices);
        _presentedMeshRevision = _meshRevision;
        _motionReady = false;
    }
    const bool sceneChanged = _presentedSceneRevision != _sceneRevision;
    if (sceneChanged || _sceneChunksPending || (meshChanged && !_scene.tiles.isEmpty()))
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
    const bool navigationFollowing = _terrainReady && _navigationCameraCoordinate.isValid();
    const QVector3D target = following && !navigationFollowing ? _displayVehiclePosition : displayViewCenter();
    const float aspect = width() > 0 && height() > 0 ? float(width() / height()) : 1;
    const float azimuth = std::isfinite(_azimuth) ? std::remainder(_azimuth, 360.0f) : 0;
    const float elevation = std::isfinite(_elevation) ? qBound(-85.0f, _elevation, 85.0f) : 0;
    const FollowView view = followView(target, navigationFollowing ? _navigationCameraHeading : following ? _displayHeading : 0,
                                       azimuth, elevation, boundedFollowDistance(_followDistance, aspect),
                                       navigationFollowing || following);
    const float reach = (view.eye - target).length();
    const float verticalExtent = float(qMax(std::abs(_minimumAltitude - _baseAltitude), std::abs(_maximumAltitude - _baseAltitude)));
    const float overviewFarPlane = qMax(2000.0f, reach + float(_terrainReady ? _meshSpanMeters : _spanMeters) * 2
                               + std::abs(target.y()) + verticalExtent + 1500);
    // 近景导航限制远处绘制与深度范围，缩放出去时随观察距离恢复远景。
    const float farPlane = navigationFollowing ? qMin(overviewFarPlane, qMax(1500.0f, reach * 6)) : overviewFarPlane;
    // 地面显示覆盖整个视锥，以相机水平位置为中心，避免斜视或平移时露出有限平板的方形边缘。
    // 远裁面四角到相机的距离大于 clipFar；同时计入宽高比，保证宽屏视口也被覆盖。
    const float halfViewTangent = std::tan(qDegreesToRadians(FollowFieldOfView * 0.5f));
    const float groundRadius = farPlane * std::sqrt(1 + halfViewTangent * halfViewTangent * (1 + aspect * aspect));
    const QVector3D groundExtent = _terrainGeometry->boundsMax() - _terrainGeometry->boundsMin();
    const QVector3D groundPosition(view.eye.x(), 0, view.eye.z());
    const QVector3D groundScale(qMax(1.0f, 2 * groundRadius / qMax(1.0f, groundExtent.x())), 1,
                                qMax(1.0f, 2 * groundRadius / qMax(1.0f, groundExtent.z())));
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
                lift = qMax(lift, float(ground - _baseAltitude + TerrainScene::VehicleGroundClearance) - point.y());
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
    state.insert(QStringLiteral("navigationFollowing"), navigationFollowing);
    state.insert(QStringLiteral("cameraRotation"), QVariant::fromValue(cameraRotation));
    // 远景同步扩大近裁面，减少贴地水域与 DEM 的深度量化冲突，近距离仍保留机模。
    state.insert(QStringLiteral("clipNear"), cameraNearPlane(reach, navigationFollowing));
    state.insert(QStringLiteral("clipFar"), farPlane);
    state.insert(QStringLiteral("groundPosition"), QVariant::fromValue(groundPosition));
    state.insert(QStringLiteral("groundScale"), QVariant::fromValue(groundScale));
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
        const bool viewChanged = _renderState.value(QStringLiteral("cameraPosition")) != state.value(QStringLiteral("cameraPosition"))
            || _renderState.value(QStringLiteral("cameraRotation")) != state.value(QStringLiteral("cameraRotation"));
        _renderState = state;
        emit renderStateChanged();
        if (viewChanged || meshChanged)
        {
            // 跟随飞行器的平滑运动同样会移动相机，不能只监听手动操作的 cameraChanged。
            scheduleSceneViewUpdate();
        }
    }
    if (_processingEnabled && (motionPending || propellersSpinning || _sceneChunksPending))
    {
        _presentationTimer.start(16);
    }
}

QGeoCoordinate TerrainMapView::center() const
{
    return _center;
}
void TerrainMapView::setCenter(const QGeoCoordinate &center)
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
QGeoCoordinate TerrainMapView::focusCoordinate() const
{
    return _focusCoordinate;
}
QVariantList TerrainMapView::flightPath() const
{
    return _flightPath;
}
void TerrainMapView::setFlightPath(const QVariantList &segments)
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
void TerrainMapView::setFocusCoordinate(const QGeoCoordinate &coordinate)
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
bool TerrainMapView::processingEnabled() const
{
    return _processingEnabled;
}
void TerrainMapView::setProcessingEnabled(bool enabled)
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
            qCDebug(lcTerrainPerformance) << "[TerrainPerformance] reused scene on resume; center:" << _meshCenter;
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
double TerrainMapView::spanMeters() const
{
    return _spanMeters;
}
void TerrainMapView::setSpanMeters(double span)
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
int TerrainMapView::gridSize() const
{
    return _gridSize;
}
void TerrainMapView::setGridSize(int size)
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
int TerrainMapView::renderQuality() const
{
    return _renderQuality;
}

void TerrainMapView::setRenderQuality(int quality)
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

int TerrainMapView::imageryQuality() const
{
    return _imageryQuality;
}
void TerrainMapView::setImageryQuality(int quality)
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
bool TerrainMapView::detailedImagery() const
{
    return _detailedImagery;
}
void TerrainMapView::setDetailedImagery(bool enabled)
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
bool TerrainMapView::fullSceneCoverage() const
{
    return _fullSceneCoverage;
}
void TerrainMapView::setFullSceneCoverage(bool enabled)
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
QString TerrainMapView::meshDescription() const
{
    return _terrainReady ? tr("全国无高程地图 · 地面 2 个三角形 · 贴地采样 %1 × %1").arg(_meshGridSize) : QString();
}
void TerrainMapView::setLocalBuildings(const QJsonObject &geojson)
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
void TerrainMapView::setLocalVegetation(const QJsonObject &geojson)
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
void TerrainMapView::setOfflineScene(const QJsonObject &scene)
{
    _offlineScene = scene;
    clearScene();
    requestScene();
}
QString TerrainMapView::cityDatabase() const
{
    return _cityDatabase;
}

void TerrainMapView::setCityDatabase(const QString &path)
{
    if (_cityDatabase == path)
    {
        return;
    }
    const bool borderChanged = _cityDatabase.isEmpty() != path.isEmpty();
    _cityDatabase = path;
    emit cityDatabaseChanged();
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
bool TerrainMapView::loading() const
{
    return _loading;
}
bool TerrainMapView::terrainReady() const
{
    return _terrainReady;
}
bool TerrainMapView::flatTerrain() const
{
    return true;
}
QString TerrainMapView::errorText() const
{
    return _errorText;
}
double TerrainMapView::minimumAltitude() const
{
    return _minimumAltitude;
}
double TerrainMapView::maximumAltitude() const
{
    return _maximumAltitude;
}
bool TerrainMapView::imageryEnabled() const
{
    return _imageryEnabled;
}
void TerrainMapView::setImageryEnabled(bool enabled)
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
QString TerrainMapView::imageryMapType() const
{
    return _imageryMapType;
}
void TerrainMapView::setImageryMapType(const QString &mapType)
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
bool TerrainMapView::imageryLoading() const
{
    return _imageryLoading;
}
bool TerrainMapView::imageryReady() const
{
    return !_imageryImage.isNull();
}
QString TerrainMapView::imageryStatus() const
{
    return _imageryStatus;
}
void TerrainMapView::cancelImagery()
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
void TerrainMapView::requestImagery(bool reuseCurrentRequest)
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
    _imageryQuery = new TerrainImagery(this);
    connect(_imageryQuery.data(), &TerrainImagery::progress, this, [this, revision](int done, int total) {
        if (revision == _imageryRequestRevision)
        {
            _imageryStatus = tr("卫星影像 %1/%2").arg(done).arg(total);
            emit imageryStatusChanged();
        }
    });
    connect(_imageryQuery.data(), &TerrainImagery::completed, this,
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
QVector4D TerrainMapView::imageryTransform() const
{
    if (_imageryBounds.isEmpty() || !_meshCenter.isValid())
    {
        return QVector4D();
    }
    QPointF origin = TerrainImagery::project(_meshCenter);
    // 图集可跨越 ±180°，将地形原点移到图集所在的同一个世界周期。
    origin.rx() += std::round(_imageryBounds.center().x() - origin.x());
    return QVector4D((origin.x() - _imageryBounds.left()) / _imageryBounds.width(),
                     (origin.y() - _imageryBounds.top()) / _imageryBounds.height(),
                     1 / _imageryBounds.width(), 1 / _imageryBounds.height());
}
bool TerrainMapView::sceneEnabled() const
{
    return _sceneEnabled;
}
void TerrainMapView::setSceneEnabled(bool enabled)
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
bool TerrainMapView::sceneLoading() const
{
    return _sceneLoading;
}
QString TerrainMapView::sceneStatus() const
{
    return _sceneStatus;
}
QString TerrainMapView::sceneDetails() const
{
    return _sceneDetails;
}
QVariantList TerrainMapView::sceneLabels() const
{
    return _scene.labels.toVariantList();
}
QUrl TerrainMapView::sceneSourceUrl() const
{
    return _sceneSourceUrl;
}
void TerrainMapView::setSceneSourceUrl(const QUrl &url)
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
void TerrainMapView::cancelScene()
{
    _sceneViewTimer.stop();
    _sceneViewPending = false;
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

void TerrainMapView::adoptSceneMesh(const TerrainScene::Mesh &mesh, const QString &message, bool complete)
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
    if (complete && _sceneViewPending)
    {
        scheduleSceneViewUpdate();
    }
}
void TerrainMapView::clearScene()
{
    _cityViewRequested = false;
    _requestedCityTiles.clear();
    _requestedVisibleCityTiles.clear();
    _sceneReloadPending = true;
    _sceneMemoryCache = CachedScene();
    const bool hadLabels = !_scene.labels.isEmpty();
    _scene = TerrainScene::Mesh();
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

void TerrainMapView::configureSceneView(TerrainScene::Surface &surface) const
{
    if (_cityDatabase.isEmpty() || !_offlineScene.isEmpty() || !_terrainReady
        || width() <= 0 || height() <= 0 || !surface.center.isValid())
    {
        return;
    }
    surface.viewDependent = true;
    const float aspect = float(width() / height());
    const bool following = _followVehicle && _vehiclePositionAvailable && _focusCoordinate.isValid();
    const bool navigationFollowing = _terrainReady && _navigationCameraCoordinate.isValid();
    const bool smoothed = following && _motionReady && _presentedMeshRevision == _meshRevision;
    const QVector3D target = smoothed && !navigationFollowing ? _displayVehiclePosition : displayViewCenter();
    const float heading = smoothed ? _displayHeading
        : (std::isfinite(_vehicleHeading) ? std::remainder(_vehicleHeading, 360.0f) : 0);
    const float azimuth = std::isfinite(_azimuth) ? std::remainder(_azimuth, 360.0f) : 0;
    const float elevation = std::isfinite(_elevation) ? qBound(-85.0f, _elevation, 85.0f) : 0;
    const float distance = boundedFollowDistance(_followDistance, aspect);
    const FollowView view = followView(target, navigationFollowing ? _navigationCameraHeading : following ? heading : 0,
                                       azimuth, elevation, distance, navigationFollowing || following);
    const QVector3D right = QVector3D::crossProduct(view.forward, view.up).normalized();
    const float tangent = std::tan(qDegreesToRadians(FollowFieldOfView * 0.5f));
    // 视野随缩放自动扩展，但限制最远加载距离，避免近水平视线把任务扩展到地平线之外。
    const float loadRadius = navigationFollowing ? qBound(1500.0f, distance * 6, 20000.0f)
        : qBound(2000.0f, qMax(float(_spanMeters * 0.5), distance * 2.5f), 20000.0f);
    const float farDepth = loadRadius / std::sqrt(1 + tangent * tangent * (1 + aspect * aspect));
    const float nearDepth = cameraNearPlane((view.eye - target).length(), navigationFollowing);
    if (nearDepth >= farDepth)
    {
        return;
    }
    std::array<QVector3D, 8> corners;
    for (int depth = 0; depth < 2; ++depth)
    {
        const float range = depth == 0 ? nearDepth : farDepth;
        for (int y = 0; y < 2; ++y)
        {
            for (int x = 0; x < 2; ++x)
            {
                corners[depth * 4 + y * 2 + x] = view.eye + view.forward * range
                    + right * ((x * 2 - 1) * range * tangent * aspect)
                    + view.up * ((y * 2 - 1) * range * tangent);
            }
        }
    }
    // 将视锥裁到地面至 1000 m 建筑高度带，保留屋顶可见而地基在屏幕外的分块。
    // 同时检查十二条棱与两个水平面的交点，天空射线和地平线附近不需要除以近零斜率。
    const float groundY = float(-_baseAltitude);
    const float roofY = groundY + 1000;
    QVector<QPointF> points;
    for (const auto &corner : corners)
    {
        if (corner.y() >= groundY && corner.y() <= roofY)
        {
            points.append(QPointF(corner.x(), corner.z()));
        }
    }
    for (int first = 0; first < 8; ++first)
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            const int second = first ^ (1 << axis);
            if (second <= first)
            {
                continue;
            }
            const QVector3D delta = corners[second] - corners[first];
            if (std::abs(delta.y()) < 0.00001f)
            {
                continue;
            }
            for (int plane = 0; plane < 2; ++plane)
            {
                const float height = plane == 0 ? groundY : roofY;
                const float fraction = (height - corners[first].y()) / delta.y();
                if (fraction >= 0 && fraction <= 1)
                {
                    const QVector3D point = corners[first] + delta * fraction;
                    points.append(QPointF(point.x(), point.z()));
                }
            }
        }
    }
    const QPolygonF footprint = groundHull(std::move(points));
    if (footprint.isEmpty())
    {
        return;
    }
    QPainterPath visible;
    visible.addPolygon(footprint);
    visible.closeSubpath();
    constexpr double TileSpan = TerrainScene::CityTileSpanMeters;
    constexpr double Margin = TileSpan * 0.25;
    // 跟随导航时以人车为中心预取整圈分块：转向只改变视野方向，不改变请求范围，
    // 新朝向的分块已在场景中，不会再因为换方向而重新请求、撤块和补回。
    const double prefetchRadius = navigationFollowing ? qBound(1200.0, double(loadRadius), 2000.0) : 0.0;
    QPainterPath prefetch;
    QRectF bounds = footprint.boundingRect();
    if (prefetchRadius > 0)
    {
        bounds = bounds.united(QRectF(target.x() - prefetchRadius, target.z() - prefetchRadius,
                                      prefetchRadius * 2, prefetchRadius * 2));
        QPolygonF circle;
        circle.reserve(24);
        for (int index = 0; index < 24; ++index)
        {
            const double angle = 2.0 * M_PI * index / 24.0;
            circle.append(QPointF(target.x() + prefetchRadius * std::cos(angle),
                                  target.z() + prefetchRadius * std::sin(angle)));
        }
        prefetch.addPolygon(circle);
        prefetch.closeSubpath();
    }
    bounds = bounds.adjusted(-Margin, -Margin, Margin, Margin);
    const double longitudeScale = MetersPerDegree * std::cos(qDegreesToRadians(surface.center.latitude()));
    const double latitudeStep = TileSpan / MetersPerDegree;
    const int firstRow = int(std::floor(qMax(-80.0, surface.center.latitude() - bounds.bottom() / MetersPerDegree) / latitudeStep));
    const int lastRow = int(std::floor(qMin(80.0, surface.center.latitude() - bounds.top() / MetersPerDegree) / latitudeStep));
    for (int row = firstRow; row <= lastRow; ++row)
    {
        const double latitude = (row + 0.5) * latitudeStep;
        const double longitudeStep = latitudeStep / std::cos(qDegreesToRadians(latitude));
        const double west = qMax(-180.0, surface.center.longitude() + bounds.left() / longitudeScale);
        const double east = qMin(180.0, surface.center.longitude() + bounds.right() / longitudeScale);
        const int firstColumn = int(std::floor((west + 180) / longitudeStep));
        const int lastColumn = int(std::floor((east + 180) / longitudeStep));
        for (int column = firstColumn; column <= lastColumn; ++column)
        {
            const double longitude = -180 + (column + 0.5) * longitudeStep;
            const double x = (longitude - surface.center.longitude()) * longitudeScale;
            const double z = (surface.center.latitude() - latitude) * MetersPerDegree;
            const double halfWidth = longitudeStep * longitudeScale * 0.5;
            const QRectF tile(x - halfWidth, z - TileSpan * 0.5, halfWidth * 2, TileSpan);
            const bool inView = visible.intersects(tile);
            const bool prefetched = prefetchRadius > 0 && prefetch.intersects(tile);
            if (inView || prefetched || visible.intersects(tile.adjusted(-Margin, -Margin, Margin, Margin)))
            {
                const QPoint coordinate(column, row);
                surface.viewTiles.append(coordinate);
                if (inView)
                {
                    surface.visibleTileIds.insert(cityTileId(coordinate));
                }
            }
        }
    }
    const float focusDepth = view.forward.y() < -0.0001f
        ? qBound(nearDepth, (groundY - view.eye.y()) / view.forward.y(), farDepth) : farDepth * 0.5f;
    const QVector3D focus = view.eye + view.forward * focusDepth;
    surface.viewFocus = QGeoCoordinate(qBound(-80.0, surface.center.latitude() - focus.z() / MetersPerDegree, 80.0),
        std::remainder(surface.center.longitude() + focus.x() / longitudeScale, 360.0));
}

void TerrainMapView::scheduleSceneViewUpdate()
{
    // 节流而非不断重启定时器，持续拖动时也能补块；静止后不保持常驻轮询。
    if (_processingEnabled && _sceneEnabled && _terrainReady && !_cityDatabase.isEmpty() && _offlineScene.isEmpty()
        && !_sceneViewTimer.isActive())
    {
        _sceneViewTimer.start(120);
    }
}

void TerrainMapView::updateSceneView()
{
    if (!_processingEnabled || !_sceneEnabled || !_terrainReady || _renderFailed || _loading || _reloadTimer.isActive()
        || _cityDatabase.isEmpty() || !_offlineScene.isEmpty())
    {
        return;
    }
    TerrainScene::Surface surface;
    surface.center = _meshCenter;
    configureSceneView(surface);
    if (!surface.viewDependent)
    {
        return;
    }
    QSet<QString> desired;
    for (const auto &tile : surface.viewTiles)
    {
        desired.insert(cityTileId(tile));
    }
    // 刷新在途请求或撤块时都以最新镜头范围为准，转向过程中已显示的分块不会被提前移除。
    _desiredCityTiles = desired;
    QSet<QString> missing = desired;
    missing.subtract(_requestedCityTiles);
    if (_cityViewRequested && missing.isEmpty() && (_sceneLoading || !_sceneReloadPending))
    {
        // 在途请求已经覆盖当前镜头（转向、转头或缩小视野）时让它继续完成，
        // 不因可见集合变化取消任务；已完整加载的范围同样直接复用。
        _requestedVisibleCityTiles = surface.visibleTileIds;
        _sceneViewPending = false;
        return;
    }
    _sceneViewPending = !_cityViewRequested || desired != _requestedCityTiles
        || surface.visibleTileIds != _requestedVisibleCityTiles;
    if (!_sceneViewPending)
    {
        return;
    }
    if (_sceneLoading)
    {
        QSet<QString> shared = surface.visibleTileIds;
        shared.intersect(_requestedVisibleCityTiles);
        if (!shared.isEmpty() && shared.size() * 3 >= surface.visibleTileIds.size())
        {
            // 视野仍有三分之一重叠时让已有任务完成；高速行进本身会不断移动分块，
            // 频繁取消会让同一批道路反复重建，看起来就是持续刷新闪烁。
            return;
        }
        const qint64 elapsed = _sceneViewRequestClock.isValid() ? _sceneViewRequestClock.elapsed() : 500;
        if (elapsed < 500)
        {
            _sceneViewTimer.start(int(500 - elapsed));
            return;
        }
    }
    requestScene();
}

void TerrainMapView::requestScene(bool allowNetwork, bool forceRefresh, bool useMemoryCache)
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
        || (!_navigationCameraCoordinate.isValid() && !_cityDatabase.isEmpty()
            && _meshCenter.distanceTo(_center) > _meshSpanMeters * 0.25))
    {
        // 切城或更换 DEM 时，旧地形仍可显示，但不能据其原点查询新城市的地物。
        _sceneStatus = tr("等待当前位置的地形加载完成后读取本地地物");
        qDebug() << "[FullCity] scene deferred; requested center:" << _center << "mesh center:" << _meshCenter
                 << "terrain loading:" << _loading << "database:" << _cityDatabase;
        emit sceneStatusChanged();
        return;
    }
    TerrainScene::Surface surface;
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
    configureSceneView(surface);
    QSet<QString> requestedTiles;
    for (const auto &tile : surface.viewTiles)
    {
        requestedTiles.insert(cityTileId(tile));
    }
    const bool sameView = !surface.viewDependent || (_cityViewRequested && requestedTiles == _requestedCityTiles
        && surface.visibleTileIds == _requestedVisibleCityTiles);
    const auto &cached = _sceneMemoryCache;
    if (useMemoryCache && cached.mesh.valid && !_sceneReloadPending && sameView)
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
    _cityViewRequested = surface.viewDependent;
    _requestedCityTiles = requestedTiles;
    _requestedVisibleCityTiles = surface.visibleTileIds;
    _sceneViewRequestClock.start();
    if (surface.viewDependent)
    {
        qCDebug(lcTerrainPerformance) << "[TerrainPerformance] camera city request; visible tiles:" << surface.visibleTileIds.size()
                 << "prefetch tiles:" << surface.viewTiles.size() - surface.visibleTileIds.size()
                 << "focus:" << surface.viewFocus;
    }
    _sceneLoading = true;
    _sceneReloadPending = true;
    emit sceneStatusChanged();
    _sceneQuery->request(surface, _sceneSourceUrl, allowNetwork, forceRefresh);
}
void TerrainMapView::loadScene()
{
    // 周边地物只读取全市数据库或本地缓存，不再由界面触发联网下载。
    requestScene(false);
}
void TerrainMapView::refreshScene()
{
    // 显式刷新才清理分块缓存；普通拖动与恢复显示继续使用已有网格。
    clearScene();
    requestScene(false, true);
}
void TerrainMapView::cancelTerrainReload()
{
    // 平面生成没有异步高程请求，只需取消尚未触发的延迟重建。
    _reloadTimer.stop();
}
void TerrainMapView::reload()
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
void TerrainMapView::ensureTerrainCoverage()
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
QObject *TerrainMapView::vehicleIdentity() const
{
    return _vehicleIdentity.data();
}
void TerrainMapView::setVehicleIdentity(QObject *vehicle)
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
bool TerrainMapView::groundAlignmentEnabled() const
{
    return _groundAlignmentEnabled;
}
void TerrainMapView::setGroundAlignmentEnabled(bool enabled)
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
void TerrainMapView::clearHeightReference()
{
    _heightReferenceTimer.stop();
    _referenceGroundAltitude = std::numeric_limits<double>::quiet_NaN();
    _referenceRelativeAltitude = std::numeric_limits<double>::quiet_NaN();
    _referenceAltitudeOffset = std::numeric_limits<double>::quiet_NaN();
    emit vehicleHeightStatusChanged();
    schedulePresentation();
}
double TerrainMapView::groundAltitudeAt(const QGeoCoordinate &coordinate) const
{
    return terrainSurface().altitudeAt(coordinate);
}

SimulationTerrain TerrainMapView::terrainSurface() const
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
void TerrainMapView::updateHeightReference()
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
QString TerrainMapView::vehicleHeightStatus() const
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
double TerrainMapView::groundAltitudeAtCoordinate(const QGeoCoordinate &coordinate) const
{
    // 无高程地图的地面参考为零，并非实测海拔；未加载时仍返回无效值。
    return _terrainReady && coordinate.isValid() ? groundAltitudeAt(coordinate)
                                               : std::numeric_limits<double>::quiet_NaN();
}

QVector3D TerrainMapView::displayVehiclePosition() const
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
QVector3D TerrainMapView::displayViewCenter() const
{
    if (_terrainReady && _navigationCameraCoordinate.isValid())
    {
        // 瞄准人或车的主体高度，跟随镜头与地面保持距离，避免只盯住脚下路面。
        return scenePosition(_navigationCameraCoordinate, 1.5);
    }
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

QGeoCoordinate TerrainMapView::navigationCameraCoordinate() const
{
    return _navigationCameraCoordinate;
}

void TerrainMapView::setNavigationCameraCoordinate(const QGeoCoordinate &coordinate)
{
    setNavigationCameraPose(coordinate, _navigationCameraHeading);
}

float TerrainMapView::navigationCameraHeading() const
{
    return _navigationCameraHeading;
}

void TerrainMapView::presentNavigationFrame()
{
    if (!_processingEnabled || !_terrainReady || !_navigationCameraCoordinate.isValid())
    {
        return;
    }
    // 在动画帧内提交同一时刻的人车姿态与镜头，避免零间隔定时器让相机落后一帧。
    _presentationTimer.stop();
    synchronizePresentation();
}

void TerrainMapView::setNavigationCameraHeading(float heading)
{
    setNavigationCameraPose(_navigationCameraCoordinate, heading);
}

void TerrainMapView::setNavigationCameraPose(const QGeoCoordinate &coordinate, float heading)
{
    if (!std::isfinite(heading))
    {
        return;
    }
    const float bounded = std::remainder(heading, 360.0f);
    if (_navigationCameraCoordinate == coordinate && std::abs(_navigationCameraHeading - bounded) < 0.001f)
    {
        return;
    }
    // 一次提交位置与方向，避免每帧触发两轮相机通知、视锥调度与标注刷新。
    // 只改变观察目标，不逐帧切换浏览中心和地形原点。
    _navigationCameraCoordinate = coordinate;
    _navigationCameraHeading = bounded;
    if (_terrainReady && flatTerrain() && !_cityDatabase.isEmpty() && _offlineScene.isEmpty()
        && !_imageryEnabled && !_loading && !_reloadTimer.isActive()
        && coordinate.isValid() && _meshCenter.isValid() && _meshCenter.distanceTo(coordinate) > 2000)
    {
        // 长途导航保留双精度经纬度，显示原点每约两公里平移一次，避免百万米浮点坐标抖动。
        // 零高程平板形状不变；城市块、路线、标注与人车在同一帧换算到新原点，不重查地物。
        _meshCenter = QGeoCoordinate(coordinate.latitude(), coordinate.longitude());
        ++_meshRevision;
        emit terrainSurfaceChanged();
    }
    emit cameraChanged();
}

QVector3D TerrainMapView::scenePosition(const QGeoCoordinate &coordinate, double height) const
{
    if (!_terrainReady || !coordinate.isValid() || !std::isfinite(height))
    {
        return QVector3D();
    }
    const double ground = groundAltitudeAt(coordinate);
    return localPosition(coordinate, (std::isfinite(ground) ? ground : _baseAltitude) + height);
}

void TerrainMapView::panView(float fromX, float fromY, float toX, float toY)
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
    const bool navigationFollowing = _navigationCameraCoordinate.isValid();
    const FollowView view = followView(target, navigationFollowing ? _navigationCameraHeading : 0,
                                       _azimuth, _elevation, distance, navigationFollowing);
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

void TerrainMapView::finishPan()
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
float TerrainMapView::followDistance() const
{
    return _followDistance;
}
void TerrainMapView::setFollowDistance(float distance)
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
void TerrainMapView::resetCamera()
{
    ++_motionResetRevision;
    _azimuth = 0;
    _elevation = 0;
    const float aspect = width() > 0 && height() > 0 ? static_cast<float>(width() / height()) : 1.0f;
    _followDistance = boundedFollowDistance(DefaultFollowDistance, aspect);
    emit cameraChanged();
}
void TerrainMapView::reportRenderError()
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


void TerrainMapView::requestTerrain()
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

QVector3D TerrainMapView::localPosition(const QGeoCoordinate &coordinate, double altitude) const
{
    const double metersPerDegree = 111319.490793;
    return QVector3D(std::remainder(coordinate.longitude() - _meshCenter.longitude(), 360.0)
                         * metersPerDegree * std::cos(qDegreesToRadians(_meshCenter.latitude())),
                     altitude - _baseAltitude, -((coordinate.latitude() - _meshCenter.latitude()) * metersPerDegree));
}

void TerrainMapView::buildMesh(const QList<double> &heights,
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
    const double worldY = TerrainImagery::project(_meshCenter).y();
    const double longitudeScale = 111319.490793 * std::cos(qDegreesToRadians(_meshCenter.latitude()));
    // 显示平面额外承托边缘的完整城市分块；查询和仿真采样仍使用所选范围。
    const double visualSpan = _meshSpanMeters
        + (_cityDatabase.isEmpty() ? 0.0 : 2 * TerrainScene::CityTileSpanMeters);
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
            vertex.v = static_cast<float>(TerrainImagery::project(coordinate).y() - worldY);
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

QVariantMap TerrainMapView::coordinateAt(float x, float y, bool includeBuildings, bool includeVegetation) const
{
    QVariantMap result;
    result.insert(QStringLiteral("valid"), false);
    if (!_terrainReady || width() <= 0 || height() <= 0 || !std::isfinite(x) || !std::isfinite(y)
        || x < 0 || y < 0 || x > width() || y > height() || (_followVehicle && _vehiclePositionAvailable))
    {
        return result;
    }
    const float aspect = static_cast<float>(width() / height());
    const bool navigationFollowing = _navigationCameraCoordinate.isValid();
    const FollowView view = followView(displayViewCenter(), navigationFollowing ? _navigationCameraHeading : 0,
                                       _azimuth, _elevation, boundedFollowDistance(_followDistance, aspect), navigationFollowing);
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
    // 拾取使用与显示相同的地面变换，扩展区域仍能取得正确经纬度，拖动不会在旧平板边缘失效。
    intersect(_terrainVertices, _renderState.value(QStringLiteral("groundScale")).value<QVector3D>(),
              _renderState.value(QStringLiteral("groundPosition")).value<QVector3D>());
    if (includeBuildings && _sceneEnabled && _buildingsVisible)
    {
        intersect(_scene.layers[TerrainScene::Buildings]);
    }
    if (includeVegetation && _sceneEnabled && _vegetationVisible)
    {
        intersect(_scene.layers[TerrainScene::Vegetation]);
    }
    for (const auto &tile : _scene.tiles)
    {
        const QVector3D offset = localPosition(tile.center, 0);
        const QVector3D scale(std::cos(qDegreesToRadians(_meshCenter.latitude()))
            / std::cos(qDegreesToRadians(tile.center.latitude())), 1, 1);
        if (includeBuildings && _sceneEnabled && _buildingsVisible)
        {
            intersect(tile.mesh->layers[TerrainScene::Buildings], scale, offset);
        }
        if (includeVegetation && _sceneEnabled && _vegetationVisible)
        {
            intersect(tile.mesh->layers[TerrainScene::Vegetation], scale, offset);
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

QVariantMap TerrainMapView::screenPoint(double latitude, double longitude) const
{
    return screenPointAtHeight(latitude, longitude, 0.5);
}

QVariantMap TerrainMapView::screenPointAtHeight(double latitude, double longitude, double height) const
{
    QVariantMap point;
    point.insert(QStringLiteral("latitude"), latitude);
    point.insert(QStringLiteral("longitude"), longitude);
    point.insert(QStringLiteral("height"), height);
    QVariantList points;
    points.append(point);
    return screenPointsAtHeights(points).first().toMap();
}

QVariantList TerrainMapView::screenPointsAtHeights(const QVariantList &points) const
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

bool TerrainMapView::labelProjection(QMatrix4x4 &matrix) const
{
    if (!_terrainReady || width() <= 0 || height() <= 0 || (_followVehicle && _vehiclePositionAvailable))
    {
        return false;
    }
    const float aspect = float(width() / height());
    const float azimuth = std::isfinite(_azimuth) ? std::remainder(_azimuth, 360.0f) : 0;
    const float elevation = std::isfinite(_elevation) ? qBound(-85.0f, _elevation, 85.0f) : 0;
    // 标注投影、地面拾取和地物视锥必须使用与实际跟随镜头相同的朝向和环绕模式。
    const bool navigationFollowing = _navigationCameraCoordinate.isValid();
    const FollowView view = followView(displayViewCenter(), navigationFollowing ? _navigationCameraHeading : 0,
                                       azimuth, elevation, boundedFollowDistance(_followDistance, aspect), navigationFollowing);
    QMatrix4x4 camera;
    camera.lookAt(view.eye, view.eye + view.forward, view.up);
    QMatrix4x4 projection;
    projection.perspective(FollowFieldOfView, aspect, 0.1f, 100000.0f);
    matrix = projection * camera;
    return true;
}

void TerrainMapView::rebuildSceneLabelCache() const
{
    if (_labelSceneRevision == _sceneLabelRevision && _labelMeshRevision == _meshRevision)
    {
        return;
    }
    _sceneLabelCache.clear();
    _projectedLabelsValid = false;
    _labelSceneRevision = _sceneLabelRevision;
    _labelMeshRevision = _meshRevision;
    const SimulationTerrain surface = terrainSurface();
    const bool flat = flatTerrain();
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
        // 零高程视野可以超出原采样方形，直接使用零高程，既省采样也不遗漏远处已加载标注。
        const double ground = flat ? 0.0 : surface.altitudeAt(coordinate);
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
        label.layer = layer == QStringLiteral("buildings") ? TerrainScene::Buildings
            : layer == QStringLiteral("roads") ? TerrainScene::Roads
            : layer == QStringLiteral("green_areas") ? TerrainScene::Vegetation : -1;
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

QVariantList TerrainMapView::visibleSceneLabels(int limit) const
{
    QVariantList results;
    QMatrix4x4 projection;
    limit = qBound(0, limit, 256);
    if (!_sceneEnabled || limit == 0 || !labelProjection(projection))
    {
        return results;
    }
    rebuildSceneLabelCache();
    const QSizeF viewport(width(), height());
    const int visibleLayers = (_buildingsVisible ? 1 : 0) | (_roadsVisible ? 2 : 0) | (_vegetationVisible ? 4 : 0);
    if (_projectedLabelsValid && _projectedLabelMatrix == projection && _projectedLabelViewport == viewport
        && _projectedLabelLimit == limit && _projectedLabelLayers == visibleLayers)
    {
        // 加载状态通知可能重复请求同一画面；复用最多 256 个结果，不再逐一投影并构造 QVariantMap。
        return _projectedLabels;
    }
    results.reserve(qMin(qsizetype(limit), _sceneLabelCache.size()));
    for (const SceneLabel &label : _sceneLabelCache)
    {
        if ((label.layer == TerrainScene::Buildings && !_buildingsVisible)
            || (label.layer == TerrainScene::Roads && !_roadsVisible)
            || (label.layer == TerrainScene::Vegetation && !_vegetationVisible))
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
    _projectedLabelMatrix = projection;
    _projectedLabelViewport = viewport;
    _projectedLabelLimit = limit;
    _projectedLabelLayers = visibleLayers;
    _projectedLabels = results;
    _projectedLabelsValid = true;
    return results;
}
