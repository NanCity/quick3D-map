#include "TerrainView.h"
#include "CityDataPaths.h"
#include "map/CityVectorData.h"

#include <QDebug>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QtConcurrent>
#include <QtMath>
#include <algorithm>
#include <cmath>

namespace
{
bool hasSurroundingFeatures(const QString &path, const QGeoCoordinate &center, double span)
{
    if (!QFileInfo(path).isFile())
    {
        return false;
    }
    bool found = false;
    const QString connection = QStringLiteral("CityCoverage-") + QUuid::createUuid().toString();
    {
        // 每个后台查询独享只读连接；先销毁查询和句柄，再移除连接。
        QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
        database.setDatabaseName(path);
        database.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        if (database.open())
        {
            const double north = span * 0.5 / 111319.490793;
            const double east = north / std::cos(qDegreesToRadians(center.latitude()));
            QSqlQuery query(database);
            query.prepare(QStringLiteral("SELECT 1 FROM feature_bounds "
                "WHERE min_lon<=? AND max_lon>=? AND min_lat<=? AND max_lat>=? LIMIT 1"));
            query.addBindValue(center.longitude() + east);
            query.addBindValue(center.longitude() - east);
            query.addBindValue(center.latitude() + north);
            query.addBindValue(center.latitude() - north);
            found = query.exec() && query.next();
            if (query.lastError().isValid())
            {
                qWarning() << "[FullCity] coverage query failed:" << path << query.lastError().text();
            }
        }
    }
    QSqlDatabase::removeDatabase(connection);
    return found;
}
}

bool TerrainView::fullCityEnabled() const
{
    return _fullCityEnabled;
}

void TerrainView::configureCityTerrainDirectory()
{
    // 全国地图已统一为平面，不能再发现旧 HGT 目录或恢复其高程来源。
    setProperty("cityFallbackHgtDirectory", QString());
}

bool TerrainView::fullCityLoading() const
{
    return _fullCityLoading;
}

bool TerrainView::fullCityOptionsLoading() const
{
    return _fullCityOptionsLoading;
}

int TerrainView::fullCityIndex() const
{
    return _fullCityIndex;
}

QString TerrainView::fullCityStatus() const
{
    return _fullCityStatus;
}

QVariantList TerrainView::fullCityOptions() const
{
    return _fullCityOptions;
}

