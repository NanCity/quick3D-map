#pragma once

// 基于原三维实现移除任务和航线分支，保留地图地形、相机、影像与地物功能。

#include <QGeoCoordinate>
#include <QImage>
#include <QList>
#include <QMatrix4x4>
#include <QPointer>
#include <QQuickItem>
#include <QElapsedTimer>
#include <QHash>
#include <QQuaternion>
#include <QRectF>
#include <QSet>
#include <QSizeF>
#include <QString>
#include <QTimer>
#include <QVector>
#include <QVector3D>
#include <QVector4D>
#include <QVariantMap>
#include <QJsonObject>
#include "TerrainScene.h"
#include "SimulationTerrain.h"
#include "TerrainQuick3DGeometry.h"
#include <limits>

class TerrainImagery;

// 全国三维地图统一使用零高程平面，独立于二维地图的瓦片渲染器。
class TerrainMapView : public QQuickItem
{
    Q_OBJECT
    Q_PROPERTY(QGeoCoordinate center READ center WRITE setCenter NOTIFY centerChanged)
    Q_PROPERTY(QGeoCoordinate focusCoordinate READ focusCoordinate WRITE setFocusCoordinate NOTIFY focusCoordinateChanged)
    Q_PROPERTY(QGeoCoordinate navigationCameraCoordinate READ navigationCameraCoordinate WRITE setNavigationCameraCoordinate NOTIFY cameraChanged)
    Q_PROPERTY(float navigationCameraHeading READ navigationCameraHeading WRITE setNavigationCameraHeading NOTIFY cameraChanged)
    Q_PROPERTY(bool vehiclePositionAvailable MEMBER _vehiclePositionAvailable NOTIFY vehiclePositionAvailableChanged)
    Q_PROPERTY(bool followVehicle MEMBER _followVehicle NOTIFY cameraChanged)
    Q_PROPERTY(bool processingEnabled READ processingEnabled WRITE setProcessingEnabled NOTIFY processingEnabledChanged)
    Q_PROPERTY(double spanMeters READ spanMeters WRITE setSpanMeters NOTIFY spanMetersChanged)
    Q_PROPERTY(int gridSize READ gridSize WRITE setGridSize NOTIFY qualityChanged)
    Q_PROPERTY(int renderQuality READ renderQuality WRITE setRenderQuality NOTIFY renderQualityChanged)
    Q_PROPERTY(int imageryQuality READ imageryQuality WRITE setImageryQuality NOTIFY qualityChanged)
    Q_PROPERTY(bool detailedImagery READ detailedImagery WRITE setDetailedImagery NOTIFY qualityChanged)
    Q_PROPERTY(bool fullSceneCoverage READ fullSceneCoverage WRITE setFullSceneCoverage NOTIFY qualityChanged)
    Q_PROPERTY(QString meshDescription READ meshDescription NOTIFY statusChanged)
    Q_PROPERTY(float azimuth MEMBER _azimuth NOTIFY cameraChanged)
    Q_PROPERTY(float elevation MEMBER _elevation NOTIFY cameraChanged)
    Q_PROPERTY(float followDistance READ followDistance WRITE setFollowDistance NOTIFY cameraChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY statusChanged)
    Q_PROPERTY(bool terrainReady READ terrainReady NOTIFY statusChanged)
    Q_PROPERTY(bool flatTerrain READ flatTerrain NOTIFY statusChanged)
    Q_PROPERTY(QString errorText READ errorText NOTIFY statusChanged)
    Q_PROPERTY(double minimumAltitude READ minimumAltitude NOTIFY statusChanged)
    Q_PROPERTY(double maximumAltitude READ maximumAltitude NOTIFY statusChanged)
    Q_PROPERTY(bool imageryEnabled READ imageryEnabled WRITE setImageryEnabled NOTIFY imageryEnabledChanged)
    Q_PROPERTY(QString imageryMapType READ imageryMapType WRITE setImageryMapType NOTIFY imageryMapTypeChanged)
    Q_PROPERTY(bool imageryLoading READ imageryLoading NOTIFY imageryStatusChanged)
    Q_PROPERTY(bool imageryReady READ imageryReady NOTIFY imageryStatusChanged)
    Q_PROPERTY(QString imageryStatus READ imageryStatus NOTIFY imageryStatusChanged)
    Q_PROPERTY(bool sceneEnabled READ sceneEnabled WRITE setSceneEnabled NOTIFY sceneEnabledChanged)
    Q_PROPERTY(bool buildingsVisible MEMBER _buildingsVisible NOTIFY sceneLayersChanged)
    Q_PROPERTY(bool roadsVisible MEMBER _roadsVisible NOTIFY sceneLayersChanged)
    Q_PROPERTY(bool vegetationVisible MEMBER _vegetationVisible NOTIFY sceneLayersChanged)
    Q_PROPERTY(bool waterVisible MEMBER _waterVisible NOTIFY sceneLayersChanged)
    Q_PROPERTY(bool sceneLoading READ sceneLoading NOTIFY sceneStatusChanged)
    Q_PROPERTY(QString sceneStatus READ sceneStatus NOTIFY sceneStatusChanged)
    Q_PROPERTY(QString cityDatabase READ cityDatabase NOTIFY cityDatabaseChanged)
    Q_PROPERTY(QString sceneDetails READ sceneDetails NOTIFY sceneStatusChanged)
    Q_PROPERTY(QVariantList sceneLabels READ sceneLabels NOTIFY sceneLabelsChanged)
    Q_PROPERTY(QUrl sceneSourceUrl READ sceneSourceUrl WRITE setSceneSourceUrl NOTIFY sceneSourceUrlChanged)
    Q_PROPERTY(float vehicleHeading MEMBER _vehicleHeading NOTIFY vehicleAppearanceChanged)
    Q_PROPERTY(float vehicleRoll MEMBER _vehicleRoll NOTIFY vehicleAppearanceChanged)
    Q_PROPERTY(float vehiclePitch MEMBER _vehiclePitch NOTIFY vehicleAppearanceChanged)
    Q_PROPERTY(bool vehicleArmed MEMBER _vehicleArmed NOTIFY vehicleArmedChanged)
    Q_PROPERTY(bool replayActive MEMBER _replayActive NOTIFY vehicleAppearanceChanged)
    Q_PROPERTY(float vehicleMinimumPixelSize MEMBER _vehicleMinimumPixelSize NOTIFY vehicleAppearanceChanged)
    Q_PROPERTY(QObject *vehicleIdentity READ vehicleIdentity WRITE setVehicleIdentity NOTIFY vehicleIdentityChanged)
    Q_PROPERTY(bool vehicleGrounded MEMBER _vehicleGrounded NOTIFY vehicleHeightInputsChanged)
    Q_PROPERTY(double vehicleRelativeAltitude MEMBER _vehicleRelativeAltitude NOTIFY vehicleHeightInputsChanged)
    Q_PROPERTY(bool groundAlignmentEnabled READ groundAlignmentEnabled WRITE setGroundAlignmentEnabled NOTIFY groundAlignmentEnabledChanged)
    Q_PROPERTY(QString vehicleHeightStatus READ vehicleHeightStatus NOTIFY vehicleHeightStatusChanged)
    Q_PROPERTY(QVariantList flightPath READ flightPath WRITE setFlightPath NOTIFY flightPathChanged)
    Q_PROPERTY(QQuick3DGeometry *terrainGeometry READ terrainGeometry CONSTANT)
    Q_PROPERTY(QQuick3DGeometry *aircraftGeometry READ aircraftGeometry CONSTANT)
    Q_PROPERTY(QVariantList aircraftRotors READ aircraftRotors CONSTANT)
    Q_PROPERTY(QQuick3DGeometry *trackGeometry READ trackGeometry CONSTANT)
    Q_PROPERTY(QQuick3DTextureData *imageryTexture READ imageryTexture CONSTANT)
    Q_PROPERTY(QVariantList sceneChunks READ sceneChunks NOTIFY sceneChunksChanged)
    Q_PROPERTY(QAbstractItemModel *sceneChunkModel READ sceneChunkModel CONSTANT)
    Q_PROPERTY(QVariantMap renderState READ renderState NOTIFY renderStateChanged)

public:
    explicit TerrainMapView(QQuickItem *parent = nullptr);
    ~TerrainMapView() override;
    QQuick3DGeometry *terrainGeometry() const;
    QQuick3DGeometry *aircraftGeometry() const;
    QVariantList aircraftRotors() const;
    QQuick3DGeometry *trackGeometry() const;
    QQuick3DTextureData *imageryTexture() const;
    QVariantList sceneChunks() const;
    QAbstractItemModel *sceneChunkModel() const;
    QVariantMap renderState() const;

