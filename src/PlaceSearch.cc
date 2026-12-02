#include "PlaceSearch.h"
#include "CityDataPaths.h"
#include "TileService.h"
#include "map/CityVectorData.h"

#include <QDir>
#include <QCoreApplication>
#include <QDebug>
#include <QException>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGeoCoordinate>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStringList>
#include <QTimer>
#include <QUrlQuery>
#include <QUuid>
#include <QVector>
#include <QtConcurrent>
#include <algorithm>
#include <cmath>
#include <exception>

namespace
{
constexpr int MaximumResponse = 1024 * 1024;
constexpr int MaximumCache = 8 * 1024 * 1024;
constexpr int MaximumServiceResults = 100;
constexpr int MaximumLocalResults = 100;
constexpr int MaximumMergedResults = MaximumServiceResults + MaximumLocalResults;
QString cachePath()
{
    // 旧版缓存混合了城市内结果与全国查询，不能跨搜索范围复用。
    return TileService::cacheRoot() + QStringLiteral("/place-search-v2.json");
}

QString searchCacheKey(const QString &query, const QString &regionCode = QString())
{
    return regionCode + QLatin1Char('|') + query.toCaseFolded();
}

bool validRegionCode(const QString &code)
{
    if (code.size() != 9)
    {
        return false;
    }
    for (const QChar character : code)
    {
        if (character < QLatin1Char('0') || character > QLatin1Char('9'))
        {
            return false;
        }
    }
    return true;
}

QJsonArray objectArray(const QJsonValue &value)
{
    QJsonArray array = value.toArray();
    if (value.isObject())
    {
        array.append(value);
    }
    return array;
}

QVariantList regionSuggestions(const QJsonObject &root, const QString &query, const QString &currentRegion)
{
    QVariantList suggestions;
    QSet<QString> seen;
    const auto statistics = objectArray(root.value(QStringLiteral("statistics")));
    for (const auto &statistic : statistics)
    {
        const auto object = statistic.toObject();
        auto regions = object.value(QStringLiteral("priorityCitys")).toArray();
        const auto provinces = object.value(QStringLiteral("allAdmins")).toArray();
        for (const auto &province : provinces)
        {
            regions.append(province);
        }
        for (const auto &region : regions)
        {
            const auto entry = region.toObject();
            const QString name = entry.value(QStringLiteral("name")).toString().trimmed().left(100);
            const auto codeValue = entry.value(QStringLiteral("adminCode"));
            if (codeValue.isDouble()
                && (codeValue.toDouble() < 100000000 || codeValue.toDouble() > 999999999))
            {
                continue;
            }
            const QString code = codeValue.isDouble() ? QString::number(static_cast<qint64>(codeValue.toDouble()))
                : codeValue.toString().trimmed();
            if (name.isEmpty() || !validRegionCode(code) || code == currentRegion || seen.contains(code))
            {
                continue;
            }
            seen.insert(code);
            QVariantMap item;
            item.insert(QStringLiteral("name"), name);
            item.insert(QStringLiteral("address"), QStringLiteral("点击在该行政区继续搜索：") + query);
            item.insert(QStringLiteral("regionCode"), code);
            item.insert(QStringLiteral("query"), query);
            suggestions.append(item);
            if (suggestions.size() >= 20)
            {
                return suggestions;
            }
        }
    }
    return suggestions;
}

QVariantList mergeSearchResults(const QVariantList &serviceResults, const QVariantList &localResults,
                                const QVariantList &cachedResults)
{
    QVariantList merged;
    const QVariantList sources[] = {serviceResults, localResults, cachedResults};
    for (const QVariantList &source : sources)
    {
        for (const QVariant &value : source)
        {
            const QVariantMap candidate = value.toMap();
            const QString name = candidate.value(QStringLiteral("name")).toString().simplified();
            const QString regionCode = candidate.value(QStringLiteral("regionCode")).toString();
            if (name.isEmpty())
            {
                continue;
            }
            bool duplicate = false;
            for (const QVariant &existingValue : merged)
            {
                const QVariantMap existing = existingValue.toMap();
                if (!regionCode.isEmpty() && regionCode == existing.value(QStringLiteral("regionCode")).toString())
                {
                    duplicate = true;
                    break;
                }
                if (regionCode.isEmpty()
                    && name.compare(existing.value(QStringLiteral("name")).toString(), Qt::CaseInsensitive) == 0)
                {
                    const QGeoCoordinate candidateCoordinate(candidate.value(QStringLiteral("latitude")).toDouble(),
                        candidate.value(QStringLiteral("longitude")).toDouble());
                    const QGeoCoordinate existingCoordinate(existing.value(QStringLiteral("latitude")).toDouble(),
                        existing.value(QStringLiteral("longitude")).toDouble());
                    if (candidateCoordinate.isValid() && existingCoordinate.isValid()
                        && candidateCoordinate.distanceTo(existingCoordinate) < 100)
                    {
                        duplicate = true;
                        break;
                    }
                }
            }
            if (!duplicate)
            {
                merged.append(candidate);
                if (merged.size() >= MaximumMergedResults)
                {
                    return merged;
                }
            }
        }
    }
    return merged;
}

class LocalSqlConnectionScope
{
public:
    explicit LocalSqlConnectionScope(const QString &name) : _name(name)
    {
    }
    ~LocalSqlConnectionScope()
    {
        // 包括异常退出的路径，均在查询句柄销毁后移除当前工作线程的命名连接。
        QSqlDatabase::removeDatabase(_name);
    }
private:
    QString _name;
};

struct LocalCity
{
    QString name;
    QString database;
    QString term;
    QGeoCoordinate center;
    double distance = 0;
    int prefixLength = 0;
};

QVariantList localNameSearch(const QString &query, const QGeoCoordinate &center,
                            const std::shared_ptr<std::atomic_bool> &cancelled)
{
    QElapsedTimer elapsed;
    elapsed.start();
    QVariantList results;
    const QStringList suffixes =
    {
        QStringLiteral("特别行政区"), QStringLiteral("自治州"), QStringLiteral("地区"),
        QStringLiteral("市"), QStringLiteral("县"), QStringLiteral("区"), QStringLiteral("盟")
    };
    const QStringList nameFields =
    {
        QStringLiteral("name:zh"), QStringLiteral("name:zh-Hans"), QStringLiteral("name"),
        QStringLiteral("official_name"), QStringLiteral("short_name"), QStringLiteral("alt_name")
    };
    const QString root = CityDataPaths::findDirectory(QStringLiteral("exports/china-city-data/databases"));
    if (root.isEmpty())
    {
        qWarning() << "[PlaceSearch] city database directory not found";
        return results;
    }
    QList<LocalCity> candidates;
    int longestPrefix = 0;
    for (const auto &directory : QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
    {
        if (cancelled->load())
        {
            return results;
        }
        QFile metadataFile(directory.filePath() + QStringLiteral("/metadata.json"));
        if (!metadataFile.open(QIODevice::ReadOnly) || metadataFile.size() > MaximumResponse)
        {
            continue;
        }
        const auto metadata = QJsonDocument::fromJson(metadataFile.readAll()).object();
        const QString cityName = metadata.value(QStringLiteral("name")).toString().section(QLatin1Char(' '), 0, 0);
        const auto coordinates = metadata.value(QStringLiteral("center")).toArray();
        if (cityName.isEmpty() || coordinates.size() != 2 || !coordinates[0].isDouble() || !coordinates[1].isDouble())
        {
            continue;
        }
        LocalCity city;
        city.name = cityName;
        city.center = QGeoCoordinate(coordinates[1].toDouble(), coordinates[0].toDouble());
        city.database = CityVectorData::indexPath(directory.filePath());
        if (!city.center.isValid() || qAbs(city.center.latitude()) > 80 || !QFileInfo(city.database).isFile())
        {
            continue;
        }
        city.distance = center.isValid() ? center.distanceTo(city.center) : 1e20;
        QString prefix = cityName;
        for (const QString &suffix : suffixes)
        {
            if (prefix.endsWith(suffix))
            {
                prefix.chop(suffix.size());
                break;
            }
        }
        // 城市本身是可定位对象，不再因为剥离城市名后没有关键词而跳过。
        if (query.compare(cityName, Qt::CaseInsensitive) == 0
            || (prefix.size() >= 2 && query.compare(prefix, Qt::CaseInsensitive) == 0))
        {
            QVariantMap item;
            item.insert(QStringLiteral("name"), cityName);
            item.insert(QStringLiteral("address"), QStringLiteral("本地行政区参考位置 · ") + cityName);
            item.insert(QStringLiteral("latitude"), city.center.latitude());
            item.insert(QStringLiteral("longitude"), city.center.longitude());
            item.insert(QStringLiteral("regions"), QStringList(cityName));
            if (!results.contains(item) && results.size() < MaximumLocalResults)
            {
                results.append(item);
            }
            continue;
        }
        city.term = query;
        if (query.startsWith(cityName, Qt::CaseInsensitive))
        {
            city.prefixLength = cityName.size();
        }
        else if (prefix.size() >= 2 && query.startsWith(prefix, Qt::CaseInsensitive))
        {
            city.prefixLength = prefix.size();
        }
        if (city.prefixLength > 0)
        {
            city.term = query.mid(city.prefixLength).trimmed();
            longestPrefix = qMax(longestPrefix, city.prefixLength);
        }
        if (city.term.size() >= 2)
        {
            candidates.append(city);
        }
    }
    if (!results.isEmpty())
    {
        qDebug() << "[PlaceSearch] administrative results:" << results.size() << "elapsed ms:" << elapsed.elapsed();
        return results;
    }
    // 离线库仅用于当前地图附近或明确指定的城市；无城市前缀时的全国检索由搜索服务补充。
    std::sort(candidates.begin(), candidates.end(), [](const LocalCity &left, const LocalCity &right) {
        if (left.prefixLength != right.prefixLength)
        {
            return left.prefixLength > right.prefixLength;
        }
        if (left.distance != right.distance)
        {
            return left.distance < right.distance;
        }
        return left.database < right.database;
    });
    int searched = 0;
    QSet<QString> seen;
    for (const LocalCity &city : candidates)
    {
        if (cancelled->load() || results.size() >= MaximumLocalResults || searched >= 4)
        {
            break;
        }
        if ((longestPrefix > 0 && city.prefixLength != longestPrefix)
            || (longestPrefix == 0 && city.distance > 200000))
        {
            continue;
        }
        const QString &term = city.term;
        ++searched;
        qDebug() << "[PlaceSearch] searching local city:" << city.name << "term:" << term;
        const QString connection = QStringLiteral("LocalPlace-") + QUuid::createUuid().toString();
        const LocalSqlConnectionScope connectionScope(connection);
        {
            auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
            db.setDatabaseName(city.database);
            db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
            if (db.open())
            {
                QSqlQuery select(db);
                select.setForwardOnly(true);
                // MVT 搜索只查询名称索引，不解码几何，也不保留完整 GeoJSON 副本。
                select.prepare(QStringLiteral("SELECT search_json,min_lat,min_lon,max_lat,max_lon FROM features "
                    "WHERE search_json LIKE ? ESCAPE '\\' LIMIT 1000"));
                QString pattern = term;
                pattern.replace(QStringLiteral("\\"), QStringLiteral("\\\\"));
                pattern.replace(QStringLiteral("%"), QStringLiteral("\\%"));
                pattern.replace(QStringLiteral("_"), QStringLiteral("\\_"));
                select.addBindValue(QLatin1Char('%') + pattern + QLatin1Char('%'));
                if (select.exec())
                {
                    while (select.next() && !cancelled->load() && results.size() < MaximumLocalResults)
                    {
                        const auto feature = QJsonDocument::fromJson(select.value(0).toString().toUtf8()).object();
                        const auto tags = feature.value(QStringLiteral("properties")).toObject();
                        QString name;
                        bool matched = false;
                        for (const QString &field : nameFields)
                        {
                            const QString value = tags.value(field).toString().trimmed();
                            if (name.isEmpty())
                            {
                                name = value;
                            }
                            matched = matched || value.contains(term, Qt::CaseInsensitive);
                        }
                        if (name.isEmpty() || !matched)
                        {
                            continue;
                        }
                        const double latitude = (select.value(1).toDouble() + select.value(3).toDouble()) * 0.5;
                        const double longitude = (select.value(2).toDouble() + select.value(4).toDouble()) * 0.5;
                        if (!QGeoCoordinate(latitude, longitude).isValid() || qAbs(latitude) > 80)
                        {
                            continue;
                        }
                        QVariantMap item;
                        item.insert(QStringLiteral("name"), name.left(200));
                        item.insert(QStringLiteral("address"), QStringLiteral("本地矢量 · ") + city.name + QStringLiteral("（轮廓中心附近）"));
                        item.insert(QStringLiteral("latitude"), latitude);
                        item.insert(QStringLiteral("longitude"), longitude);
                        item.insert(QStringLiteral("regions"), QStringList(city.name));
                        const QString identity = name + QLatin1Char('|') + QString::number(latitude, 'f', 6)
                            + QLatin1Char('|') + QString::number(longitude, 'f', 6);
                        if (!seen.contains(identity))
                        {
                            seen.insert(identity);
                            results.append(item);
                        }
                    }
                }
                if (select.lastError().isValid())
                {
                    qWarning() << "[PlaceSearch] local SQL query failed:" << select.lastError().text();
                }
            }
            else
            {
                qWarning() << "[PlaceSearch] local database open failed:" << db.lastError().text();
            }
        }
    }
    qDebug() << "[PlaceSearch] local databases searched:" << searched << "results:" << results.size()
             << "elapsed ms:" << elapsed.elapsed() << "root:" << root;
    return results;
}

struct LocalSearchResult
{
    QVariantList items;
    QString error;
    bool cancelled = false;
    int matches = 0;
};

LocalSearchResult runMapLabelSearch(const QString &query, const QString &source,
                                    const QGeoCoordinate &center, const std::shared_ptr<std::atomic_bool> &cancelled)
{
    LocalSearchResult result;
    try
    {
        if (cancelled->load())
        {
            result.cancelled = true;
            return result;
        }
        const QFileInfo input(source);
        const QString database = CityVectorData::indexPath(input.isDir() ? input.absoluteFilePath() : input.absolutePath());
        if (database.isEmpty() || (!input.isDir() && QFileInfo(database).canonicalFilePath() != input.canonicalFilePath()))
        {
            result.error = QStringLiteral("当前城市名称索引不完整，请重新加载城市数据");
            return result;
        }
        struct Candidate
        {
            QVariantMap place;
            QString identity;
            int rank = 0;
            double distance = 0;
        };
        const auto better = [](const Candidate &left, const Candidate &right) {
            if (left.rank != right.rank)
            {
                return left.rank < right.rank;
            }
            if (left.distance != right.distance)
            {
                return left.distance < right.distance;
            }
            return left.identity < right.identity;
        };
        QVector<Candidate> best;
        best.reserve(MaximumLocalResults + 1);
        QSet<QString> seen;
        const QStringList fields =
        {
            QStringLiteral("name:zh"), QStringLiteral("name:zh-Hans"), QStringLiteral("name"),
            QStringLiteral("official_name"), QStringLiteral("short_name"), QStringLiteral("alt_name"),
            QStringLiteral("name:en"), QStringLiteral("ref")
        };
        const QString connection = QStringLiteral("MapLabels-") + QUuid::createUuid().toString();
        const LocalSqlConnectionScope connectionScope(connection);
        {
            auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
            db.setDatabaseName(database);
            db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
            if (!db.open())
            {
                result.error = QStringLiteral("无法打开当前城市名称索引：") + db.lastError().text();
                return result;
            }
            QSqlQuery select(db);
            select.setForwardOnly(true);
            // 只读名称和范围，不解码 MVT；搜索整个当前城市，不能仅查询镜头中已加载的标注。
            select.prepare(QStringLiteral("SELECT search_json,min_lat,min_lon,max_lat,max_lon,layer,osm_type,osm_id "
                "FROM features WHERE layer IN ('buildings','roads','green_areas') AND search_json LIKE ? ESCAPE '\\'"));
            QString pattern = query;
            pattern.replace(QStringLiteral("\\"), QStringLiteral("\\\\"));
            pattern.replace(QStringLiteral("%"), QStringLiteral("\\%"));
            pattern.replace(QStringLiteral("_"), QStringLiteral("\\_"));
            select.addBindValue(QLatin1Char('%') + pattern + QLatin1Char('%'));
            if (!select.exec())
            {
                result.error = QStringLiteral("读取地图地名失败：") + select.lastError().text();
                return result;
            }
            while (!cancelled->load() && select.next())
            {
                const QJsonObject tags = QJsonDocument::fromJson(select.value(0).toString().toUtf8())
                    .object().value(QStringLiteral("properties")).toObject();
                const QString layer = select.value(5).toString();
                QString name;
                QString matchedName;
                int rank = 4;
                for (qsizetype index = 0; index < fields.size(); ++index)
                {
                    const QString value = tags.value(fields[index]).toString().simplified();
                    // 显示名与地图标注的中文优先顺序一致，道路可用编号兜底。
                    if (name.isEmpty() && (index < 3 || (layer == QStringLiteral("roads") && fields[index] == QStringLiteral("ref"))))
                    {
                        name = value;
                    }
                    if (!value.isEmpty() && value.contains(query, Qt::CaseInsensitive))
                    {
                        const int candidateRank = value.compare(query, Qt::CaseInsensitive) == 0 ? 0
                            : value.startsWith(query, Qt::CaseInsensitive) ? 1 : 2;
                        if (candidateRank < rank)
                        {
                            rank = candidateRank;
                            matchedName = value;
                        }
                    }
                }
                if (name.isEmpty() || matchedName.isEmpty())
                {
                    continue;
                }
                const QGeoCoordinate point((select.value(1).toDouble() + select.value(3).toDouble()) * 0.5,
                                           (select.value(2).toDouble() + select.value(4).toDouble()) * 0.5);
                if (!point.isValid() || !std::isfinite(point.latitude()) || !std::isfinite(point.longitude()))
                {
                    continue;
                }
                Candidate candidate;
                candidate.identity = layer + QLatin1Char('/') + select.value(6).toString()
                    + QLatin1Char('/') + select.value(7).toString();
                if (seen.contains(candidate.identity))
                {
                    continue;
                }
                seen.insert(candidate.identity);
                ++result.matches;
                candidate.rank = name.compare(query, Qt::CaseInsensitive) == 0 ? 0 : rank + 1;
                candidate.distance = center.isValid() ? center.distanceTo(point) : 0;
                candidate.place.insert(QStringLiteral("name"), name.left(200));
                candidate.place.insert(QStringLiteral("matchedName"), matchedName.left(200));
                candidate.place.insert(QStringLiteral("latitude"), point.latitude());
                candidate.place.insert(QStringLiteral("longitude"), point.longitude());
                candidate.place.insert(QStringLiteral("distance"), candidate.distance);
                candidate.place.insert(QStringLiteral("kind"), layer == QStringLiteral("roads") ? QStringLiteral("道路")
                    : layer == QStringLiteral("green_areas") ? QStringLiteral("绿地 / 地标") : QStringLiteral("建筑 / 地标"));
                candidate.place.insert(QStringLiteral("database"), source);
                // 只保留最优 100 个候选，仍继续扫描其余匹配，避免 SQL 行号截断后漏掉精确同名地点。
                const auto position = std::upper_bound(best.cbegin(), best.cend(), candidate, better);
                const qsizetype offset = position - best.cbegin();
                if (offset < MaximumLocalResults)
                {
                    best.insert(offset, candidate);
                    if (best.size() > MaximumLocalResults)
                    {
                        best.removeLast();
                    }
                }
            }
            if (select.lastError().isValid())
            {
                result.error = QStringLiteral("地图地名查询中断：") + select.lastError().text();
            }
        }
        result.cancelled = cancelled->load();
        if (!result.cancelled && result.error.isEmpty())
        {
            for (const Candidate &candidate : best)
            {
                result.items.append(candidate.place);
            }
        }
    }
    catch (const std::exception &error)
    {
        result.error = QStringLiteral("地图地名搜索失败：") + QString::fromUtf8(error.what());
    }
    catch (...)
    {
        result.error = QStringLiteral("地图地名搜索失败，请重新加载当前城市");
    }
    return result;
}

LocalSearchResult runLocalNameSearch(const QString &query, const QGeoCoordinate &center,
                                    const std::shared_ptr<std::atomic_bool> &cancelled)
{
    LocalSearchResult result;
    try
    {
        if (!cancelled->load())
        {
            result.items = localNameSearch(query, center, cancelled);
        }
        result.cancelled = cancelled->load();
    }
    catch (const QException &error)
    {
        result.error = QStringLiteral("本地名称搜索发生 Qt 异常");
        qWarning() << "[PlaceSearch] local Qt exception:" << error.what();
    }
    catch (const std::exception &error)
    {
        result.error = QStringLiteral("本地名称搜索发生异常");
        qWarning() << "[PlaceSearch] local exception:" << error.what();
    }
    catch (...)
    {
        result.error = QStringLiteral("本地名称搜索发生未知异常");
        qWarning() << "[PlaceSearch] unknown local exception";
    }
    // 将错误作为普通数据返回，避免 QtConcurrent 抹去异常细节后在 GUI 线程重新抛出。
    return result;
}

QVariantList readResults(const QJsonArray &array)
{
    QVariantList results;
    const QStringList regionFields =
    {
        QStringLiteral("county"), QStringLiteral("city")
    };
    for (const auto &value : array)
    {
        const auto object = value.toObject();
        const QString name = object.value(QStringLiteral("name")).toString().trimmed();
        const QStringList coordinates = object.value(QStringLiteral("lonlat")).toString().split(QLatin1Char(','));
        bool longitudeOk = false, latitudeOk = false;
        const double longitude = coordinates.size() == 2 ? coordinates[0].toDouble(&longitudeOk) : 0;
        const double latitude = coordinates.size() == 2 ? coordinates[1].toDouble(&latitudeOk) : 0;
        if (name.isEmpty() || !longitudeOk || !latitudeOk
            || !QGeoCoordinate(latitude, longitude).isValid() || qAbs(latitude) > 80)
        {
            continue;
        }
        QVariantMap result;
        result.insert(QStringLiteral("name"), name.left(200));
        result.insert(QStringLiteral("address"), object.value(QStringLiteral("address")).toString().left(500));
        result.insert(QStringLiteral("latitude"), latitude);
        result.insert(QStringLiteral("longitude"), longitude);
        QStringList regions;
        // 优先县市，再匹配地级市；保留原行政名称，不把地点中心替换成城市中心。
        for (const QString &field : regionFields)
        {
            const QString region = object.value(field).toString().trimmed().left(100);
            if (!region.isEmpty() && !regions.contains(region))
            {
                regions.append(region);
            }
        }
        if (regions.isEmpty() && object.contains(QStringLiteral("adminCode")))
        {
            regions.append(name);
        }
        result.insert(QStringLiteral("regions"), regions);
        results.append(result);
        if (results.size() >= MaximumServiceResults)
        {
            break;
        }
    }
    return results;
}
}

PlaceSearch::PlaceSearch(QObject *parent, bool persistentCache) : QObject(parent)
{
    if (!persistentCache)
    {
        return;
    }
    QFile file(cachePath());
    if (file.open(QIODevice::ReadOnly) && file.size() <= MaximumCache)
    {
        const auto root = QJsonDocument::fromJson(file.readAll()).object();
        for (auto it = root.begin(); it != root.end() && _cache.size() < 100; ++it)
        {
            // 缓存仍按服务原始结构校验，损坏或无坐标的结果不会直接交给地图。
            const auto cached = readResults(it.value().toArray());
            if (!cached.isEmpty())
            {
                _cache.insert(it.key(), cached);
            }
        }
    }
}

PlaceSearch::~PlaceSearch()
{
    cancel();
}

void PlaceSearch::setApiKey(const QString &key)
{
    if (_apiKey != key.trimmed())
    {
        cancel();
        _apiKey = key.trimmed();
    }
}
bool PlaceSearch::busy() const
{
    return _busy;
}
QString PlaceSearch::status() const
{
    return _status;
}
QVariantList PlaceSearch::results() const
{
    return _results;
}
void PlaceSearch::cancel()
{
    ++_revision;
    if (_localCancelled)
    {
        _localCancelled->store(true);
    }
    if (_reply)
    {
        _reply->disconnect(this);
        _reply->abort();
        _reply->deleteLater();
        _reply = nullptr;
    }
    _busy = false;
    _results.clear();
    emit resultsChanged();
    emit changed();
}
void PlaceSearch::publish(const QVariantList &results, const QString &status)
{
    _busy = false;
    _results = results;
    _status = status;
    emit resultsChanged();
    emit changed();
}
void PlaceSearch::search(const QString &text, double latitude, double longitude)
{
    cancel();
    const QString query = text.simplified();
    qDebug() << "[PlaceSearch] search started; revision:" << _revision << "keyword:" << query.left(120)
             << "center:" << QGeoCoordinate(latitude, longitude) << "service key configured:" << !_apiKey.isEmpty();
    if (query.size() < 2 || query.size() > 120)
    {
        publish(QVariantList(), tr("请输入 2～120 个字符的地点名称"));
        return;
    }
    _busy = true;
    _status = tr("正在搜索本地附近地点，并查询全国结果以补充同名地点…");
    emit changed();
    const quint64 revision = _revision;
    _localCancelled = std::make_shared<std::atomic_bool>(false);
    const auto cancelled = _localCancelled;
    auto *watcher = new QFutureWatcher<LocalSearchResult>(this);
    connect(watcher, &QFutureWatcher<LocalSearchResult>::finished, this, [this, watcher, query, revision, cancelled]() {
        watcher->deleteLater();
        // 过期或被取消的请求先退出，不再读取其结果或重抛其中的异常。
        if (revision != _revision || cancelled->load())
        {
            qDebug() << "[PlaceSearch] ignored stale local result; revision:" << revision;
            return;
        }
        LocalSearchResult result;
        try
        {
            auto future = watcher->future();
            // finished 回调中等待不会阻塞，但可以在此统一接住任务框架保存的异常。
            future.waitForFinished();
            if (future.isCanceled() || !future.isResultReadyAt(0))
            {
                publish(QVariantList(), tr("本地搜索已取消或未生成结果，请重试"));
                return;
            }
            result = future.result();
        }
        catch (const QException &error)
        {
            qWarning() << "[PlaceSearch] future Qt exception; revision:" << revision << error.what();
            publish(QVariantList(), tr("读取本地搜索结果失败，请重试并查看 [PlaceSearch] 日志"));
            return;
        }
        catch (const std::exception &error)
        {
            qWarning() << "[PlaceSearch] future exception; revision:" << revision << error.what();
            publish(QVariantList(), tr("读取本地搜索结果失败，请重试并查看 [PlaceSearch] 日志"));
            return;
        }
        catch (...)
        {
            qWarning() << "[PlaceSearch] unknown future exception; revision:" << revision;
            publish(QVariantList(), tr("读取本地搜索结果失败，请重试并查看 [PlaceSearch] 日志"));
            return;
        }
        if (result.cancelled)
        {
            publish(QVariantList(), tr("本地搜索已取消，请重试"));
            return;
        }
        if (!result.error.isEmpty())
        {
            qWarning() << "[PlaceSearch] local task failed; continuing with service search; revision:"
                       << revision << "error:" << result.error;
        }
        const QVariantList localResults = result.items;
        const QVariantList cachedResults = _cache.value(searchCacheKey(query));
        qDebug() << "[PlaceSearch] local search completed; revision:" << revision << "results:" << localResults.size();
        const bool administrativeSearch = !localResults.isEmpty()
            && std::all_of(localResults.cbegin(), localResults.cend(), [](const QVariant &value) {
                return value.toMap().value(QStringLiteral("address")).toString()
                    .startsWith(QStringLiteral("本地行政区参考位置"));
            });
        if (administrativeSearch)
        {
            publish(localResults, tr("行政区参考位置 · 请选择城市"));
            return;
        }
        if (_apiKey.isEmpty())
        {
            const QVariantList results = mergeSearchResults(QVariantList(), localResults, cachedResults);
            publish(results, results.isEmpty()
                ? tr("附近离线数据和搜索缓存均未收录该地点；联网搜索需要有效的天地图地名搜索 Key")
                : tr("显示 %1 个附近离线或缓存结果；联网后可补充其他城市的同名地点").arg(results.size()));
            return;
        }
        _status = tr("附近找到 %1 个结果，正在查询全国地点以补充其他城市的同名结果…").arg(localResults.size());
        emit changed();
        const int delay = _lastRequest.isValid() ? qMax(0, 1100 - static_cast<int>(_lastRequest.elapsed())) : 0;
        QTimer::singleShot(delay, this, [this, query, revision, localResults, cachedResults]() {
            request(query, revision, QString(), localResults, cachedResults);
        });
    });
    const QGeoCoordinate center(latitude, longitude);
    watcher->setFuture(QtConcurrent::run([query, center, cancelled]() {
        return runLocalNameSearch(query, center, cancelled);
    }));
}
void PlaceSearch::searchMapLabels(const QString &text, const QString &database, double latitude, double longitude)
{
    cancel();
    const QString query = text.simplified();
    if (query.size() < 2 || query.size() > 120)
    {
        publish(QVariantList(), tr("请输入 2～120 个字符的地图地名"));
        return;
    }
    if (database.isEmpty())
    {
        publish(QVariantList(), tr("请先定位城市或加载当前城市数据"));
        return;
    }
    _busy = true;
    _status = tr("正在搜索当前城市的离线地图地名…");
    emit changed();
    const quint64 revision = _revision;
    _localCancelled = std::make_shared<std::atomic_bool>(false);
    const auto cancelled = _localCancelled;
    auto *watcher = new QFutureWatcher<LocalSearchResult>(this);
    connect(watcher, &QFutureWatcher<LocalSearchResult>::finished, this, [this, watcher, revision, cancelled]() {
        watcher->deleteLater();
        if (revision != _revision || cancelled->load())
        {
            return;
        }
        try
        {
            const LocalSearchResult result = watcher->result();
            if (!result.error.isEmpty())
            {
                publish(QVariantList(), result.error);
            }
            else if (result.cancelled)
            {
                publish(QVariantList(), tr("地图地名搜索已取消"));
            }
            else
            {
                publish(result.items, result.items.isEmpty()
                    ? tr("当前城市未收录此名称，请尝试完整名称或其他关键词")
                    : tr("找到 %1 个匹配地点，显示前 %2 个；请选择起点或终点")
                        .arg(result.matches).arg(result.items.size()));
            }
        }
        catch (const std::exception &error)
        {
            publish(QVariantList(), tr("读取地图地名结果失败：%1").arg(QString::fromUtf8(error.what())));
        }
        catch (...)
        {
            publish(QVariantList(), tr("读取地图地名结果失败，请重试"));
        }
    });
    const QGeoCoordinate center(latitude, longitude);
    // 独立离线入口不请求在线服务，也不混入联网搜索缓存；数据库连接在工作线程内释放。
    watcher->setFuture(QtConcurrent::run([query, database, center, cancelled]() {
        return runMapLabelSearch(query, database, center, cancelled);
    }));
}

void PlaceSearch::searchInRegion(const QString &text, const QString &regionCode)
{
    cancel();
    const QString query = text.simplified();
    if (query.size() < 2 || query.size() > 120 || !validRegionCode(regionCode))
    {
        publish(QVariantList(), tr("地点名称或行政区编码无效，请重新搜索"));
        return;
    }
    if (_cache.contains(searchCacheKey(query, regionCode)))
    {
        publish(_cache.value(searchCacheKey(query, regionCode)), tr("本地搜索缓存 · 请选择对应地点"));
        return;
    }
    if (_apiKey.isEmpty())
    {
        publish(QVariantList(), tr("未配置天地图地名搜索 Key，请检查本机 INI 或环境变量"));
        return;
    }
    _busy = true;
    _status = tr("正在所选行政区内搜索地点…");
    emit changed();
    const quint64 revision = _revision;
    const int delay = _lastRequest.isValid() ? qMax(0, 1100 - static_cast<int>(_lastRequest.elapsed())) : 0;
    QTimer::singleShot(delay, this, [this, query, revision, regionCode]() {
        request(query, revision, regionCode);
    });
}

void PlaceSearch::request(const QString &query, quint64 revision, const QString &regionCode,
                          QVariantList localResults, QVariantList cachedResults)
{
    if (revision != _revision)
    {
        return;
    }
    _lastRequest.start();
    QJsonObject body;
    body.insert(QStringLiteral("keyWord"), query);
    body.insert(QStringLiteral("queryType"), regionCode.isEmpty() ? 7 : 12);
    if (!regionCode.isEmpty())
    {
        body.insert(QStringLiteral("specify"), regionCode);
    }
    body.insert(QStringLiteral("mapBound"), QStringLiteral("73,3,136,54.5"));
    body.insert(QStringLiteral("level"), 12);
    body.insert(QStringLiteral("start"), 0);
    body.insert(QStringLiteral("count"), MaximumServiceResults);
    body.insert(QStringLiteral("show"), 2);
    QUrl url(QStringLiteral("https://api.tianditu.gov.cn/v2/search"));
    QUrlQuery parameters;
    parameters.addQueryItem(QStringLiteral("postStr"), QString::fromUtf8(QJsonDocument(body).toJson(QJsonDocument::Compact)));
    parameters.addQueryItem(QStringLiteral("type"), QStringLiteral("query"));
    parameters.addQueryItem(QStringLiteral("tk"), _apiKey);
    url.setQuery(parameters);
    QNetworkRequest networkRequest(url);
    networkRequest.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    networkRequest.setRawHeader("User-Agent", "quick3D-map/1.0 PlaceSearch");
    auto *reply = _network.get(networkRequest);
    _reply = reply;
    reply->setReadBufferSize(MaximumResponse + 1);
    QTimer::singleShot(15000, reply, [reply]() {
        if (!reply->isFinished())
        {
            reply->setProperty("searchTimeout", true);
            reply->abort();
        }
    });
    connect(reply, &QIODevice::readyRead, this, [reply]() {
        if (reply->bytesAvailable() > MaximumResponse)
        {
            reply->setProperty("searchTooLarge", true);
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, query, revision, regionCode, localResults, cachedResults]() {
        reply->deleteLater();
        if (revision != _revision)
        {
            return;
        }
        _reply = nullptr;
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        qDebug() << "[PlaceSearch] service response; HTTP:" << httpStatus
                 << "network error:" << static_cast<int>(reply->error()) << "region:" << regionCode;
        if (reply->error() != QNetworkReply::NoError)
        {
            // 网络错误原文可能包含带 Key 的完整 URL，界面和日志均不输出该原文。
            QString message;
            if (reply->property("searchTimeout").toBool())
            {
                message = tr("地点搜索超时，请稍后重试");
            }
            else if (reply->property("searchTooLarge").toBool())
            {
                message = tr("地点搜索响应过大，请缩小查询范围");
            }
            else if (httpStatus == 401 || httpStatus == 403)
            {
                message = tr("联网搜索被拒绝（HTTP %1）。请检查天地图地名搜索 V2 授权、应用限制和服务访问情况；地图瓦片可用不代表搜索服务可用。").arg(httpStatus);
            }
            else if (httpStatus > 0)
            {
                message = tr("搜索服务返回 HTTP %1，请稍后重试").arg(httpStatus);
            }
            else
            {
                message = tr("地点搜索连接失败（网络错误 %1），请检查网络或 TLS 配置")
                    .arg(static_cast<int>(reply->error()));
            }
            const QVariantList fallback = mergeSearchResults(QVariantList(), localResults, cachedResults);
            publish(fallback, fallback.isEmpty() ? message
                : tr("显示 %1 个本地或缓存结果；联网补充失败：%2").arg(fallback.size()).arg(message));
            return;
        }
        const auto bytes = reply->readAll();
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(bytes, &parseError);
        if (bytes.size() > MaximumResponse || parseError.error != QJsonParseError::NoError || !document.isObject())
        {
            const QVariantList fallback = mergeSearchResults(QVariantList(), localResults, cachedResults);
            publish(fallback, fallback.isEmpty() ? tr("地点搜索返回了无效数据")
                : tr("显示 %1 个本地或缓存结果；联网搜索返回了无效数据").arg(fallback.size()));
            return;
        }
        const auto root = document.object();
        const int code = root.value(QStringLiteral("status")).toObject().value(QStringLiteral("infocode")).toVariant().toInt();
        const int resultType = root.value(QStringLiteral("resultType")).toVariant().toInt();
        qDebug() << "[PlaceSearch] service status:" << code << "result type:" << resultType << "bytes:" << bytes.size();
        if (code != 1000)
        {
            const QVariantList fallback = mergeSearchResults(QVariantList(), localResults, cachedResults);
            const QString message = code == 3001 ? tr("搜索服务未找到更多地点")
                : tr("地名搜索服务未成功（状态 %1），请检查 Key 的地名搜索 V2 权限").arg(code);
            publish(fallback, fallback.isEmpty() ? message
                : tr("显示 %1 个本地或缓存结果；联网补充失败：%2").arg(fallback.size()).arg(message));
            return;
        }
        auto serviceResults = readResults(root.value(QStringLiteral("pois")).toArray());
        if (serviceResults.isEmpty())
        {
            serviceResults = readResults(objectArray(root.value(QStringLiteral("area"))));
        }
        QVariantList suggestions;
        if (serviceResults.isEmpty() && resultType == 2)
        {
            // 全国查询可能只返回统计数据；候选项触发下一次查询，不伪造 POI 坐标。
            suggestions = regionSuggestions(root, query, regionCode);
        }
        if (!serviceResults.isEmpty())
        {
            if (_cache.size() >= 100)
            {
                _cache.erase(_cache.begin());
            }
            _cache.insert(searchCacheKey(query, regionCode), serviceResults);
            saveCache();
        }
        const QVariantList results = mergeSearchResults(serviceResults, localResults,
            mergeSearchResults(suggestions, cachedResults, QVariantList()));
        qDebug() << "[PlaceSearch] service locations:" << serviceResults.size() << "merged:" << results.size();
        const QString status = !suggestions.isEmpty()
            ? tr("服务返回行政区建议，已同时显示本地地点；选择区域可继续搜索")
            : results.isEmpty() ? tr("服务未返回可定位地点（结果类型 %1），请尝试其他关键词").arg(resultType)
            : tr("找到 %1 个地点，请选择对应城市、校区或地址").arg(results.size());
        publish(results, status);
    });
}
void PlaceSearch::saveCache()
{
    QJsonObject root;
    for (auto it = _cache.cbegin(); it != _cache.cend(); ++it)
    {
        QJsonArray entries;
        for (const auto &item : it.value())
        {
            const auto result = item.toMap();
            QJsonObject entry;
            entry.insert(QStringLiteral("name"), result.value(QStringLiteral("name")).toString());
            entry.insert(QStringLiteral("address"), result.value(QStringLiteral("address")).toString());
            entry.insert(QStringLiteral("lonlat"), QString::number(result.value(QStringLiteral("longitude")).toDouble(), 'f', 8)
                         + QLatin1Char(',') + QString::number(result.value(QStringLiteral("latitude")).toDouble(), 'f', 8));
            const auto regions = result.value(QStringLiteral("regions")).toStringList();
            if (!regions.isEmpty())
            {
                entry.insert(QStringLiteral("county"), regions[0]);
            }
            if (regions.size() > 1)
            {
                entry.insert(QStringLiteral("city"), regions[1]);
            }
            entries.append(entry);
        }
        root.insert(it.key(), entries);
    }
    QDir().mkpath(TileService::cacheRoot());
    QSaveFile file(cachePath());
    if (file.open(QIODevice::WriteOnly))
    {
        file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
        file.commit();
    }
}