void TerrainView::refreshFullCityOptions()
{
    if (_fullCityOptionsLoading)
    {
        return;
    }
    _fullCityOptionsLoading = true;
    emit fullCityChanged();
    const QString oldPath = !_fullCityPath.isEmpty() ? _fullCityPath
        : (_fullCityIndex >= 0 && _fullCityIndex < _fullCityOptions.size()
            ? _fullCityOptions[_fullCityIndex].toMap().value(QStringLiteral("path")).toString() : QString());
    auto *watcher = new QFutureWatcher<QVariantMap>(this);
    connect(watcher, &QFutureWatcher<QVariantMap>::finished, this, [this, watcher, oldPath]() {
        const QVariantMap scan = watcher->result();
        watcher->deleteLater();
        _fullCityOptionsLoading = false;
        _fullCityOptions = scan.value(QStringLiteral("options")).toList();
        const QString selectedPath = _fullCityPath.isEmpty() ? oldPath : _fullCityPath;
        _fullCityIndex = -1;
        for (int i = 0; i < _fullCityOptions.size(); ++i)
        {
            if (_fullCityOptions[i].toMap().value(QStringLiteral("path")).toString() == selectedPath)
            {
                _fullCityIndex = i;
                break;
            }
        }
        const QString cityRoot = scan.value(QStringLiteral("root")).toString();
        const int count = scan.value(QStringLiteral("count")).toInt();
        if (!_fullCityEnabled && !_fullCityLoading)
        {
            _fullCityStatus = cityRoot.isEmpty() ? tr("未找到城市数据目录，可手动选择 features.mvt.sqlite")
                : tr("已发现 %1 个城市数据库").arg(count);
        }
        qDebug() << "[TerrainPerformance] city scan; databases:" << count
                 << "elapsed ms:" << scan.value(QStringLiteral("elapsed")) << "root:" << cityRoot;
        emit fullCityOptionsChanged();
        emit fullCityChanged();
    });
    // 文件系统遍历、JSON 解析及排序全部放到后台，首次进入三维页面不阻塞界面线程。
    watcher->setFuture(QtConcurrent::run([]() {
        QElapsedTimer elapsed;
        elapsed.start();
        QVariantList options;
        const QString pilotRoot = CityDataPaths::findDirectory(QStringLiteral("exports/full-city-data"));
        for (int index = 0; index < 2; ++index)
        {
            const QString slug = index == 0 ? QStringLiteral("shanghai") : QStringLiteral("nanjing");
            QVariantMap item;
            item.insert(QStringLiteral("name"), index == 0 ? tr("上海市") : tr("南京市"));
            item.insert(QStringLiteral("label"), (index == 0 ? tr("上海市") : tr("南京市")) + tr(" · 已有数据"));
            const QString path = pilotRoot.isEmpty() ? QString() : CityVectorData::indexPath(QDir(pilotRoot).filePath(slug));
            if (path.isEmpty())
            {
                continue;
            }
            item.insert(QStringLiteral("path"), path);
            item.insert(QStringLiteral("latitude"), index == 0 ? 31.2368 : 32.0417);
            item.insert(QStringLiteral("longitude"), index == 0 ? 121.5025 : 118.7841);
            options.append(item);
        }
        const QString cityRoot = CityDataPaths::findDirectory(QStringLiteral("exports/china-city-data/databases"));
        const QString previewRoot = CityDataPaths::findDirectory(QStringLiteral("exports/geofabrik-city-data/databases"));
        const QStringList databaseRoots = {cityRoot, previewRoot};
        QVariantList converted;
        int skipped = 0;
        for (const QString &databaseRoot : databaseRoots)
        {
            if (databaseRoot.isEmpty())
            {
                continue;
            }
            const QDir root(databaseRoot);
            for (const QFileInfo &directory : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
            {
                const QString database = CityVectorData::indexPath(directory.absoluteFilePath());
                QFile metadataFile(QDir(directory.absoluteFilePath()).filePath(QStringLiteral("metadata.json")));
                if (!QFileInfo(database).isFile() || !metadataFile.open(QIODevice::ReadOnly) || metadataFile.size() > 1024 * 1024)
                {
                    ++skipped;
                    continue;
                }
                const QJsonObject metadata = QJsonDocument::fromJson(metadataFile.readAll()).object();
                const QJsonArray center = metadata.value(QStringLiteral("center")).toArray();
                const QString name = metadata.value(QStringLiteral("name")).toString();
                if (name.isEmpty() || center.size() != 2 || !center[0].isDouble() || !center[1].isDouble()
                    || !QGeoCoordinate(center[1].toDouble(), center[0].toDouble()).isValid())
                {
                    qWarning() << "[FullCity] invalid metadata:" << metadataFile.fileName();
                    ++skipped;
                    continue;
                }
                QVariantMap item;
                item.insert(QStringLiteral("name"), name);
                item.insert(QStringLiteral("label"), name + QStringLiteral(" · ") + directory.fileName());
                item.insert(QStringLiteral("path"), database);
                item.insert(QStringLiteral("flatTerrain"), true);
                item.insert(QStringLiteral("latitude"), center[1].toDouble());
                item.insert(QStringLiteral("longitude"), center[0].toDouble());
                converted.append(item);
            }
        }
        std::sort(converted.begin(), converted.end(), [](const QVariant &a, const QVariant &b) {
            return a.toMap().value(QStringLiteral("name")).toString().localeAwareCompare(
                b.toMap().value(QStringLiteral("name")).toString()) < 0;
        });
        options.append(converted);
        QVariantMap scan;
        scan.insert(QStringLiteral("options"), options);
        scan.insert(QStringLiteral("root"), cityRoot);
        scan.insert(QStringLiteral("count"), converted.size());
        scan.insert(QStringLiteral("skipped"), skipped);
        scan.insert(QStringLiteral("elapsed"), elapsed.elapsed());
        return scan;
    }));
}

void TerrainView::loadFullCity(int index, bool chooseFile)
{
    beginFullCityLoad(index, chooseFile, QGeoCoordinate());
}

void TerrainView::loadSurroundingData()
{
    const QGeoCoordinate requestedCenter = center();
    if (!processingEnabled() || !requestedCenter.isValid() || qAbs(requestedCenter.latitude()) > 80
        || _fullCityOptionsLoading || _fullCityLoading)
    {
        return;
    }
    cancelCityLocation();
    const quint64 revision = _cityLoadRevision;
    const double requestedSpan = spanMeters();
    QVariantList options = _fullCityOptions;
    const QString currentPath = _fullCityPath;
    // 所有城市共用零高程平面，自动匹配也可直接使用原来的无高程预览库。
    if (_fullCityEnabled && !currentPath.isEmpty()
        && std::none_of(options.cbegin(), options.cend(), [currentPath](const QVariant &value) {
            return value.toMap().value(QStringLiteral("path")).toString() == currentPath;
        }))
    {
        // 手选库未必出现在扫描列表中，恢复三维时也应优先检查当前已用的数据源。
        QVariantMap current;
        current.insert(QStringLiteral("path"), currentPath);
        current.insert(QStringLiteral("name"), QFileInfo(currentPath).dir().dirName());
        current.insert(QStringLiteral("latitude"), requestedCenter.latitude());
        current.insert(QStringLiteral("longitude"), requestedCenter.longitude());
        options.prepend(current);
    }
    const auto cancelled = std::make_shared<std::atomic_bool>(false);
    _surroundingsCancelled = cancelled;
    _fullCityLoading = true;
    _fullCityStatus = tr("正在按当前经纬度匹配周边本地数据…");
    emit fullCityChanged();
    auto *watcher = new QFutureWatcher<QVariantMap>(this);
    connect(watcher, &QFutureWatcher<QVariantMap>::finished, this,
            [this, watcher, revision, requestedCenter, requestedSpan]() {
        const QVariantMap match = watcher->result();
        watcher->deleteLater();
        if (revision != _cityLoadRevision || !processingEnabled())
        {
            return;
        }
        _surroundingsCancelled.reset();
        _fullCityLoading = false;
        if (requestedCenter.distanceTo(center()) > spanMeters() * 0.25
            || !qFuzzyCompare(requestedSpan, spanMeters()))
        {
            // 匹配期间地图已移出原范围时，改查最新中心，不回写旧坐标或退出飞机跟随。
            loadSurroundingData();
            return;
        }
        const QString path = match.value(QStringLiteral("path")).toString();
        if (path.isEmpty())
        {
            if (_fullCityEnabled)
            {
                deactivateFullCity(false);
            }
            _fullCityStatus = tr("当前位置附近没有已下载的城市地物，继续显示当前位置的零高程平面。");
        }
        else
        {
            if (!_fullCityEnabled)
            {
                _previousSceneCenter = center();
                _previousSceneSpan = spanMeters();
                _previousSceneDistance = followDistance();
                _previousSceneElevation = property("elevation").toFloat();
                _previousSceneAzimuth = property("azimuth").toFloat();
                _previousSceneEnabled = sceneEnabled();
            }
            _fullCityEnabled = true;
            _fullCityPath = path;
            _fullCityIndex = -1;
            for (int index = 0; index < _fullCityOptions.size(); ++index)
            {
                if (_fullCityOptions[index].toMap().value(QStringLiteral("path")).toString() == path)
                {
                    _fullCityIndex = index;
                    break;
                }
            }
            _fullCityStatus = tr("%1 · 已按当前经纬度加载周边数据\n数据库：%2\n全国无高程地图：地面统一为零，建筑高度保留。")
                .arg(match.value(QStringLiteral("name")).toString(), QDir::toNativeSeparators(path));
            // 只切换地物来源；已有平面、观察距离、相机姿态和跟随模式都继续使用。
            setCityDatabase(path);
            setSceneEnabled(true);
        }
        emit fullCityChanged();
        qDebug() << "[FullCity] surrounding data selected; center:" << requestedCenter << "database:" << path;
    });
    watcher->setFuture(QtConcurrent::run([options, currentPath, requestedCenter, requestedSpan, cancelled]() {
        QVariantList candidates = options;
        std::stable_sort(candidates.begin(), candidates.end(), [currentPath, requestedCenter](const QVariant &a, const QVariant &b) {
            const QVariantMap left = a.toMap();
            const QVariantMap right = b.toMap();
            const bool leftCurrent = left.value(QStringLiteral("path")).toString() == currentPath;
            const bool rightCurrent = right.value(QStringLiteral("path")).toString() == currentPath;
            if (leftCurrent != rightCurrent)
            {
                return leftCurrent;
            }
            const QGeoCoordinate leftCenter(left.value(QStringLiteral("latitude")).toDouble(),
                                            left.value(QStringLiteral("longitude")).toDouble());
            const QGeoCoordinate rightCenter(right.value(QStringLiteral("latitude")).toDouble(),
                                             right.value(QStringLiteral("longitude")).toDouble());
            return requestedCenter.distanceTo(leftCenter) < requestedCenter.distanceTo(rightCenter);
        });
        // 中心距离只决定检查顺序，最终以当前地形范围与空间索引相交为准，避免误选空的邻市。
        for (const QVariant &value : candidates)
        {
            if (cancelled->load())
            {
                break;
            }
            const QVariantMap city = value.toMap();
            if (hasSurroundingFeatures(city.value(QStringLiteral("path")).toString(), requestedCenter, requestedSpan))
            {
                return city;
            }
        }
        return QVariantMap();
    }));
}

void TerrainView::locatePlace(double latitude, double longitude, const QStringList &regions)
{
    const QGeoCoordinate coordinate(latitude, longitude);
    if (!coordinate.isValid() || qAbs(latitude) > 80)
    {
        return;
    }
    // 定位中心立即生效，不能等待后台检查城市库后仍显示上一处相机位置。
    cancelCityLocation();
    setCenter(coordinate);
    emit browseCenterRequested(coordinate);
    resetCamera();
    qDebug() << "[FullCity] search location; center:" << coordinate << "regions:" << regions
             << "processing enabled:" << processingEnabled();
    for (const QString &region : regions)
    {
        for (int i = 0; i < _fullCityOptions.size(); ++i)
        {
            const auto city = _fullCityOptions[i].toMap();
            const QString name = city.value(QStringLiteral("name")).toString();
            if (!region.isEmpty() && (name == region || name.startsWith(region + QLatin1Char(' ')))
                && QFileInfo(city.value(QStringLiteral("path")).toString()).isFile())
            {
                if (_fullCityEnabled && city.value(QStringLiteral("path")).toString() == _fullCityPath)
                {
                    if (!terrainReady() || !errorText().isEmpty())
                    {
                        reload();
                    }
                    return;
                }
                beginFullCityLoad(i, false, coordinate);
                return;
            }
        }
    }
    // 没有匹配库时也能按精确坐标查看地形，不能继续拿上一座城市的库查询此处。
    deactivateFullCity(false);
    reload();
    _fullCityStatus = tr("已定位搜索地点；没有匹配的本地城市数据库，当前先显示零高程平面。");
    emit fullCityChanged();
    loadSurroundingData();
}

void TerrainView::cancelCityLocation()
{
    if (_surroundingsCancelled)
    {
        _surroundingsCancelled->store(true);
        _surroundingsCancelled.reset();
    }
    ++_cityLoadRevision;
    _fullCityLoading = false;
    emit fullCityChanged();
}

void TerrainView::beginFullCityLoad(int index, bool chooseFile, const QGeoCoordinate &requestedCenter)
{
    if (_fullCityOptions.isEmpty())
    {
        refreshFullCityOptions();
    }
    if (!chooseFile && (index < 0 || index >= _fullCityOptions.size()))
    {
        return;
    }
    QVariantMap city = index >= 0 && index < _fullCityOptions.size() ? _fullCityOptions[index].toMap() : QVariantMap();
    QString path = chooseFile ? QString() : city.value(QStringLiteral("path")).toString();
    if (!QFileInfo(path).isFile())
    {
        path = QFileDialog::getOpenFileName(nullptr, tr("选择城市 MVT 索引"),
                                            QDir::currentPath(), tr("城市 MVT 索引 (features.mvt.sqlite)"));
    }
    if (path.isEmpty())
    {
        if (!_fullCityEnabled)
        {
            _fullCityStatus = tr("未选择数据；请选择城市目录中的 features.mvt.sqlite");
            emit fullCityChanged();
        }
        return;
    }
    if (QFileInfo(path).fileName() != QStringLiteral("features.mvt.sqlite"))
    {
        _fullCityStatus = tr("仅支持 features.mvt.sqlite，旧城市数据库已停止支持。");
        emit fullCityChanged();
        return;
    }
    path = CityVectorData::indexPath(QFileInfo(path).absolutePath());
    if (path.isEmpty())
    {
        _fullCityStatus = tr("城市 MVT 包、索引或完成清单缺失，或文件大小校验失败。");
        emit fullCityChanged();
        return;
    }
    // 手选或缺失默认文件后选到的数据库，都必须匹配自身元数据或已知城市路径。
    QFile metadataFile(QFileInfo(path).dir().filePath(QStringLiteral("metadata.json")));
    if (metadataFile.open(QIODevice::ReadOnly) && metadataFile.size() <= 1024 * 1024)
    {
        const QJsonObject metadata = QJsonDocument::fromJson(metadataFile.readAll()).object();
        const QJsonArray center = metadata.value(QStringLiteral("center")).toArray();
        const QString name = metadata.value(QStringLiteral("name")).toString();
        if (!name.isEmpty() && center.size() == 2 && center[0].isDouble() && center[1].isDouble()
            && QGeoCoordinate(center[1].toDouble(), center[0].toDouble()).isValid())
        {
            city.insert(QStringLiteral("name"), name);
            city.insert(QStringLiteral("latitude"), center[1].toDouble());
            city.insert(QStringLiteral("longitude"), center[0].toDouble());
        }
        else
        {
            _fullCityStatus = tr("城市元数据无效，无法确定定位：%1").arg(metadataFile.fileName());
            emit fullCityChanged();
            return;
        }
    }
    else
    {
        bool matched = false;
        for (int i = 0; i < _fullCityOptions.size(); ++i)
        {
            const QVariantMap candidate = _fullCityOptions[i].toMap();
            if (QString::compare(QFileInfo(path).absoluteFilePath(),
                                 QFileInfo(candidate.value(QStringLiteral("path")).toString()).absoluteFilePath(),
                                 Qt::CaseInsensitive) == 0)
            {
                index = i;
                city = candidate;
                matched = true;
                break;
            }
        }
        if (!matched)
        {
            _fullCityStatus = tr("数据库旁缺少 metadata.json；请选择列表中已转换的城市数据库");
            emit fullCityChanged();
            return;
        }
    }
    cancelCityLocation();
    const quint64 revision = _cityLoadRevision;
    _fullCityLoading = true;
    _fullCityStatus = tr("正在检查 %1 的本地建筑数据…").arg(city.value(QStringLiteral("name")).toString());
    emit fullCityChanged();
    const QGeoCoordinate preferredCenter = requestedCenter.isValid() ? requestedCenter
        : QGeoCoordinate(city.value(QStringLiteral("latitude")).toDouble(), city.value(QStringLiteral("longitude")).toDouble());
    auto *watcher = new QFutureWatcher<CityVectorData::PreviewLocation>(this);
    connect(watcher, &QFutureWatcher<CityVectorData::PreviewLocation>::finished, this,
            [this, watcher, revision, city, path, requestedCenter]() {
        watcher->deleteLater();
        // 连续选择城市或退出时，较早完成的后台查询不能覆盖最后一次选择。
        if (revision != _cityLoadRevision)
        {
            qDebug() << "[FullCity] ignored stale city location; revision:" << revision;
            return;
        }
        const auto location = watcher->result();
        _fullCityLoading = false;
        if (!location.error.isEmpty())
        {
            _fullCityStatus = location.error;
            qWarning() << "[FullCity] activation failed; database:" << path << "error:" << location.error;
            emit fullCityChanged();
            return;
        }
        if (!_fullCityEnabled)
        {
            _previousSceneCenter = center();
            _previousSceneSpan = spanMeters();
            _previousSceneDistance = followDistance();
            _previousSceneElevation = property("elevation").toFloat();
            _previousSceneAzimuth = property("azimuth").toFloat();
            _previousSceneEnabled = sceneEnabled();
        }
        _fullCityEnabled = true;
        _fullCityPath = path;
        _fullCityIndex = -1;
        // 刷新列表可能改变索引；按实际路径关联城市，手选的独立库不冒用原下拉选项。
        for (int i = 0; i < _fullCityOptions.size(); ++i)
        {
            if (QString::compare(path, _fullCityOptions[i].toMap().value(QStringLiteral("path")).toString(),
                                 Qt::CaseInsensitive) == 0)
            {
                _fullCityIndex = i;
                break;
            }
        }
        // 切城继续禁用旧版备用高程来源。
        configureCityTerrainDirectory();
        _fullCityStatus = tr("%1 · 当前地形范围按需加载\n数据库：%2\n建筑高度缺失时采用估算。")
            .arg(city.value(QStringLiteral("name")).toString(), QDir::toNativeSeparators(path));
        if (location.adjusted)
        {
            _fullCityStatus += tr("\n默认中心附近无建筑，已定位到本地建筑数据附近。");
        }
        else if (!location.hasBuildings)
        {
            _fullCityStatus += requestedCenter.isValid() ? tr("\n此地点附近未收录建筑轮廓，保留精确搜索坐标。")
                : tr("\n此数据库没有建筑轮廓，仍可浏览已收录的道路和绿地。");
        }
        // 先取消旧区域请求并更新中心，数据库查询等待新城市地形提交后自动触发。
        reload();
        setCenter(location.center);
        emit browseCenterRequested(location.center);
        setCityDatabase(path);
        if (flatTerrain())
        {
            _fullCityStatus += tr("\n全国无高程地图：使用零高程平面，不读取 HGT、缓存或在线 DEM。");
        }
        // 切城保留用户选择的范围，观察距离随场景边长调整。
        setSceneEnabled(true);
        setFollowDistance(qMax(300.0, spanMeters() * 0.65));
        setProperty("azimuth", 0.0f);
        setProperty("elevation", -4.0f);
        emit fullCityChanged();
        qDebug() << "[FullCity] enabled" << city.value(QStringLiteral("name")) << "center:" << location.center
                 << "database:" << path << "flat terrain:" << flatTerrain();
    });
    watcher->setFuture(QtConcurrent::run([path, preferredCenter, requestedCenter]() {
        return CityVectorData::previewLocation(path, preferredCenter, !requestedCenter.isValid());
    }));
}

void TerrainView::closeFullCity()
{
    deactivateFullCity(true);
}

void TerrainView::deactivateFullCity(bool restoreView)
{
    cancelCityLocation();
    if (!_fullCityEnabled)
    {
        _fullCityStatus = tr("已取消城市加载");
        emit fullCityChanged();
        return;
    }
    _fullCityEnabled = false;
    _fullCityStatus = restoreView ? tr("已退出全市数据，恢复原位置和地物来源")
        : tr("已退出原城市数据，保留搜索位置");
    configureCityTerrainDirectory();
    reload();
    setCityDatabase(QString());
    if (restoreView)
    {
        // 主动退出城市才恢复原视角；搜索切换来源时不能把旧中心回写给二维地图。
        setCenter(_previousSceneCenter);
        emit browseCenterRequested(_previousSceneCenter);
        setSpanMeters(_previousSceneSpan);
        setFollowDistance(_previousSceneDistance);
        setProperty("elevation", _previousSceneElevation);
        setProperty("azimuth", _previousSceneAzimuth);
        setSceneEnabled(_previousSceneEnabled);
    }
    emit fullCityChanged();
    qDebug() << "[FullCity] closed; restore view:" << restoreView << "center:" << center();
}