    QGeoCoordinate center() const;
    void setCenter(const QGeoCoordinate &center);
    QGeoCoordinate focusCoordinate() const;
    void setFocusCoordinate(const QGeoCoordinate &coordinate);
    QGeoCoordinate navigationCameraCoordinate() const;
    void setNavigationCameraCoordinate(const QGeoCoordinate &coordinate);
    float navigationCameraHeading() const;
    void setNavigationCameraHeading(float heading);
    Q_INVOKABLE void setNavigationCameraPose(const QGeoCoordinate &coordinate, float heading);
    Q_INVOKABLE void presentNavigationFrame();
    Q_INVOKABLE QVector3D scenePosition(const QGeoCoordinate &coordinate, double height = 0) const;
    QVariantList flightPath() const;
    void setFlightPath(const QVariantList &segments);
    bool processingEnabled() const;
    void setProcessingEnabled(bool enabled);
    double spanMeters() const;
    void setSpanMeters(double span);
    int gridSize() const;
    void setGridSize(int size);
    int renderQuality() const;
    void setRenderQuality(int quality);
    int imageryQuality() const;
    void setImageryQuality(int quality);
    bool detailedImagery() const;
    void setDetailedImagery(bool enabled);
    bool fullSceneCoverage() const;
    void setFullSceneCoverage(bool enabled);
    QString meshDescription() const;
    void setLocalBuildings(const QJsonObject &geojson);
    void setLocalVegetation(const QJsonObject &geojson);
    void setOfflineScene(const QJsonObject &scene);
    void setCityDatabase(const QString &path);
    QString cityDatabase() const;
    Q_INVOKABLE QVariantMap coordinateAt(float x, float y, bool includeBuildings = false, bool includeVegetation = false) const;
    Q_INVOKABLE QVariantMap screenPoint(double latitude, double longitude) const;
    Q_INVOKABLE QVariantMap screenPointAtHeight(double latitude, double longitude, double height) const;
    Q_INVOKABLE QVariantList screenPointsAtHeights(const QVariantList &points) const;
    Q_INVOKABLE QVariantList visibleSceneLabels(int limit = 256) const;
    QVariantList sceneLabels() const;
    bool loading() const;
    bool terrainReady() const;
    bool flatTerrain() const;
    QString errorText() const;
    double minimumAltitude() const;
    double maximumAltitude() const;
    bool imageryEnabled() const;
    void setImageryEnabled(bool enabled);
    QString imageryMapType() const;
    void setImageryMapType(const QString &mapType);
    bool imageryLoading() const;
    bool imageryReady() const;
    QString imageryStatus() const;
    bool sceneEnabled() const;
    void setSceneEnabled(bool enabled);
    bool sceneLoading() const;
    QString sceneStatus() const;
    QString sceneDetails() const;
    QUrl sceneSourceUrl() const;
    void setSceneSourceUrl(const QUrl &url);
    QObject *vehicleIdentity() const;
    void setVehicleIdentity(QObject *vehicle);
    bool groundAlignmentEnabled() const;
    void setGroundAlignmentEnabled(bool enabled);
    QString vehicleHeightStatus() const;
    float followDistance() const;
    void setFollowDistance(float distance);

