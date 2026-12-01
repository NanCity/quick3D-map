#include "ACFLyTerrainSceneCache.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QList>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QUuid>
#include <QVariant>
#include <cmath>

namespace
{
constexpr int MaximumEntryBytes = 8 * 1024 * 1024;
constexpr qint64 MaximumPayloadBytes = 512LL * 1024 * 1024;
constexpr int MaximumEntries = 4096;
constexpr double CoordinateTolerance = 0.00000001;

using Region = ACFLyTerrainSceneCache::Region;

QString message(const char *text)
{
    return QCoreApplication::translate("ACFLyTerrainSceneCache", text);
}

QString databaseError(const QString &operation, const QSqlError &error)
{
    return operation + QStringLiteral("：") + error.text();
}

bool validRegion(const Region &region)
{
    return !region.key.trimmed().isEmpty() && region.key.size() <= 256
        && !region.source.trimmed().isEmpty() && region.source.size() <= 256
        && std::isfinite(region.south) && std::isfinite(region.north)
        && std::isfinite(region.west) && std::isfinite(region.east)
        && region.south >= -90 && region.north <= 90 && region.south < region.north
        && region.east > region.west && region.east - region.west < 360;
}

Region normalizedRegion(const Region &region)
{
    Region result = region;
    // 西边界固定在同一世界周期，东边界继续延伸，跨日界线的区域不会被截成两半。
    const double shift = std::floor((region.west + 180) / 360) * 360;
    result.west -= shift;
    result.east -= shift;
    return result;
}

class Transaction
{
public:
    explicit Transaction(QSqlDatabase &database) : _database(database)
    {
    }

    ~Transaction()
    {
        if (_active)
        {
            _database.rollback();
        }
    }

    bool begin(bool write, QString &error)
    {
        QSqlQuery query(_database);
        if (!query.exec(write ? QStringLiteral("BEGIN IMMEDIATE") : QStringLiteral("BEGIN")))
        {
            error = databaseError(message("无法开启地物缓存事务"), query.lastError());
            return false;
        }
        _active = true;
        return true;
    }

    bool commit(QString &error)
    {
        if (!_database.commit())
        {
            error = databaseError(message("无法提交地物缓存事务"), _database.lastError());
            return false;
        }
        _active = false;
        return true;
    }

private:
    QSqlDatabase &_database;
    bool _active = false;
};

class DatabaseSession
{
public:
    DatabaseSession() : _connectionName(QStringLiteral("ACFLyTerrainScene-") + QUuid::createUuid().toString())
    {
    }

    ~DatabaseSession()
    {
        if (_registered)
        {
            if (_database.isOpen())
            {
                _database.close();
            }
            // 所有查询在调用方的内层作用域中先销毁，再释放最后一个数据库句柄。
            _database = QSqlDatabase();
            QSqlDatabase::removeDatabase(_connectionName);
        }
    }

    QSqlDatabase &database()
    {
        return _database;
    }

    bool open(QString &error)
    {
        const QString path = ACFLyTerrainSceneCache::databasePath();
        if (path.isEmpty() || !QDir().mkpath(QFileInfo(path).absolutePath()))
        {
            error = message("无法创建地物数据库目录");
            return false;
        }
        if (!QSqlDatabase::isDriverAvailable(QStringLiteral("QSQLITE")))
        {
            error = message("SQLite 驱动不可用，无法读取或保存地物缓存");
            return false;
        }
        _database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), _connectionName);
        _registered = true;
        _database.setDatabaseName(path);
        _database.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=3000"));
        if (!_database.open())
        {
            error = databaseError(message("无法打开地物数据库"), _database.lastError());
            return false;
        }
        int version = 0;
        {
            QSqlQuery query(_database);
            if (!query.exec(QStringLiteral("PRAGMA busy_timeout=3000"))
                || !query.exec(QStringLiteral("PRAGMA user_version")) || !query.next())
            {
                error = databaseError(message("无法读取地物数据库版本"), query.lastError());
                return false;
            }
            version = query.value(0).toInt();
        }
        if (version != 0 && version != 1)
        {
            error = message("地物数据库版本不兼容，原有数据已保留");
            return false;
        }
        QString journalMode;
        {
            QSqlQuery query(_database);
            if (!query.exec(QStringLiteral("PRAGMA journal_mode")) || !query.next())
            {
                error = databaseError(message("无法读取地物数据库日志模式"), query.lastError());
                return false;
            }
            journalMode = query.value(0).toString().toLower();
        }
        if (journalMode != QStringLiteral("wal"))
        {
            // 已启用 WAL 的普通读取不重复切换日志模式，减少后台任务间的写锁竞争。
            QSqlQuery query(_database);
            if (!query.exec(QStringLiteral("PRAGMA journal_mode=WAL")) || !query.next())
            {
                error = databaseError(message("无法配置地物数据库日志"), query.lastError());
                return false;
            }
            if (query.value(0).toString().toLower() != QStringLiteral("wal"))
            {
                error = message("地物数据库无法启用 WAL 日志，原有数据已保留");
                return false;
            }
        }
        if (version == 1)
        {
            return true;
        }

