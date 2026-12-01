#include "CityVectorData.h"
#include "CityMvtData.h"

#include <QFileInfo>
#include <QFile>
#include <QDir>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QHash>
#include <QCache>
#include <QCryptographicHash>
#include <QStringList>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QVariant>
#include <QtMath>
#include <QtEndian>
#include <cmath>

namespace
{
struct MvtTile
{
    QHash<qint64, CityMvtData::Feature> features;
};

class MvtReader
{
public:
    explicit MvtReader(const QString &index) : file(QFileInfo(index).dir().filePath(QStringLiteral("features.mvtpack"))),
        cache(32 * 1024)
    {
    }
    bool open(QSqlDatabase &database, QString &error)
    {
        QSqlQuery format(database);
        if (!format.exec(QStringLiteral("SELECT key,value FROM mvt_info")))
        {
            error = QStringLiteral("无法读取 MVT 索引版本：%1").arg(format.lastError().text());
            return false;
        }
        QHash<QString, QString> values;
        while (format.next())
        {
            values.insert(format.value(0).toString(), format.value(1).toString());
        }
        if (format.lastError().isValid() || values.value(QStringLiteral("format")) != QStringLiteral("mapviewer-mvt-pack-v1")
            || values.value(QStringLiteral("codec")) != QStringLiteral("qt-zlib")
            || !file.open(QIODevice::ReadOnly) || file.read(8) != QByteArrayLiteral("MVTMAP01"))
        {
            error = QStringLiteral("MVT 数据包缺失、版本不支持或文件头无效：%1").arg(file.fileName());
            return false;
        }
        return true;
    }
    QJsonObject read(QSqlDatabase &database, qint64 tileId, qint64 fid, const QString &layer,
                     QString &error, const std::shared_ptr<std::atomic_bool> &cancelled)
    {
        std::unique_ptr<MvtTile> temporary;
        MvtTile *tile = cache.object(tileId);
        if (!tile)
        {
            QSqlQuery query(database);
            query.prepare(QStringLiteral("SELECT z,x,y,byte_offset,byte_length,raw_bytes,sha256 FROM mvt_tiles WHERE tile_id=?"));
            query.addBindValue(tileId);
            if (!query.exec() || !query.next())
            {
                error = QStringLiteral("MVT 分块索引缺失或查询失败：%1").arg(query.lastError().text());
                return QJsonObject();
            }
            const qint64 offset = query.value(3).toLongLong();
            const qint64 length = query.value(4).toLongLong();
            const qint64 rawBytes = query.value(5).toLongLong();
            // 解压前校验大小和偏移，不能信任封包中的长度前缀而分配任意内存。
            if (offset < 8 || length < 5 || length > 33 * 1024 * 1024 || rawBytes <= 0 || rawBytes > 32 * 1024 * 1024
                || length > file.size() || offset > file.size() - length || !file.seek(offset))
            {
                error = QStringLiteral("MVT 分块大小或文件偏移无效");
                return QJsonObject();
            }
            const QByteArray encoded = file.read(length);
            if (encoded.size() != length || qFromBigEndian<quint32>(encoded.constData()) != quint64(rawBytes)
                || QCryptographicHash::hash(encoded, QCryptographicHash::Sha256) != query.value(6).toByteArray())
            {
                error = QStringLiteral("MVT 分块截断或校验失败");
                return QJsonObject();
            }
            if (cancelled->load())
            {
                return QJsonObject();
            }
            const QByteArray raw = qUncompress(encoded);
            temporary = std::make_unique<MvtTile>();
            if (raw.size() != rawBytes || !CityMvtData::decode(raw, query.value(0).toInt(), query.value(1).toInt(),
                query.value(2).toInt(), temporary->features, error, cancelled.get()))
            {
                if (error.isEmpty())
                {
                    error = QStringLiteral("MVT 分块解压失败");
                }
                return QJsonObject();
            }
            tile = temporary.get();
            // 一次范围查询内复用解码结果；超大块仅临时使用，避免缓存插入失败后悬空。
            const int cost = int(raw.size() * 8 / 1024 + 1);
            if (cost <= cache.maxCost())
            {
                cache.insert(tileId, temporary.release(), cost);
            }
        }
        const auto found = tile->features.constFind(fid);
        if (found == tile->features.cend() || found.value().layer != layer)
        {
            error = QStringLiteral("MVT 要素编号或图层与空间索引不一致");
            return QJsonObject();
        }
        return found.value().object;
    }
private:
    QFile file;
    QCache<qint64, MvtTile> cache;
};

void appendLabel(QJsonArray &labels, const QString &layer, const QJsonObject &feature)
{
    if (labels.size() >= 500 || (layer != QStringLiteral("buildings") && layer != QStringLiteral("roads")
        && layer != QStringLiteral("green_areas")))
    {
        return;
    }
    const QJsonObject tags = feature.value(QStringLiteral("properties")).toObject();
    QString name = tags.value(QStringLiteral("name:zh")).toString().trimmed();
    if (name.isEmpty())
    {
        name = tags.value(QStringLiteral("name:zh-Hans")).toString().trimmed();
    }
    if (name.isEmpty())
    {
        name = tags.value(QStringLiteral("name")).toString().trimmed();
    }
    if (name.isEmpty() && layer == QStringLiteral("roads"))
    {
        name = tags.value(QStringLiteral("ref")).toString().trimmed();
    }
    if (name.isEmpty())
    {
        return;
    }
    const QJsonObject geometry = feature.value(QStringLiteral("geometry")).toObject();
    const QString type = geometry.value(QStringLiteral("type")).toString();
    QJsonArray coordinates = geometry.value(QStringLiteral("coordinates")).toArray();
    if (type == QStringLiteral("MultiPolygon"))
    {
        coordinates = coordinates.isEmpty() ? QJsonArray() : coordinates.first().toArray();
    }
    if (type == QStringLiteral("Polygon") || type == QStringLiteral("MultiPolygon"))
    {
        coordinates = coordinates.isEmpty() ? QJsonArray() : coordinates.first().toArray();
    }
    if (coordinates.isEmpty())
    {
        return;
    }
    double lon = 0;
    double lat = 0;
    int count = 0;
    if (type == QStringLiteral("LineString"))
    {
        const QJsonArray point = coordinates[coordinates.size() / 2].toArray();
        if (point.size() >= 2 && point[0].isDouble() && point[1].isDouble())
        {
            lon = point[0].toDouble();
            lat = point[1].toDouble();
            count = 1;
        }
    }
    else
    {
        // 使用外环顶点平均位置作为近似锚点；凹多边形的锚点可能不在轮廓内。
        for (const auto &value : coordinates)
        {
            const auto point = value.toArray();
            if (point.size() >= 2 && point[0].isDouble() && point[1].isDouble())
            {
                lon += point[0].toDouble();
                lat += point[1].toDouble();
                ++count;
            }
        }
    }
    if (!count)
    {
        return;
    }
    const bool landmark = tags.contains(QStringLiteral("tourism")) || tags.contains(QStringLiteral("historic"))
        || tags.contains(QStringLiteral("amenity")) || tags.contains(QStringLiteral("leisure"));
    double height = 0.5;
    if (layer == QStringLiteral("buildings"))
    {
        static const QRegularExpression pattern(QStringLiteral("^\\s*([0-9]+(?:\\.[0-9]+)?)\\s*(m|ft|')?\\s*$"),
                                                QRegularExpression::CaseInsensitiveOption);
        const auto match = pattern.match(tags.value(QStringLiteral("height")).toString());
        if (match.hasMatch())
        {
            height = match.captured(1).toDouble();
            if (match.captured(2).compare(QStringLiteral("ft"), Qt::CaseInsensitive) == 0 || match.captured(2) == QStringLiteral("'"))
            {
                height *= 0.3048;
            }
        }
        else
        {
            bool ok = false;
            const double levels = tags.value(QStringLiteral("building:levels")).toString().toDouble(&ok);
            height = ok && levels > 0 && levels <= 200 ? levels * 3.2 : 9.0;
        }
        height = qBound(0.5, height + 2.0, 1002.0);
    }
    QJsonObject label;
    label.insert(QStringLiteral("name"), name.simplified().left(80));
    label.insert(QStringLiteral("latitude"), lat / count);
    label.insert(QStringLiteral("longitude"), lon / count);
    label.insert(QStringLiteral("height"), height);
    label.insert(QStringLiteral("kind"), landmark ? QStringLiteral("landmark")
                 : (layer == QStringLiteral("roads") ? QStringLiteral("road") : QStringLiteral("building")));
    label.insert(QStringLiteral("layer"), layer);
    labels.append(label);
}

QJsonArray osmCoordinates(const QJsonArray &points)
{
    QJsonArray result;
    for (const auto &value : points)
    {
        const QJsonArray point = value.toArray();
        if (point.size() < 2 || !point[0].isDouble() || !point[1].isDouble())
        {
            return QJsonArray();
        }
        QJsonObject coordinate;
        coordinate.insert(QStringLiteral("lon"), point[0]);
        coordinate.insert(QStringLiteral("lat"), point[1]);
        result.append(coordinate);
    }
    return result;
}

void appendPolygon(QJsonArray &elements, const QJsonArray &polygon, const QJsonObject &tags, qint64 &sequence)
{
    if (polygon.isEmpty())
    {
        return;
    }
    QJsonObject element;
    element.insert(QStringLiteral("id"), static_cast<double>(--sequence));
    element.insert(QStringLiteral("tags"), tags);
    if (polygon.size() == 1)
    {
        element.insert(QStringLiteral("type"), QStringLiteral("way"));
        element.insert(QStringLiteral("geometry"), osmCoordinates(polygon[0].toArray()));
    }
    else
    {
        QJsonArray members;
        for (int i = 0; i < polygon.size(); ++i)
        {
            QJsonObject member;
            member.insert(QStringLiteral("type"), QStringLiteral("way"));
            member.insert(QStringLiteral("ref"), static_cast<double>(--sequence));
            member.insert(QStringLiteral("role"), i == 0 ? QStringLiteral("outer") : QStringLiteral("inner"));
            member.insert(QStringLiteral("geometry"), osmCoordinates(polygon[i].toArray()));
            members.append(member);
        }
        element.insert(QStringLiteral("type"), QStringLiteral("relation"));
        element.insert(QStringLiteral("members"), members);
    }
    elements.append(element);
}

void appendFeature(QJsonArray &elements, const QString &layer, const QJsonObject &feature, qint64 &sequence)
{
    QJsonObject tags = feature.value(QStringLiteral("properties")).toObject();
    const QJsonObject geometry = feature.value(QStringLiteral("geometry")).toObject();
    const QString type = geometry.value(QStringLiteral("type")).toString();
    const QJsonArray coordinates = geometry.value(QStringLiteral("coordinates")).toArray();
    if (layer == QStringLiteral("building_parts"))
    {
        tags.insert(QStringLiteral("building"), tags.value(QStringLiteral("building:part")));
        tags.insert(QStringLiteral("mapviewer:building_part"), QStringLiteral("yes"));
    }
    else if (layer == QStringLiteral("green_areas") || layer == QStringLiteral("road_areas")
             || layer == QStringLiteral("water_areas"))
    {
        // 同一 OSM 要素可有多种标签，分类面应按本图层语义渲染。
        tags.remove(QStringLiteral("building"));
        tags.remove(QStringLiteral("highway"));
        if (layer == QStringLiteral("road_areas"))
        {
            tags.insert(QStringLiteral("mapviewer:road_area"), QStringLiteral("yes"));
        }
        else if (layer == QStringLiteral("water_areas"))
        {
            // 水域分类优先于附带的绿地或休闲标签，统一进入水面图层。
            tags.insert(QStringLiteral("natural"), QStringLiteral("water"));
            tags.remove(QStringLiteral("mapviewer:road_area"));
        }
    }
    if (type == QStringLiteral("MultiPoint") || type == QStringLiteral("MultiLineString"))
    {
        // MVT 将同一要素的多个点或线段合并编码，逐段适配现有建模入口。
        for (const auto &part : coordinates)
        {
            QJsonObject child = feature;
            QJsonObject childGeometry = geometry;
            childGeometry.insert(QStringLiteral("type"), type == QStringLiteral("MultiPoint")
                ? QStringLiteral("Point") : QStringLiteral("LineString"));
            childGeometry.insert(QStringLiteral("coordinates"), part);
            child.insert(QStringLiteral("geometry"), childGeometry);
            appendFeature(elements, layer, child, sequence);
        }
    }
    else if (type == QStringLiteral("Point") && coordinates.size() >= 2)
    {
        QJsonObject element;
        element.insert(QStringLiteral("type"), QStringLiteral("node"));
        element.insert(QStringLiteral("id"), static_cast<double>(--sequence));
        element.insert(QStringLiteral("lon"), coordinates[0]);
        element.insert(QStringLiteral("lat"), coordinates[1]);
        element.insert(QStringLiteral("tags"), tags);
        elements.append(element);
    }
    else if (type == QStringLiteral("LineString")
             && (layer == QStringLiteral("roads") || layer == QStringLiteral("waterways")))
    {
        if (layer == QStringLiteral("waterways"))
        {
            tags.remove(QStringLiteral("building"));
            tags.remove(QStringLiteral("highway"));
            tags.insert(QStringLiteral("mapviewer:waterway"), QStringLiteral("yes"));
        }
        QJsonObject element;
        element.insert(QStringLiteral("type"), QStringLiteral("way"));
        element.insert(QStringLiteral("id"), static_cast<double>(--sequence));
        element.insert(QStringLiteral("geometry"), osmCoordinates(coordinates));
        element.insert(QStringLiteral("tags"), tags);
        elements.append(element);
    }
    else if (type == QStringLiteral("LineString") && layer == QStringLiteral("tree_rows"))
    {
        // 树列只保存线几何；沿线每 20 米生成示意树，不能当成实测单株位置。
        tags.insert(QStringLiteral("natural"), QStringLiteral("tree"));
        tags.insert(QStringLiteral("mapviewer:symbolic_tree"), QStringLiteral("yes"));
        double remaining = 0;
        int placed = 0;
        for (int i = 1; i < coordinates.size() && placed < 100; ++i)
        {
            const QJsonArray a = coordinates[i - 1].toArray();
            const QJsonArray b = coordinates[i].toArray();
            if (a.size() < 2 || b.size() < 2 || !a[0].isDouble() || !a[1].isDouble()
                || !b[0].isDouble() || !b[1].isDouble())
            {
                break;
            }
            const QGeoCoordinate from(a[1].toDouble(), a[0].toDouble());
            const QGeoCoordinate to(b[1].toDouble(), b[0].toDouble());
            const double distance = from.distanceTo(to);
            if (!from.isValid() || !to.isValid() || !std::isfinite(distance) || distance <= 0)
            {
                continue;
            }
            while (remaining <= distance && placed < 100)
            {
                const double ratio = remaining / distance;
                QJsonObject node;
                node.insert(QStringLiteral("type"), QStringLiteral("node"));
                node.insert(QStringLiteral("id"), static_cast<double>(--sequence));
                node.insert(QStringLiteral("lon"), a[0].toDouble() + (b[0].toDouble() - a[0].toDouble()) * ratio);
                node.insert(QStringLiteral("lat"), a[1].toDouble() + (b[1].toDouble() - a[1].toDouble()) * ratio);
                node.insert(QStringLiteral("tags"), tags);
                elements.append(node);
                ++placed;
                remaining += 20;
            }
            remaining -= distance;
        }
    }
    else if (type == QStringLiteral("Polygon"))
    {
        appendPolygon(elements, coordinates, tags, sequence);
    }
    else if (type == QStringLiteral("MultiPolygon"))
    {
        for (const auto &polygon : coordinates)
        {
            appendPolygon(elements, polygon.toArray(), tags, sequence);
        }
    }
}
}