    Q_INVOKABLE void reload();
    Q_INVOKABLE void resetCamera();
    Q_INVOKABLE void loadScene();
    Q_INVOKABLE void refreshScene();
    Q_INVOKABLE void panView(float fromX, float fromY, float toX, float toY);
    Q_INVOKABLE void finishPan();
    Q_INVOKABLE double groundAltitudeAtCoordinate(const QGeoCoordinate &coordinate) const;
    SimulationTerrain terrainSurface() const;

public slots:
    void reportRenderError();

signals:
    void centerChanged();
    void focusCoordinateChanged();
    void vehiclePositionAvailableChanged();
    void browseCenterRequested(const QGeoCoordinate &coordinate);
    void processingEnabledChanged();
    void spanMetersChanged();
    void qualityChanged();
    void renderQualityChanged();
    void cameraChanged();
    void statusChanged();
    void imageryEnabledChanged();
    void imageryMapTypeChanged();
    void imageryStatusChanged();
    void sceneEnabledChanged();
    void sceneLayersChanged();
    void sceneStatusChanged();
    void cityDatabaseChanged();
    void sceneLabelsChanged();
    void sceneSourceUrlChanged();
    void vehicleAppearanceChanged();
    void vehicleArmedChanged();
    void vehicleIdentityChanged();
    void vehicleHeightInputsChanged();
    void groundAlignmentEnabledChanged();
    void terrainSurfaceChanged();
    void vehicleHeightStatusChanged();
    void flightPathChanged();
    void sceneChunksChanged();
    void renderStateChanged();

private:
    using Vertex = TerrainScene::Vertex;
    void schedulePresentation();
    void synchronizePresentation();
    void rebuildSceneChunks();
    void rebuildTrackGeometry();
    bool labelProjection(QMatrix4x4 &matrix) const;
    void rebuildSceneLabelCache() const;
    bool updateVehicleMotion(bool showAircraft, const QVector3D &position, float heading);
    void cancelTerrainReload();
    void requestTerrain();
    void ensureTerrainCoverage();
    QVector3D displayVehiclePosition() const;
    QVector3D displayViewCenter() const;
    double groundAltitudeAt(const QGeoCoordinate &coordinate) const;
    void updateHeightReference();
    void clearHeightReference();
    void cancelImagery();
    void requestImagery(bool reuseCurrentRequest = false);
    QVector4D imageryTransform() const;
    void requestScene(bool allowNetwork = false, bool forceRefresh = false, bool useMemoryCache = false);
    void configureSceneView(TerrainScene::Surface &surface) const;
    void scheduleSceneViewUpdate();
    void updateSceneView();
    void adoptSceneMesh(const TerrainScene::Mesh &mesh, const QString &message, bool complete);
    void cancelScene();
    void clearScene();
    void buildMesh(const QList<double> &heights,
                   const QGeoCoordinate &sampleCenter, double sampleSpan, int sampleGridSize);
    QVector3D localPosition(const QGeoCoordinate &coordinate, double altitude) const;

