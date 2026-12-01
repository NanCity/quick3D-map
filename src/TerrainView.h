#pragma once
#include "map/ACFLyTerrainView.h"
#include <QJsonArray>
#include <QVariantList>
#include <QStringList>
#include <atomic>
#include <memory>

// 为独立窗口提供数据入口和属性别名，地图核心已移除任务与航线分支。
class TerrainView : public ACFLyTerrainView
{
    Q_OBJECT
    Q_PROPERTY(float viewDistance READ followDistance WRITE setFollowDistance NOTIFY viewDistanceChanged)
    Q_PROPERTY(QString hgtDirectory READ hgtDirectory WRITE setHgtDirectory NOTIFY dataSourceChanged)
    Q_PROPERTY(QUrl terrainServiceUrl READ terrainServiceUrl WRITE setTerrainServiceUrl NOTIFY dataSourceChanged)
    Q_PROPERTY(QString errorText READ errorText NOTIFY originalStatusChanged)
    Q_PROPERTY(QString editingStatus READ editingStatus NOTIFY editingStatusChanged)
    Q_PROPERTY(bool fullCityEnabled READ fullCityEnabled NOTIFY fullCityChanged)
    Q_PROPERTY(bool fullCityLoading READ fullCityLoading NOTIFY fullCityChanged)
    Q_PROPERTY(bool fullCityOptionsLoading READ fullCityOptionsLoading NOTIFY fullCityChanged)
    Q_PROPERTY(int fullCityIndex READ fullCityIndex NOTIFY fullCityChanged)
    Q_PROPERTY(QString fullCityStatus READ fullCityStatus NOTIFY fullCityChanged)
    Q_PROPERTY(QVariantList fullCityOptions READ fullCityOptions NOTIFY fullCityOptionsChanged)
public:
    explicit TerrainView(QQuickItem *parent = nullptr);
    ~TerrainView() override;
    QString hgtDirectory() const;
    void setHgtDirectory(const QString &directory);
    QUrl terrainServiceUrl() const;
    void setTerrainServiceUrl(const QUrl &url);
    QString errorText() const;
    Q_INVOKABLE void resetCamera();
    bool fullCityEnabled() const;
    bool fullCityLoading() const;
    bool fullCityOptionsLoading() const;
    int fullCityIndex() const;
    QString fullCityStatus() const;
    QVariantList fullCityOptions() const;
    Q_INVOKABLE void refreshFullCityOptions();
    Q_INVOKABLE void loadSurroundingData();
    Q_INVOKABLE void loadFullCity(int index, bool chooseFile = false);
    Q_INVOKABLE void closeFullCity();
    Q_INVOKABLE void locatePlace(double latitude, double longitude, const QStringList &regions);
    Q_INVOKABLE void cancelCityLocation();
    QString editingStatus() const;
signals:
    void fullCityChanged();
    void fullCityOptionsChanged();
    void viewDistanceChanged();
    void dataSourceChanged();
    void originalStatusChanged();
    void editingStatusChanged();
private:
    void configureCityTerrainDirectory();
    void beginFullCityLoad(int index, bool chooseFile, const QGeoCoordinate &requestedCenter);
    void deactivateFullCity(bool restoreView);
    void setEditingStatus(const QString &message);
    QString _hgtDirectory;
    QUrl _terrainServiceUrl;
    QString _editingStatus;
    bool _fullCityEnabled = false;
    bool _fullCityLoading = false;
    bool _fullCityOptionsLoading = false;
    quint64 _cityLoadRevision = 0;
    std::shared_ptr<std::atomic_bool> _surroundingsCancelled;
    int _fullCityIndex = 0;
    QString _fullCityStatus;
    QString _fullCityPath;
    QVariantList _fullCityOptions;
    QGeoCoordinate _previousSceneCenter;
    double _previousSceneSpan = 3000;
    float _previousSceneDistance = 12;
    float _previousSceneElevation = 0;
    float _previousSceneAzimuth = 0;
    bool _previousSceneEnabled = true;
};