QString CityVectorData::indexPath(const QString &cityDirectory)
{
    if (cityDirectory.isEmpty() || !QFileInfo(cityDirectory).isDir())
    {
        return QString();
    }
    const QDir directory(cityDirectory);
    const QFileInfo index(directory.filePath(QStringLiteral("features.mvt.sqlite")));
    const QFileInfo pack(directory.filePath(QStringLiteral("features.mvtpack")));
    QFile manifest(directory.filePath(QStringLiteral("features.mvt.json")));
    if (!index.isFile() || !pack.isFile() || !manifest.open(QIODevice::ReadOnly) || manifest.size() > 1024 * 1024)
    {
        return QString();
    }
    const QJsonObject data = QJsonDocument::fromJson(manifest.readAll()).object();
    if (data.value(QStringLiteral("format")).toString() != QStringLiteral("mapviewer-mvt-pack-v1")
        || data.value(QStringLiteral("index_bytes")).toInteger() != index.size()
        || data.value(QStringLiteral("pack_bytes")).toInteger() != pack.size())
    {
        return QString();
    }
    return index.absoluteFilePath();
}

CityVectorData::PreviewLocation CityVectorData::previewLocation(const QString &path,
                                                               const QGeoCoordinate &preferredCenter, bool adjustToBuildings)
{
    PreviewLocation result;
    result.center = preferredCenter;
    if (!QFileInfo(path).isFile() || QFileInfo(path).fileName() != QStringLiteral("features.mvt.sqlite")
        || !preferredCenter.isValid() || std::abs(preferredCenter.latitude()) > 80)
    {
        result.error = QStringLiteral("城市数据库路径或定位坐标无效");
        return result;
    }
    const QString connection = QStringLiteral("CityPreview-") + QUuid::createUuid().toString();
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
        db.setDatabaseName(path);
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        if (!db.open())
        {
            result.error = QStringLiteral("无法打开城市数据库：%1").arg(db.lastError().text());
        }
        else
        {
            const double north = 1000.0 / 111319.490793;
            const double longitudeScale = std::cos(qDegreesToRadians(preferredCenter.latitude()));
            const double east = north / longitudeScale;
            QSqlQuery nearby(db);
            nearby.prepare(QStringLiteral("SELECT 1 FROM feature_bounds b CROSS JOIN features f "
                "WHERE f.fid=b.fid AND f.layer IN ('buildings','building_parts') "
                "AND b.min_lon<=? AND b.max_lon>=? AND b.min_lat<=? AND b.max_lat>=? LIMIT 1"));
            nearby.addBindValue(preferredCenter.longitude() + east);
            nearby.addBindValue(preferredCenter.longitude() - east);
            nearby.addBindValue(preferredCenter.latitude() + north);
            nearby.addBindValue(preferredCenter.latitude() - north);
            if (!nearby.exec())
            {
                result.error = QStringLiteral("检查城市建筑范围失败：%1").arg(nearby.lastError().text());
            }
            else if (nearby.next())
            {
                result.hasBuildings = true;
            }
            else if (nearby.lastError().isValid())
            {
                result.error = QStringLiteral("读取城市建筑范围失败：%1").arg(nearby.lastError().text());
            }
            else if (adjustToBuildings)
            {
                // 只在默认范围无建筑时查找最近轮廓；排序在后台执行，不阻塞城市选择界面。
                QSqlQuery nearest(db);
                nearest.prepare(QStringLiteral("SELECT (min_lat+max_lat)*0.5, (min_lon+max_lon)*0.5 "
                    "FROM features WHERE layer IN ('buildings','building_parts') "
                    "AND min_lat>=-80 AND max_lat<=80 AND min_lon>=-180 AND max_lon<=180 "
                    "ORDER BY ((min_lon+max_lon)*0.5-?)*((min_lon+max_lon)*0.5-?)*? "
                    "+ ((min_lat+max_lat)*0.5-?)*((min_lat+max_lat)*0.5-?) LIMIT 1"));
                nearest.addBindValue(preferredCenter.longitude());
                nearest.addBindValue(preferredCenter.longitude());
                nearest.addBindValue(longitudeScale * longitudeScale);
                nearest.addBindValue(preferredCenter.latitude());
                nearest.addBindValue(preferredCenter.latitude());
                if (!nearest.exec())
                {
                    result.error = QStringLiteral("查找城市建筑位置失败：%1").arg(nearest.lastError().text());
                }
                else if (nearest.next())
                {
                    const QGeoCoordinate coordinate(nearest.value(0).toDouble(), nearest.value(1).toDouble());
                    if (coordinate.isValid())
                    {
                        result.center = coordinate;
                        result.adjusted = true;
                        result.hasBuildings = true;
                    }
                }
                else if (nearest.lastError().isValid())
                {
                    result.error = QStringLiteral("读取城市建筑位置失败：%1").arg(nearest.lastError().text());
                }
            }
        }
    }
    // 查询和连接句柄先离开作用域，再移除命名连接，避免跨线程遗留数据库句柄。
    QSqlDatabase::removeDatabase(connection);
    qDebug() << "[FullCity] preview location; database:" << path << "preferred:" << preferredCenter
             << "selected:" << result.center << "adjusted:" << result.adjusted
             << "hasBuildings:" << result.hasBuildings << "error:" << result.error;
    return result;
}