        // 仅新数据库执行建表；并发初始化由写事务串行化，不改动已有缓存格式。
        Transaction transaction(_database);
        if (!transaction.begin(true, error))
        {
            return false;
        }
        {
            QSqlQuery query(_database);
            if (!query.exec(QStringLiteral(
                    "CREATE TABLE IF NOT EXISTS scene_regions ("
                    "cache_key TEXT PRIMARY KEY NOT NULL, source TEXT NOT NULL,"
                    "south REAL NOT NULL, north REAL NOT NULL, west REAL NOT NULL, east REAL NOT NULL,"
                    "payload BLOB NOT NULL, raw_bytes INTEGER NOT NULL CHECK(raw_bytes BETWEEN 1 AND 8388608),"
                    "created_utc INTEGER NOT NULL, last_used_utc INTEGER NOT NULL)"))
                || !query.exec(QStringLiteral(
                    "CREATE INDEX IF NOT EXISTS scene_regions_source_bounds "
                    "ON scene_regions(source, south, north, west, east)"))
                || !query.exec(QStringLiteral(
                    "CREATE INDEX IF NOT EXISTS scene_regions_lru ON scene_regions(last_used_utc, created_utc)"))
                || !query.exec(QStringLiteral("PRAGMA user_version=1")))
            {
                error = databaseError(message("无法初始化地物数据库"), query.lastError());
                return false;
            }
        }
        return transaction.commit(error);
    }

private:
    QString _connectionName;
    QSqlDatabase _database;
    bool _registered = false;
};

struct Candidate
{
    Region region;
    int rank = 0;
    double overlap = 0;
    qint64 created = 0;
    int bytes = 0;
    bool complete = false;
    bool centerCovered = false;
};

Candidate evaluate(const Region &region, const Region &requested, const QGeoCoordinate &center)
{
    Candidate candidate;
    candidate.region = region;
    const double latitudeOverlap = qMax(0.0, qMin(region.north, requested.north) - qMax(region.south, requested.south));
    for (int period = -1; period <= 1; ++period)
    {
        const double west = requested.west + period * 360;
        const double east = requested.east + period * 360;
        const double longitudeOverlap = qMax(0.0, qMin(region.east, east) - qMax(region.west, west));
        candidate.overlap = qMax(candidate.overlap, latitudeOverlap * longitudeOverlap);
        candidate.complete = candidate.complete || (region.south <= requested.south + CoordinateTolerance
            && region.north >= requested.north - CoordinateTolerance && region.west <= west + CoordinateTolerance
            && region.east >= east - CoordinateTolerance);
        const double longitude = center.longitude() + period * 360;
        candidate.centerCovered = candidate.centerCovered || (center.latitude() >= region.south - CoordinateTolerance
            && center.latitude() <= region.north + CoordinateTolerance && longitude >= region.west - CoordinateTolerance
            && longitude <= region.east + CoordinateTolerance);
    }
    if (candidate.overlap > 0)
    {
        candidate.rank = region.key == requested.key ? 4 : (candidate.complete ? 3 : (candidate.centerCovered ? 2 : 1));
    }
    return candidate;
}

bool betterCandidate(const Candidate &candidate, const Candidate &best)
{
    if (candidate.rank != best.rank)
    {
        return candidate.rank > best.rank;
    }
    if (std::abs(candidate.overlap - best.overlap) > CoordinateTolerance * CoordinateTolerance)
    {
        return candidate.overlap > best.overlap;
    }
    if (candidate.created != best.created)
    {
        return candidate.created > best.created;
    }
    return candidate.region.key < best.region.key;
}
}