    QGeoCoordinate _center;
    QGeoCoordinate _focusCoordinate;
    QGeoCoordinate _navigationCameraCoordinate;
    float _navigationCameraHeading = 0;
    QVariantList _flightPath;
    quint64 _flightPathRevision = 0;
    bool _vehiclePositionAvailable = false;
    bool _followVehicle = true;
    QGeoCoordinate _meshCenter;
    QGeoCoordinate _requestCenter;
    QPointer<TerrainImagery> _imageryQuery;
    QTimer _reloadTimer;
    QTimer _imageryReloadTimer;
    QTimer _sceneViewTimer;
    QElapsedTimer _sceneViewRequestClock;
    QSet<QString> _requestedCityTiles;
    QSet<QString> _requestedVisibleCityTiles;
    // 当前镜头仍需要的分块；转向后旧分块先按它保留，避免重新请求和撤块造成闪烁。
    QSet<QString> _desiredCityTiles;
    bool _cityViewRequested = false;
    bool _sceneViewPending = false;
    quint64 _meshRevision = 0;
    quint64 _motionResetRevision = 0;
    bool _processingEnabled = false;
    bool _loading = false;
    bool _terrainReady = false;
    bool _terrainReloadPending = true;
    bool _renderFailed = false;
    double _spanMeters = 8000;
    double _meshSpanMeters = 8000;
    int _gridSize = 33;
    int _renderQuality = 0;
    int _meshGridSize = 33;
    int _imageryQuality = 0;
    bool _detailedImagery = false;
    bool _fullSceneCoverage = false;
    QGeoCoordinate _detailCenter;
    double _detailSpan = 0;
    QJsonObject _localBuildings;
    QJsonObject _localVegetation;
    QJsonObject _offlineScene;
    QString _cityDatabase;
    double _minimumAltitude = 0;
    double _maximumAltitude = 0;
    double _baseAltitude = 0;
    float _azimuth = 0;
    float _elevation = 0;
    float _followDistance = 12;
    QString _errorText;
    QVector<Vertex> _terrainVertices;
    QList<double> _meshHeights;
    QImage _imageryImage;
    QRectF _imageryBounds;
    quint64 _imageryRequestRevision = 0;
    quint64 _imageryRevision = 0;
    // 三维默认只加载平面与地物网格，不请求卫星瓦片。
    bool _imageryEnabled = false;
    bool _imageryLoading = false;
    bool _imageryReloadPending = true;
    QString _imageryMapType;
    QString _imageryStatus;
    TerrainScene *_sceneQuery = nullptr;
    TerrainScene::Mesh _scene;
    struct CachedScene
    {
        TerrainScene::Mesh mesh;
        QString status;
        QString details;
    };
    CachedScene _sceneMemoryCache;
    quint64 _sceneRevision = 0;
    quint64 _sceneLabelRevision = 0;
    struct SceneLabel
    {
        QVariantMap properties;
        QVector3D position;
        int layer = -1;
        int priority = 2;
    };
    mutable QVector<SceneLabel> _sceneLabelCache;
    mutable quint64 _labelSceneRevision = std::numeric_limits<quint64>::max();
    mutable quint64 _labelMeshRevision = std::numeric_limits<quint64>::max();
    mutable bool _projectedLabelsValid = false;
    mutable QMatrix4x4 _projectedLabelMatrix;
    mutable QSizeF _projectedLabelViewport;
    mutable int _projectedLabelLimit = 0;
    mutable int _projectedLabelLayers = 0;
    mutable QVariantList _projectedLabels;
    bool _sceneEnabled = true;
    bool _sceneLoading = false;
    bool _sceneReloadPending = true;
    bool _buildingsVisible = true;
    bool _roadsVisible = true;
    bool _vegetationVisible = true;
    bool _waterVisible = true;
    QString _sceneStatus;
    QString _sceneDetails;
    QUrl _sceneSourceUrl;
    float _vehicleHeading = 0;
    float _vehicleRoll = 0;
    float _vehiclePitch = 0;
    bool _vehicleArmed = false;
    bool _replayActive = false;
    float _vehicleMinimumPixelSize = 0;
    QPointer<QObject> _vehicleIdentity;
    QTimer _heightReferenceTimer;
    bool _vehicleGrounded = false;
    bool _groundAlignmentEnabled = true;
    double _vehicleRelativeAltitude = std::numeric_limits<double>::quiet_NaN();
    double _referenceGroundAltitude = std::numeric_limits<double>::quiet_NaN();
    double _referenceRelativeAltitude = std::numeric_limits<double>::quiet_NaN();
    double _referenceAltitudeOffset = std::numeric_limits<double>::quiet_NaN();
    TerrainQuick3DGeometry *_terrainGeometry = nullptr;
    TerrainQuick3DGeometry *_aircraftGeometry = nullptr;
    TerrainQuick3DGeometry *_trackGeometry = nullptr;
    TerrainQuick3DTexture *_imageryTexture = nullptr;
    QHash<QString, TerrainQuick3DGeometry *> _chunkGeometries;
    TerrainSceneChunkModel *_sceneChunkModel = nullptr;
    QVariantList _sceneChunks;
    QGeoCoordinate _sceneChunkOrigin;
    double _sceneChunkBaseAltitude = 0;
    bool _sceneChunksPending = false;
    QVariantMap _renderState;
    QTimer _presentationTimer;
    quint64 _presentedMeshRevision = std::numeric_limits<quint64>::max();
    quint64 _presentedSceneRevision = std::numeric_limits<quint64>::max();
    quint64 _presentedImageRevision = std::numeric_limits<quint64>::max();
    quint64 _presentedTrackRevision = std::numeric_limits<quint64>::max();
    quint64 _presentedMotionResetRevision = std::numeric_limits<quint64>::max();
    QVector<Vertex> _aircraftVertices;
    QVariantList _aircraftRotors;
    QElapsedTimer _propellerClock;
    QElapsedTimer _motionClock;
    QVector3D _displayVehiclePosition;
    float _displayHeading = 0;
    bool _motionReady = false;
    bool _motionPending = false;
};