CityVectorData::Result CityVectorData::load(const QString &path, const QGeoCoordinate &center, double span,
                                           const std::shared_ptr<std::atomic_bool> &cancelled)
{
    Result result;
    if (!QFileInfo(path).isFile() || QFileInfo(path).fileName() != QStringLiteral("features.mvt.sqlite"))
    {
        result.error = QStringLiteral("MVT 城市索引不存在或格式不支持：%1").arg(path);
        return result;
    }
    // 老库即使能加载建筑道路，也可能完全没有水域；明确提示数据缺失，不能当作渲染成功。
    const QDir directory = QFileInfo(path).dir();
    QFile metadata(directory.filePath(QStringLiteral("metadata.json")));
    if (!metadata.exists())
    {
        metadata.setFileName(directory.filePath(QStringLiteral("summary.json")));
    }
    result.legacyWaterData = true;
    if (metadata.open(QIODevice::ReadOnly))
    {
        result.legacyWaterData = QJsonDocument::fromJson(metadata.read(1024 * 1024)).object()
            .value(QStringLiteral("water_data_version")).toInt() < 1;
    }
    const QString connection = QStringLiteral("CityVector-") + QUuid::createUuid().toString();
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
        db.setDatabaseName(path);
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        if (!db.open())
        {
            result.error = QStringLiteral("无法打开全市矢量数据库：%1").arg(db.lastError().text());
            qWarning() << "[FullCity]" << result.error << "path:" << path;
        }
        else
        {
            MvtReader mvtReader(path);
            const bool mvtReady = mvtReader.open(db, result.error);
            // RTree 保存完整要素范围，使用地形范围相交查询，不按分块中心遗漏跨界要素。
            const double north = span * 0.5 / 111319.490793;
            const double east = north / std::cos(qDegreesToRadians(center.latitude()));
            struct LayerLimit
            {
                const char *name;
                int limit;
            };
            const LayerLimit layers[] =
            {
                {"buildings", 3000}, {"building_parts", 1000}, {"roads", 600},
                {"water_areas", 160}, {"waterways", 300}, {"green_areas", 300}, {"road_areas", 100},
                {"tree_points", 240}, {"tree_rows", 100}
            };
            QJsonArray elements;
            QJsonArray buildingLabels;
            QJsonArray roadLabels;
            QJsonArray greenLabels;
            QJsonArray landmarkLabels;
            qint64 sequence = 0;
            QHash<QString, int> limits;
            QHash<QString, int> counts;
            QStringList selectedLayers;
            QString limitCase = QStringLiteral("CASE r.layer");
            for (const auto &layer : layers)
            {
                const QString name = QString::fromLatin1(layer.name);
                limits.insert(name, layer.limit);
                selectedLayers.append(QStringLiteral("'%1'").arg(name));
                limitCase += QStringLiteral(" WHEN '%1' THEN %2").arg(name).arg(layer.limit + 1);
            }
            limitCase += QStringLiteral(" ELSE 0 END");
            // 一次 RTree 查询先按图层筛选编号，再解码命中的 MVT。
            // 每层额外保留一条用于判断配额限制，避免九次重复空间扫描和大量无用 JSON 排序。
            const QString sql = QStringLiteral(
                "WITH ranked AS (SELECT f.fid,f.layer,ROW_NUMBER() OVER (PARTITION BY f.layer ORDER BY "
                "((f.min_lon+f.max_lon)*0.5-?)*((f.min_lon+f.max_lon)*0.5-?) + "
                "((f.min_lat+f.max_lat)*0.5-?)*((f.min_lat+f.max_lat)*0.5-?),f.fid) AS proximity "
                "FROM feature_bounds b CROSS JOIN features f WHERE f.fid=b.fid "
                "AND b.min_lon<=? AND b.max_lon>=? AND b.min_lat<=? AND b.max_lat>=? "
                "AND f.layer IN (%1)) "
                "SELECT r.layer,r.proximity,f.fid,f.mvt_tile FROM ranked r CROSS JOIN features f "
                "WHERE f.fid=r.fid AND r.proximity<=%2 ORDER BY r.layer,r.proximity")
                .arg(selectedLayers.join(QLatin1Char(',')), limitCase);
            QSqlQuery query(db);
            query.setForwardOnly(true);
            query.prepare(sql);
            query.addBindValue(center.longitude());
            query.addBindValue(center.longitude());
            query.addBindValue(center.latitude());
            query.addBindValue(center.latitude());
            query.addBindValue(center.longitude() + east);
            query.addBindValue(center.longitude() - east);
            query.addBindValue(center.latitude() + north);
            query.addBindValue(center.latitude() - north);
            // 取消后不再启动排序，也不把取消本身作为数据库故障。
            if (mvtReady && !cancelled->load() && !query.exec())
            {
                result.error = QStringLiteral("查询全市矢量失败：%1").arg(query.lastError().text());
            }
            else if (mvtReady && !cancelled->load())
            {
                while (query.next() && !cancelled->load())
                {
                    const QString layerName = query.value(0).toString();
                    if (query.value(1).toInt() > limits.value(layerName))
                    {
                        result.limited = true;
                        continue;
                    }
                    ++counts[layerName];
                    const QJsonObject feature = mvtReader.read(db, query.value(3).toLongLong(), query.value(2).toLongLong(),
                                                               layerName, result.error, cancelled);
                    if (!result.error.isEmpty() || cancelled->load())
                    {
                        break;
                    }
                    if (!feature.isEmpty())
                    {
                        const auto properties = feature.value(QStringLiteral("properties")).toObject();
                        const bool landmark = properties.contains(QStringLiteral("tourism"))
                            || properties.contains(QStringLiteral("historic")) || properties.contains(QStringLiteral("amenity"))
                            || properties.contains(QStringLiteral("leisure"));
                        if (landmark && (layerName == QStringLiteral("buildings") || layerName == QStringLiteral("green_areas")))
                        {
                            appendLabel(landmarkLabels, layerName, feature);
                        }
                        else if (layerName == QStringLiteral("buildings"))
                        {
                            appendLabel(buildingLabels, layerName, feature);
                        }
                        else if (layerName == QStringLiteral("roads"))
                        {
                            appendLabel(roadLabels, layerName, feature);
                        }
                        else if (layerName == QStringLiteral("green_areas"))
                        {
                            appendLabel(greenLabels, layerName, feature);
                        }
                        appendFeature(elements, layerName, feature, sequence);
                    }
                }
                if (query.lastError().isValid())
                {
                    result.error = QStringLiteral("读取全市矢量失败：%1").arg(query.lastError().text());
                }
            }
            query.finish();
            for (const auto &layer : layers)
            {
                qDebug() << "[FullCity] layer:" << layer.name << "features:" << counts.value(QString::fromLatin1(layer.name))
                         << "center:" << center << "span:" << span;
            }
            result.scene.insert(QStringLiteral("elements"), elements);
            QJsonArray labels;
            for (const auto &label : landmarkLabels)
            {
                labels.append(label);
            }
            for (const auto &label : buildingLabels)
            {
                labels.append(label);
            }
            for (const auto &label : roadLabels)
            {
                labels.append(label);
            }
            for (const auto &label : greenLabels)
            {
                labels.append(label);
            }
            result.scene.insert(QStringLiteral("labels"), labels);
            qDebug() << "[FullCity] labels; buildings:" << buildingLabels.size()
                     << "roads:" << roadLabels.size() << "green:" << greenLabels.size()
                     << "landmarks:" << landmarkLabels.size();
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connection);
    if (!result.error.isEmpty())
    {
        qWarning() << "[FullCity] query failed:" << result.error << "database:" << path;
    }
    return result;
}