QString ACFLyTerrainSceneCache::databasePath()
{
    // 独立测试与自定义缓存目录必须同时隔离地物数据库，避免写入日常场景缓存。
    const QString overridePath = qEnvironmentVariable("QUICK3D_MAP_CACHE_ROOT");
    if (!overridePath.isEmpty())
    {
        return QDir(overridePath).filePath(QStringLiteral("terrain-scene.sqlite"));
    }
    const QString root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return root.isEmpty() ? QString() : QDir(root).filePath(QStringLiteral("MapCache/terrain-scene.sqlite"));
}

ACFLyTerrainSceneCache::Lookup ACFLyTerrainSceneCache::read(const Region &requestedRegion, const QGeoCoordinate &center)
{
    Lookup result;
    if (!validRegion(requestedRegion) || !center.isValid())
    {
        result.error = message("地物缓存查询区域无效");
        return result;
    }
    const Region requested = normalizedRegion(requestedRegion);
    DatabaseSession session;
    if (!session.open(result.error))
    {
        return result;
    }
    Transaction transaction(session.database());
    if (!transaction.begin(false, result.error))
    {
        return result;
    }
    Candidate best;
    {
        // 先只读覆盖元数据，避免把所有邻区 BLOB 一次载入内存；±360° 覆盖日界线两侧。
        QSqlQuery query(session.database());
        query.prepare(QStringLiteral(
            "SELECT cache_key, source, south, north, west, east, created_utc, raw_bytes, length(payload) "
            "FROM scene_regions WHERE source=? AND south<=? AND north>=? AND "
            "((west<=? AND east>=?) OR (west<=? AND east>=?) OR (west<=? AND east>=?))"));
        query.addBindValue(requested.source);
        query.addBindValue(requested.north);
        query.addBindValue(requested.south);
        for (int period = -1; period <= 1; ++period)
        {
            query.addBindValue(requested.east + period * 360);
            query.addBindValue(requested.west + period * 360);
        }
        if (!query.exec())
        {
            result.error = databaseError(message("无法查询地物数据库"), query.lastError());
            return result;
        }
        while (query.next())
        {
            Region region;
            region.key = query.value(0).toString();
            region.source = query.value(1).toString();
            region.south = query.value(2).toDouble();
            region.north = query.value(3).toDouble();
            region.west = query.value(4).toDouble();
            region.east = query.value(5).toDouble();
            const int bytes = query.value(7).toInt();
            if (!validRegion(region) || bytes < 1 || bytes > MaximumEntryBytes || query.value(8).toLongLong() != bytes)
            {
                continue;
            }
            Candidate candidate = evaluate(region, requested, center);
            candidate.created = query.value(6).toLongLong();
            candidate.bytes = bytes;
            if (candidate.rank > 0 && betterCandidate(candidate, best))
            {
                best = candidate;
            }
        }
        if (query.lastError().isValid())
        {
            result.error = databaseError(message("地物数据库查询中断"), query.lastError());
            return result;
        }
    }
    if (best.rank > 0)
    {
        // 与元数据处于同一读取快照，刷新同名记录时不会拼出旧 bbox＋新 payload。
        QSqlQuery query(session.database());
        query.prepare(QStringLiteral("SELECT payload FROM scene_regions WHERE cache_key=? AND source=?"));
        query.addBindValue(best.region.key);
        query.addBindValue(requested.source);
        if (!query.exec() || !query.next())
        {
            result.error = databaseError(message("无法读取地物缓存内容"), query.lastError());
            return result;
        }
        result.data = query.value(0).toByteArray();
        if (result.data.size() != best.bytes)
        {
            result.data.clear();
            result.error = message("地物缓存大小异常，原有记录已保留");
            return result;
        }
        result.region = best.region;
        result.complete = best.complete;
        result.centerCovered = best.centerCovered;
    }
    if (!transaction.commit(result.error))
    {
        result.data.clear();
        return result;
    }
    result.found = best.rank > 0;
    if (result.found)
    {
        // 读事务提交后再尽力记录访问时间，避免 WAL 读快照升级写锁失败而丢弃可用数据。
        QSqlQuery touch(session.database());
        touch.prepare(QStringLiteral("UPDATE scene_regions SET last_used_utc=? WHERE cache_key=? AND source=?"));
        touch.addBindValue(QDateTime::currentSecsSinceEpoch());
        touch.addBindValue(best.region.key);
        touch.addBindValue(requested.source);
        touch.exec();
    }
    return result;
}

