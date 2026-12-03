#pragma once

#include "TerrainSceneCache.h"
#include <QByteArray>
#include <QGeoCoordinate>
#include <QJsonObject>
#include <QJsonArray>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QPoint>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QVector>
#include <atomic>
#include <memory>

class QNetworkReply;
class QJsonObject;
struct TerrainRenderData;

// 轻量地物采用真实矢量位置，工作线程生成几何，GUI 和渲染线程只接收不可变快照。
class TerrainScene : public QObject
{
    Q_OBJECT

public:
    // 面状绿地必须低于路面；树木和建筑仍按各自的真实网格参与深度遮挡。
    static constexpr double LandCoverOffset = 0.005;
    // 道路和河流贴地层仅用于显示；偏移必须小于机模与航迹间隙，避免盖住机底。
    static constexpr double GroundOverlayOffset = 0.01;
    static constexpr double VehicleGroundClearance = 0.02;
    static constexpr double CityTileSpanMeters = 2000.0;
    static_assert(LandCoverOffset > 0 && LandCoverOffset < GroundOverlayOffset,
                  "Land cover must stay above ground and below roads");
    static_assert(GroundOverlayOffset < VehicleGroundClearance, "Ground overlay must stay below vehicle clearance");

    struct Vertex
    {
        float x, y, z;
        float r, g, b;
        float u = 0;
        float v = 0;
        float lighting = 1;
        float imagery = 0;
        int rotorIndex = -1;
        float rotorPivotX = 0;
        float rotorPivotZ = 0;
    };
    struct Surface
    {
        QGeoCoordinate center;
        double span = 0;
        double baseAltitude = 0;
        int gridSize = 0;
        QList<double> heights;
        QJsonObject localBuildings;
        QJsonObject localVegetation;
        QJsonObject offlineScene;
        QString cityDatabase;
        bool fullCoverage = false;
        bool flatTerrain = false;
        QSet<QString> retainedTileKeys;
        // 相机选择使用全球分块的列、行编号；空列表表示当前视野没有可加载地物。
        bool viewDependent = false;
        QVector<QPoint> viewTiles;
        QSet<QString> visibleTileIds;
        QGeoCoordinate viewFocus;
    };
    enum Layer
    {
        Buildings,
        Roads,
        Vegetation,
        Water,
        Waterways,
        LayerCount
    };
    struct Mesh;
    struct Tile
    {
        QString key;
        QGeoCoordinate center;
        std::shared_ptr<const Mesh> mesh;
    };
    struct Mesh
    {
        QVector<Vertex> layers[LayerCount];
        // 城市块在后台转换并拆成有界上传批次，原始顶点继续供拾取和碰撞查询使用。
        QVector<std::shared_ptr<const TerrainRenderData>> renderLayers[LayerCount];
        // 城市平面分块保留各自的地理原点，拖动时只更新模型变换，不改写顶点。
        QVector<Tile> tiles;
        QJsonArray labels;
        int buildings = 0;
        int estimatedBuildings = 0;
        int roads = 0;
        int trees = 0;
        int symbolicTrees = 0;
        int localTrees = 0;
        int localCrowns = 0;
        int localForests = 0;
        int localForestTrees = 0;
        int areas = 0;
        int waterAreas = 0;
        int waterways = 0;
        bool legacyWaterData = false;
        int skipped = 0;
        bool valid = false;
        bool limited = false;
        QString error;
    };

    explicit TerrainScene(QObject *parent = nullptr);
    ~TerrainScene() override;
    void request(const Surface &surface, const QUrl &endpoint, bool allowNetwork, bool forceRefresh = false);
    void cancel();
    static QVector<Vertex> aircraft();

signals:
    void statusChanged(const QString &message);
    void updated(const TerrainScene::Mesh &mesh, const QString &message);
    void completed(const TerrainScene::Mesh &mesh, const QString &message);

private:
    struct CityTileCache;
    struct CityTileProgress;
    static Mesh buildCityTiles(const Surface &surface, const QString &sourceKey,
                               const std::shared_ptr<CityTileCache> &cache,
                               const std::shared_ptr<std::atomic_bool> &cancelled,
                               const std::shared_ptr<CityTileProgress> &progress);
    struct Request
    {
        Surface surface;
        QUrl endpoint;
        TerrainSceneCache::Region area;
        TerrainSceneCache::Region downloadArea;
        TerrainSceneCache::Region legacyArea;
        QString legacyPath;
        QString query;
        QString notice;
        bool allowNetwork = false;
    };
    struct BuildResult
    {
        Mesh mesh;
        QString cacheLabel;
        QString cacheError;
        bool partial = false;
        bool needsNetwork = false;
        bool validResponse = false;
        bool saved = false;
    };
    void abortNetwork();
    void startCache(const Request &request, quint64 revision);
    void startNetwork(const Request &request, quint64 revision);
    void startBuild(const QByteArray &data, const Request &request, quint64 revision);
    void fallbackToCache(const Request &request, quint64 revision, const QString &notice);
    void publish(const BuildResult &result, const QString &notice, bool complete = true);
    static Mesh build(const QJsonObject &root, const Surface &surface,
                      const std::shared_ptr<std::atomic_bool> &cancelled);
    QNetworkAccessManager _network;
    QPointer<QNetworkReply> _reply;
    QTimer _timeout;
    QByteArray _response;
    Request _activeRequest;
    quint64 _revision = 0;
    std::shared_ptr<std::atomic_bool> _cancelled;
    std::shared_ptr<CityTileCache> _cityTileCache;
    std::shared_ptr<CityTileProgress> _cityTileProgress;
    QTimer _cityTileProgressTimer;
};