bool ACFLyTerrainSceneCache::write(const Region &inputRegion, const QByteArray &data, QString *error)
{
    QString failure;
    if (error)
    {
        error->clear();
    }
    if (!validRegion(inputRegion) || data.isEmpty() || data.size() > MaximumEntryBytes)
    {
        if (error)
        {
            *error = message("地物缓存区域或数据大小无效");
        }
        return false;
    }
    const Region region = normalizedRegion(inputRegion);
    DatabaseSession session;
    if (!session.open(failure))
    {
        if (error)
        {
            *error = failure;
        }
        return false;
    }
    Transaction transaction(session.database());
    bool success = transaction.begin(true, failure);
    if (success)
    {
        QSqlQuery query(session.database());
        query.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO scene_regions "
            "(cache_key,source,south,north,west,east,payload,raw_bytes,created_utc,last_used_utc) "
            "VALUES (?,?,?,?,?,?,?,?,?,?)"));
        query.addBindValue(region.key);
        query.addBindValue(region.source);
        query.addBindValue(region.south);
        query.addBindValue(region.north);
        query.addBindValue(region.west);
        query.addBindValue(region.east);
        query.addBindValue(data);
        query.addBindValue(data.size());
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        query.addBindValue(now);
        query.addBindValue(now);
        success = query.exec();
        if (!success)
        {
            failure = databaseError(message("无法保存地物缓存"), query.lastError());
        }
    }
    qint64 bytes = 0;
    qint64 count = 0;
    if (success)
    {
        QSqlQuery query(session.database());
        success = query.exec(QStringLiteral("SELECT COALESCE(SUM(raw_bytes),0),COUNT(*) FROM scene_regions")) && query.next();
        if (success)
        {
            bytes = query.value(0).toLongLong();
            count = query.value(1).toLongLong();
        }
        else
        {
            failure = databaseError(message("无法统计地物缓存容量"), query.lastError());
        }
    }
    QList<QString> evict;
    if (success && (bytes > MaximumPayloadBytes || count > MaximumEntries))
    {
        QSqlQuery query(session.database());
        query.prepare(QStringLiteral(
            "SELECT cache_key,raw_bytes FROM scene_regions WHERE cache_key<>? "
            "ORDER BY last_used_utc ASC,created_utc ASC,cache_key ASC"));
        query.addBindValue(region.key);
        success = query.exec();
        while (success && (bytes > MaximumPayloadBytes || count > MaximumEntries) && query.next())
        {
            evict.append(query.value(0).toString());
            bytes -= query.value(1).toLongLong();
            --count;
        }
        if (!success || query.lastError().isValid() || bytes > MaximumPayloadBytes || count > MaximumEntries)
        {
            success = false;
            failure = databaseError(message("无法整理地物缓存容量"), query.lastError());
        }
    }
    if (success && !evict.isEmpty())
    {
        // 枚举查询先退出作用域，删除和新记录写入在同一事务中；任何失败全部回滚。
        QSqlQuery query(session.database());
        success = query.prepare(QStringLiteral("DELETE FROM scene_regions WHERE cache_key=?"));
        for (const QString &key : evict)
        {
            if (!success)
            {
                break;
            }
            query.bindValue(0, key);
            success = query.exec();
            query.finish();
        }
        if (!success)
        {
            failure = databaseError(message("无法淘汰地物缓存记录"), query.lastError());
        }
    }
    if (success)
    {
        success = transaction.commit(failure);
    }
    if (!success && error)
    {
        *error = failure;
    }
    return success;
}

void ACFLyTerrainSceneCache::remove(const QString &key, const QByteArray &expectedData)
{
    if (key.isEmpty() || key.size() > 256 || expectedData.isEmpty() || expectedData.size() > MaximumEntryBytes)
    {
        return;
    }
    QString error;
    DatabaseSession session;
    if (!session.open(error))
    {
        return;
    }
    Transaction transaction(session.database());
    if (!transaction.begin(true, error))
    {
        return;
    }
    bool success = false;
    {
        QSqlQuery query(session.database());
        // 只删除调用方实际读到的旧内容；同键已被刷新时保留新记录。
        query.prepare(QStringLiteral("DELETE FROM scene_regions WHERE cache_key=? AND payload=?"));
        query.addBindValue(key);
        query.addBindValue(expectedData);
        success = query.exec();
    }
    if (success)
    {
        transaction.commit(error);
    }
}
