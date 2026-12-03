#include "TerrainScene.h"
#include "CityVectorData.h"
#include "SimulationTerrain.h"
#include "TerrainQuick3DGeometry.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QDateTime>
#include <QMutex>
#include <QMutexLocker>
#include <QFutureWatcher>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineF>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointF>
#include <QPainterPath>
#include <QPolygonF>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QUrlQuery>
#include <QVector3D>
#include <QVariant>
#include <QtConcurrent/QtConcurrentRun>
#include <QtMath>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace
{
constexpr double MetersPerDegree = 111319.490793;
constexpr int MaximumResponseBytes = 8 * 1024 * 1024;
constexpr int MaximumLayerVertices = 360000;
constexpr int MaximumTrees = 240;
constexpr int MaximumLocalTrees = 1000;
constexpr int CityProgressInterval = 75;

bool prepareCityRenderData(TerrainScene::Mesh &mesh, const std::shared_ptr<std::atomic_bool> &cancelled)
{
    // 12288 是 3 和 2 的公倍数，拆批不会截断三角形或线段，也不改变法线。
    constexpr qsizetype BatchVertices = 12288;
    for (int layer = 0; layer < TerrainScene::LayerCount; ++layer)
    {
        const auto &vertices = mesh.layers[layer];
        auto &batches = mesh.renderLayers[layer];
        for (qsizetype first = 0; first < vertices.size(); first += BatchVertices)
        {
            if (cancelled->load())
            {
                return false;
            }
            auto data = TerrainQuick3DGeometry::prepareVertices(vertices, layer == TerrainScene::Waterways,
                                                               first, qMin(BatchVertices, vertices.size() - first));
            batches.append(std::make_shared<const TerrainRenderData>(std::move(data)));
        }
    }
    return !cancelled->load();
}

QString citySourceKey(const QString &path)
{
    const QFileInfo database(path);
    QFileInfo metadata(database.dir().filePath(QStringLiteral("metadata.json")));
    if (!metadata.isFile())
    {
        metadata.setFile(database.dir().filePath(QStringLiteral("summary.json")));
    }
    const QFileInfo journal(path + QStringLiteral("-wal"));
    const QFileInfo pack(database.dir().filePath(QStringLiteral("features.mvtpack")));
    const QByteArray identity = database.absoluteFilePath().toUtf8() + '|'
        + QByteArray::number(database.size()) + '|' + QByteArray::number(database.lastModified().toMSecsSinceEpoch())
        + '|' + QByteArray::number(metadata.size()) + '|' + QByteArray::number(metadata.lastModified().toMSecsSinceEpoch())
        + '|' + QByteArray::number(journal.size()) + '|' + QByteArray::number(journal.lastModified().toMSecsSinceEpoch())
        + '|' + QByteArray::number(pack.size()) + '|' + QByteArray::number(pack.lastModified().toMSecsSinceEpoch());
    return QString::fromLatin1(QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex());
}

bool parseSceneResponse(const QByteArray &data, QJsonObject &root)
{
    if (data.isEmpty() || data.size() > MaximumResponseBytes)
    {
        return false;
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(data, &error);
    root = document.object();
    return error.error == QJsonParseError::NoError && root.value(QStringLiteral("elements")).isArray()
        && root.value(QStringLiteral("remark")).toString().isEmpty();
}

double cross(const QPointF &a, const QPointF &b, const QPointF &c)
{
    return (b.x() - a.x()) * (c.y() - a.y()) - (b.y() - a.y()) * (c.x() - a.x());
}

double lengthTag(const QString &text)
{
    static const QRegularExpression pattern(QStringLiteral("^\\s*([0-9]+(?:\\.[0-9]+)?)\\s*(m|ft|')?\\s*$"));
    const auto match = pattern.match(text);
    if (!match.hasMatch())
    {
        return std::numeric_limits<double>::quiet_NaN();
    }
    const double value = match.captured(1).toDouble();
    return match.captured(2) == QStringLiteral("ft") || match.captured(2) == QStringLiteral("'")
        ? value * 0.3048 : value;
}

// 凹多边形使用耳切，拒绝自交和无法完整三角化的轮廓，避免生成跨越庭院的错误屋顶。
QVector<int> triangulate(QPolygonF &ring)
{
    if (ring.size() > 1 && QLineF(ring.first(), ring.last()).length() < 0.01)
    {
        ring.removeLast();
    }
    for (int i = ring.size() - 1; i >= 0 && ring.size() >= 3; --i)
    {
        const int before = (i + ring.size() - 1) % ring.size();
        const int after = (i + 1) % ring.size();
        if (QLineF(ring[before], ring[i]).length() < 0.01 || std::abs(cross(ring[before], ring[i], ring[after])) < 0.001)
        {
            ring.removeAt(i);
        }
    }
    if (ring.size() < 3 || ring.size() > 512)
    {
        return QVector<int>();
    }
    for (int i = 0; i < ring.size(); ++i)
    {
        for (int j = i + 1; j < ring.size(); ++j)
        {
            if (j == i + 1 || (i == 0 && j == ring.size() - 1))
            {
                continue;
            }
            QPointF intersection;
            if (QLineF(ring[i], ring[(i + 1) % ring.size()]).intersects(
                    QLineF(ring[j], ring[(j + 1) % ring.size()]), &intersection) == QLineF::BoundedIntersection)
            {
                return QVector<int>();
            }
        }
    }
    double area = 0;
    for (int i = 0; i < ring.size(); ++i)
    {
        const QPointF &a = ring[i];
        const QPointF &b = ring[(i + 1) % ring.size()];
        area += a.x() * b.y() - b.x() * a.y();
    }
    if (std::abs(area) < 0.1)
    {
        return QVector<int>();
    }
    if (area < 0)
    {
        std::reverse(ring.begin(), ring.end());
    }
    QVector<int> indices;
    for (int i = 0; i < ring.size(); ++i)
    {
        indices.append(i);
    }
    QVector<int> triangles;
    while (indices.size() > 3)
    {
        bool found = false;
        for (int i = 0; i < indices.size(); ++i)
        {
            const int a = indices[(i + indices.size() - 1) % indices.size()];
            const int b = indices[i];
            const int c = indices[(i + 1) % indices.size()];
            if (cross(ring[a], ring[b], ring[c]) <= 0.001)
            {
                continue;
            }
            bool contains = false;
            for (int index : indices)
            {
                if (index != a && index != b && index != c
                    && cross(ring[a], ring[b], ring[index]) >= -0.001
                    && cross(ring[b], ring[c], ring[index]) >= -0.001
                    && cross(ring[c], ring[a], ring[index]) >= -0.001)
                {
                    contains = true;
                    break;
                }
            }
            if (!contains)
            {
                triangles << a << b << c;
                indices.removeAt(i);
                found = true;
                break;
            }
        }
        if (!found)
        {
            return QVector<int>();
        }
    }
    triangles << indices[0] << indices[1] << indices[2];
    return triangles;
}

// 带洞面按所有顶点的水平分带做奇偶填充，不用跨越庭院的桥接边。
// 每个分带内边的顺序不变，因此可拆成不覆盖内洞的梯形。
QVector<QPointF> normalizedSurfaceTriangles(QVector<QPolygonF> &rings, bool normalized = false)
{
    QVector<QPointF> result;
    if (rings.size() == 1)
    {
        QPolygonF &ring = rings.first();
        const QVector<int> indices = triangulate(ring);
        for (int i = 0; i + 2 < indices.size(); i += 3)
        {
            result << ring[indices[i]] << ring[indices[i + 2]] << ring[indices[i + 1]];
        }
        return result;
    }
    QVector<double> levels;
    int points = 0;
    for (QPolygonF &ring : rings)
    {
        if (!normalized && triangulate(ring).isEmpty())
        {
            return result;
        }
        points += ring.size();
        for (const QPointF &p : ring)
        {
            levels.append(p.y());
        }
    }
    if (points > 2048)
    {
        return result;
    }
    std::sort(levels.begin(), levels.end());
    levels.erase(std::unique(levels.begin(), levels.end(), [](double a, double b) {
        return std::abs(a - b) < 0.000001;
    }), levels.end());
    for (int level = 1; level < levels.size(); ++level)
    {
        const double low = levels[level - 1];
        const double high = levels[level];
        const double middle = (low + high) * 0.5;
        QVector<QLineF> edges;
        auto at = [](const QLineF &edge, double y) {
            return edge.x1() + (edge.x2() - edge.x1()) * ((y - edge.y1()) / (edge.y2() - edge.y1()));
        };
        for (const QPolygonF &ring : rings)
        {
            for (int i = 0; i < ring.size(); ++i)
            {
                const QLineF edge(ring[i], ring[(i + 1) % ring.size()]);
                if (middle > qMin(edge.y1(), edge.y2()) && middle < qMax(edge.y1(), edge.y2()))
                {
                    edges.append(edge);
                }
            }
        }
        std::sort(edges.begin(), edges.end(), [&](const QLineF &a, const QLineF &b) {
            return at(a, middle) < at(b, middle);
        });
        if (edges.size() % 2 != 0)
        {
            return QVector<QPointF>();
        }
        for (int i = 0; i + 1 < edges.size(); i += 2)
        {
            const QPointF a(at(edges[i], low), low);
            const QPointF b(at(edges[i + 1], low), low);
            const QPointF c(at(edges[i], high), high);
            const QPointF d(at(edges[i + 1], high), high);
            if (std::abs(cross(a, c, b)) > 0.000001)
            {
                result << a << c << b;
            }
            if (std::abs(cross(b, c, d)) > 0.000001)
            {
                result << b << c << d;
            }
            if (result.size() > MaximumLayerVertices)
            {
                return QVector<QPointF>();
            }
        }
    }
    return result;
}

QVector<QPointF> surfaceTriangles(QVector<QPolygonF> rings)
{
    // 普通面保持调用者的轮廓快照，仅建筑墙体需要复用清理后的环。
    return normalizedSurfaceTriangles(rings);
}

// 水域使用奇偶扫描填充；起伏地形先裁到 DEM 单元，复杂岸线和岛洞不受建筑耳切的 512 点限制。
QVector<QPointF> waterSurfaceTriangles(const QVector<QPolygonF> &rings, int maximumVertices,
                                     const std::shared_ptr<std::atomic_bool> &cancelled, bool &limited, bool &valid)
{
    QVector<QLineF> edges;
    QVector<double> levels;
    for (const QPolygonF &ring : rings)
    {
        for (int i = 0; i < ring.size(); ++i)
        {
            const QPointF &a = ring[i];
            const QPointF &b = ring[(i + 1) % ring.size()];
            levels.append(a.y());
            if (a.y() != b.y())
            {
                edges.append(a.y() < b.y() ? QLineF(a, b) : QLineF(b, a));
            }
        }
    }
    std::sort(levels.begin(), levels.end());
    levels.erase(std::unique(levels.begin(), levels.end()), levels.end());
    std::sort(edges.begin(), edges.end(), [](const QLineF &a, const QLineF &b) {
        return a.y1() < b.y1();
    });
    QVector<QLineF> active;
    QVector<QPointF> result;
    qsizetype next = 0;
    const auto at = [](const QLineF &edge, double y) {
        return edge.x1() + (edge.x2() - edge.x1()) * ((y - edge.y1()) / (edge.y2() - edge.y1()));
    };
    for (int band = 1; band < levels.size(); ++band)
    {
        if (cancelled->load())
        {
            return QVector<QPointF>();
        }
        const double low = levels[band - 1];
        const double high = levels[band];
        const double middle = (low + high) * 0.5;
        if (high - low < 1e-8)
        {
            continue;
        }
        active.erase(std::remove_if(active.begin(), active.end(), [middle](const QLineF &edge) {
            return edge.y2() <= middle;
        }), active.end());
        while (next < edges.size() && edges[next].y1() <= middle)
        {
            if (edges[next].y2() > middle)
            {
                active.append(edges[next]);
            }
            ++next;
        }
        std::sort(active.begin(), active.end(), [&](const QLineF &a, const QLineF &b) {
            return at(a, middle) < at(b, middle);
        });
        if (active.size() % 2 != 0)
        {
            valid = false;
            return QVector<QPointF>();
        }
        for (int i = 0; i + 1 < active.size(); i += 2)
        {
            const QPointF a(at(active[i], low), low);
            const QPointF b(at(active[i + 1], low), low);
            const QPointF c(at(active[i], high), high);
            const QPointF d(at(active[i + 1], high), high);
            if (result.size() + 6 > maximumVertices)
            {
                limited = true;
                return QVector<QPointF>();
            }
            if (std::abs(cross(a, c, b)) > 1e-8)
            {
                result << a << c << b;
            }
            if (std::abs(cross(b, c, d)) > 1e-8)
            {
                result << b << c << d;
            }
        }
    }
    return result;
}

QJsonObject stringTags(const QJsonObject &properties)
{
    QJsonObject tags;
    for (auto it = properties.begin(); it != properties.end(); ++it)
    {
        if (it.value().isString() || it.value().isDouble() || it.value().isBool())
        {
            tags.insert(it.key(), it.value().toVariant().toString());
        }
    }
    if (!tags.contains(QStringLiteral("building")))
    {
        tags.insert(QStringLiteral("building"), QStringLiteral("yes"));
    }
    return tags;
}

void triangle(QVector<TerrainScene::Vertex> &vertices, const QVector3D &a, const QVector3D &b,
              const QVector3D &c, const QVector3D &color)
{
    const QVector3D points[] =
    {
        a, b, c
    };
    for (const QVector3D &point : points)
    {
        TerrainScene::Vertex vertex;
        vertex.x = point.x();
        vertex.y = point.y();
        vertex.z = point.z();
        vertex.r = color.x();
        vertex.g = color.y();
        vertex.b = color.z();
        vertices.append(vertex);
    }
}

class SceneBuilder
{
public:
    explicit SceneBuilder(const TerrainScene::Surface &surface, const std::shared_ptr<std::atomic_bool> &cancelled)
        : _surface(surface), _cancelled(cancelled)
    {
        _half = surface.span * 0.5;
        _cell = surface.span / (surface.gridSize - 1);
        _longitudeScale = MetersPerDegree * std::cos(qDegreesToRadians(surface.center.latitude()));
        _groundSurface.center = surface.center;
        _groundSurface.span = surface.span;
        _groundSurface.gridSize = surface.gridSize;
        _groundSurface.heights = surface.heights;
    }
    QPointF point(double latitude, double longitude) const
    {
        return QPointF(std::remainder(longitude - _surface.center.longitude(), 360.0) * _longitudeScale,
                       (_surface.center.latitude() - latitude) * MetersPerDegree);
    }
    bool inside(const QPointF &p, double margin = 0) const
    {
        return std::abs(p.x()) <= _half - margin && std::abs(p.y()) <= _half - margin;
    }
    void setVegetationCoverage(const QPainterPath &coverage)
    {
        _vegetationCoverage = coverage;
    }
    double ground(const QPointF &p) const
    {
        if (_surface.flatTerrain)
        {
            // 全国零高程已知为常量，不为每个轮廓点和三角形顶点重复执行 DEM 采样。
            return -_surface.baseAltitude;
        }
        // 道路、机模防穿透和动力学共用 DEM 三角面采样，边缘裁剪误差仍限制在网格内。
        return _groundSurface.altitudeAtLocal(qBound(-_half, p.x(), _half), qBound(-_half, p.y(), _half))
            - _surface.baseAltitude;
    }
    QVector3D position(const QPointF &p, double altitude) const
    {
        return QVector3D(p.x(), altitude, p.y());
    }
    QPolygonF ring(const QJsonArray &geometry, int maximumPoints = 513) const
    {
        QPolygonF result;
        if (geometry.size() < 4 || geometry.size() > maximumPoints)
        {
            return result;
        }
        for (const QJsonValue &value : geometry)
        {
            const QJsonObject coordinate = value.toObject();
            if (!coordinate.value(QStringLiteral("lat")).isDouble() || !coordinate.value(QStringLiteral("lon")).isDouble())
            {
                return QPolygonF();
            }
            const double latitude = coordinate.value(QStringLiteral("lat")).toDouble();
            const double longitude = coordinate.value(QStringLiteral("lon")).toDouble();
            if (!QGeoCoordinate(latitude, longitude).isValid())
            {
                return QPolygonF();
            }
            result.append(point(latitude, longitude));
        }
        if (QLineF(result.first(), result.last()).length() > 0.01)
        {
            return QPolygonF();
        }
        return result;
    }
    QVector<QPolygonF> geoRings(const QJsonArray &coordinates) const
    {
        QVector<QPolygonF> rings;
        for (const QJsonValue &value : coordinates)
        {
            QJsonArray geometry;
            for (const QJsonValue &item : value.toArray())
            {
                const QJsonArray p = item.toArray();
                if (p.size() < 2 || !p[0].isDouble() || !p[1].isDouble())
                {
                    return QVector<QPolygonF>();
                }
                QJsonObject coordinate;
                coordinate.insert(QStringLiteral("lat"), p[1]);
                coordinate.insert(QStringLiteral("lon"), p[0]);
                geometry.append(coordinate);
            }
            QPolygonF polygon = ring(geometry);
            if (polygon.isEmpty())
            {
                return QVector<QPolygonF>();
            }
            rings.append(polygon);
        }
        return rings;
    }
    QVector<QPolygonF> osmRings(const QJsonArray &members, int maximumPoints = 513) const
    {
        QVector<QPolygonF> parts;
        qsizetype pointCount = 0;
        for (const QJsonValue &value : members)
        {
            const QJsonObject member = value.toObject();
            if (member.value(QStringLiteral("type")).toString() != QStringLiteral("way"))
            {
                continue;
            }
            const QString role = member.value(QStringLiteral("role")).toString();
            if (!role.isEmpty() && role != QStringLiteral("outer") && role != QStringLiteral("inner"))
            {
                continue;
            }
            QPolygonF part;
            for (const QJsonValue &item : member.value(QStringLiteral("geometry")).toArray())
            {
                const QJsonObject p = item.toObject();
                if (!p.value(QStringLiteral("lat")).isDouble() || !p.value(QStringLiteral("lon")).isDouble()
                    || !QGeoCoordinate(p.value(QStringLiteral("lat")).toDouble(), p.value(QStringLiteral("lon")).toDouble()).isValid())
                {
                    return QVector<QPolygonF>();
                }
                part.append(point(p.value(QStringLiteral("lat")).toDouble(), p.value(QStringLiteral("lon")).toDouble()));
            }
            pointCount += part.size();
            if (part.size() < 2 || part.size() > maximumPoints || parts.size() >= 256
                || pointCount > qMax(513 * 256, maximumPoints))
            {
                return QVector<QPolygonF>();
            }
            parts.append(part);
        }
        QVector<QPolygonF> rings;
        while (!parts.isEmpty())
        {
            QPolygonF joined = parts.takeLast();
            while (QLineF(joined.first(), joined.last()).length() >= 0.01)
            {
                bool found = false;
                for (int i = 0; i < parts.size(); ++i)
                {
                    QPolygonF next = parts[i];
                    if (QLineF(joined.last(), next.last()).length() < 0.01)
                    {
                        std::reverse(next.begin(), next.end());
                    }
                    if (QLineF(joined.last(), next.first()).length() < 0.01)
                    {
                        next.removeFirst();
                        joined += next;
                        parts.removeAt(i);
                        found = true;
                        break;
                    }
                }
                if (!found || joined.size() > maximumPoints)
                {
                    return QVector<QPolygonF>();
                }
            }
            rings.append(joined);
        }
        return rings;
    }
    void building(QVector<QPolygonF> rings, const QJsonObject &tags, TerrainScene::Mesh &mesh) const
    {
        auto &vertices = mesh.layers[TerrainScene::Buildings];
        if (rings.isEmpty())
        {
            ++mesh.skipped;
            return;
        }
        if (mesh.buildings >= 3000 || vertices.size() >= MaximumLayerVertices)
        {
            mesh.limited = true;
            return;
        }
        QPainterPath footprint;
        footprint.setFillRule(Qt::OddEvenFill);
        QVector<int> singleRingTriangles;
        for (QPolygonF &ring : rings)
        {
            const QVector<int> indices = triangulate(ring);
            if (indices.isEmpty())
            {
                ++mesh.skipped;
                return;
            }
            footprint.addPolygon(ring);
            footprint.closeSubpath();
            if (rings.size() == 1)
            {
                singleRingTriangles = indices;
            }
        }
        const QRectF bounds(-_half, -_half, _surface.span, _surface.span);
        if (!footprint.boundingRect().intersects(bounds))
        {
            return;
        }
        // 在地形边缘裁出闭合截面，跨边界建筑不再整栋消失。
        const bool clippedToBounds = !bounds.contains(footprint.boundingRect());
        if (clippedToBounds)
        {
            QPainterPath boundary;
            boundary.addRect(bounds);
            const auto clipped = footprint.intersected(boundary).toSubpathPolygons();
            rings = clipped.toVector();
        }
        QVector<QPointF> roofTriangles;
        if (!clippedToBounds && rings.size() == 1)
        {
            // 常见单环建筑直接复用校验时的耳切结果，避免再次自交检查和三角化。
            const QPolygonF &ring = rings.first();
            roofTriangles.reserve(singleRingTriangles.size());
            for (int i = 0; i + 2 < singleRingTriangles.size(); i += 3)
            {
                roofTriangles << ring[singleRingTriangles[i]] << ring[singleRingTriangles[i + 2]]
                              << ring[singleRingTriangles[i + 1]];
            }
        }
        else
        {
            // 裁剪后的新轮廓仍需校验；未裁剪的多环继续按奇偶规则保留庭院内洞。
            roofTriangles = normalizedSurfaceTriangles(rings, !clippedToBounds);
        }
        if (roofTriangles.isEmpty())
        {
            ++mesh.skipped;
            return;
        }
        double height = lengthTag(tags.value(QStringLiteral("height")).toString());
        const bool missingHeight = !std::isfinite(height) || height <= 0;
        const bool estimated = missingHeight || tags.value(QStringLiteral("height_estimated")).toString() == QStringLiteral("true");
        if (missingHeight)
        {
            bool validLevels = false;
            const double levels = tags.value(QStringLiteral("building:levels")).toString().toDouble(&validLevels);
            height = validLevels && levels > 0 && levels <= 200 ? levels * 3.2 : 9.0;
            const QString type = tags.value(QStringLiteral("building")).toString();
            if (!validLevels && (type == QStringLiteral("garage") || type == QStringLiteral("shed") || type == QStringLiteral("roof")))
            {
                height = 3.5;
            }
        }
        const double minimum = lengthTag(tags.value(QStringLiteral("min_height")).toString());
        const double minimumHeight = std::isfinite(minimum) ? minimum : 0;
        if (height <= minimumHeight || height > 1000 || minimumHeight < 0)
        {
            ++mesh.skipped;
            return;
        }
        double base = -std::numeric_limits<double>::max();
        for (QPolygonF &ring : rings)
        {
            // 屋顶三角化已清理并校验轮廓，不再为采样基底重复执行耳切。
            for (const QPointF &p : ring)
            {
                base = qMax(base, ground(p));
            }
        }
        const QString shape = tags.value(QStringLiteral("roof:shape")).toString();
        const bool gabled = shape == QStringLiteral("gabled");
        const bool skillion = shape == QStringLiteral("skillion");
        double roofHeight = lengthTag(tags.value(QStringLiteral("roof:height")).toString());
        roofHeight = gabled || skillion ? (std::isfinite(roofHeight) ? qBound(0.0, roofHeight, height - minimumHeight)
                                                                   : qMin(3.0, (height - minimumHeight) * 0.25)) : 0;
        const QRectF roofBounds = footprint.boundingRect();
        const bool ridgeAlongX = roofBounds.width() >= roofBounds.height();
        const double acrossMin = ridgeAlongX ? roofBounds.top() : roofBounds.left();
        const double acrossSize = qMax(0.01, ridgeAlongX ? roofBounds.height() : roofBounds.width());
        const double middle = acrossMin + acrossSize * 0.5;
        auto across = [ridgeAlongX](const QPointF &p) { return ridgeAlongX ? p.y() : p.x(); };
        auto roofAt = [&](const QPointF &p) {
            const double t = qBound(0.0, (across(p) - acrossMin) / acrossSize, 1.0);
            return base + height - roofHeight + roofHeight * (gabled ? 1 - std::abs(t * 2 - 1) : (skillion ? t : 1));
        };
        QVector<TerrainScene::Vertex> generated;
        auto roofTriangle = [&](const QPointF &a, const QPointF &b, const QPointF &c) {
            if (std::abs(cross(a, b, c)) < 0.000001)
            {
                return;
            }
            const int start = generated.size();
            triangle(generated, position(a, roofAt(a)), position(b, roofAt(b)), position(c, roofAt(c)),
                     QVector3D(0.91f, 0.96f, 0.99f));
            // 屋顶使用地理投影纹理；墙体保留纯色，避免把俯视影像拉到立面。
            for (int i = start; i < generated.size(); ++i)
            {
                auto &v = generated[i];
                const double latitude = _surface.center.latitude() - v.z / MetersPerDegree;
                const double sine = std::sin(qDegreesToRadians(latitude));
                const double originSine = std::sin(qDegreesToRadians(_surface.center.latitude()));
                v.u = v.x / _longitudeScale / 360;
                v.v = -(std::log((1 + sine) / (1 - sine)) - std::log((1 + originSine) / (1 - originSine))) / (4 * M_PI);
                v.imagery = 1;
            }
        };
        for (int i = 0; i < roofTriangles.size(); i += 3)
        {
            QPolygonF face;
            face << roofTriangles[i] << roofTriangles[i + 1] << roofTriangles[i + 2];
            // 坡屋顶必须沿屋脊拆面，否则一个三角形会跨过折线而失去屋脊。
            for (int half = 0; half < (gabled ? 2 : 1); ++half)
            {
                QPolygonF clipped;
                if (gabled)
                {
                    QPointF previous = face.last();
                    for (const QPointF &current : face)
                    {
                        const double a = (across(previous) - middle) * (half == 0 ? 1 : -1);
                        const double b = (across(current) - middle) * (half == 0 ? 1 : -1);
                        if ((a >= 0) != (b >= 0))
                        {
                            clipped.append(previous + (current - previous) * (a / (a - b)));
                        }
                        if (b >= 0)
                        {
                            clipped.append(current);
                        }
                        previous = current;
                    }
                }
                else
                {
                    clipped = face;
                }
                for (int j = 1; j + 1 < clipped.size(); ++j)
                {
                    roofTriangle(clipped[0], clipped[j], clipped[j + 1]);
                }
            }
        }
        for (const QPolygonF &ring : rings)
        {
            for (int i = 0; i < ring.size(); ++i)
            {
                const QPointF a = ring[i];
                const QPointF b = ring[(i + 1) % ring.size()];
                QVector<QPointF> edge;
                edge << a;
                if (gabled && (across(a) - middle) * (across(b) - middle) < 0)
                {
                    edge << a + (b - a) * ((middle - across(a)) / (across(b) - across(a)));
                }
                edge << b;
                for (int j = 1; j < edge.size(); ++j)
                {
                    const QPointF p = edge[j - 1];
                    const QPointF q = edge[j];
                    const QVector3D bottomA = position(p, minimumHeight > 0 ? base + minimumHeight : ground(p) - 0.2);
                    const QVector3D bottomB = position(q, minimumHeight > 0 ? base + minimumHeight : ground(q) - 0.2);
                    const QVector3D topA = position(p, roofAt(p));
                    const QVector3D topB = position(q, roofAt(q));
                    const QPointF left(-(q.y() - p.y()), q.x() - p.x());
                    const double length = qMax(0.001, QLineF(p, q).length());
                    const bool reverse = footprint.contains((p + q) * 0.5 + left * (0.05 / length));
                    const QVector3D normal(left.x() / length, 0, left.y() / length);
                    const float shade = 0.78f + 0.18f * QVector3D::dotProduct(reverse ? -normal : normal, QVector3D(-0.8f, 0, 0.6f));
                    const QVector3D color = QVector3D(0.72f, 0.83f, 0.91f) * shade;
                    if (reverse)
                    {
                        triangle(generated, bottomA, topA, bottomB, color);
                        triangle(generated, topA, topB, bottomB, color);
                    }
                    else
                    {
                        triangle(generated, bottomA, bottomB, topA, color);
                        triangle(generated, topA, bottomB, topB, color);
                    }
                }
            }
        }
        if (vertices.size() + generated.size() > MaximumLayerVertices)
        {
            mesh.limited = true;
            return;
        }
        vertices += generated;
        ++mesh.buildings;
        mesh.estimatedBuildings += estimated ? 1 : 0;
    }

    // 将道路、面状地物逐片裁剪到 DEM 三角形，长道路和水面不会穿进山坡。
    void drape(const QPointF &a, const QPointF &b, const QPointF &c, const QVector3D &color,
               double offset, QVector<TerrainScene::Vertex> &vertices, bool &limited) const
    {
        if (vertices.size() >= MaximumLayerVertices)
        {
            limited = true;
            return;
        }
        const double left = qMax(-_half, qMin(a.x(), qMin(b.x(), c.x())));
        const double right = qMin(_half, qMax(a.x(), qMax(b.x(), c.x())));
        const double top = qMax(-_half, qMin(a.y(), qMin(b.y(), c.y())));
        const double bottom = qMin(_half, qMax(a.y(), qMax(b.y(), c.y())));
        if (left >= right || top >= bottom)
        {
            return;
        }
        const int last = _surface.gridSize - 2;
        const int firstZ = qBound(0, static_cast<int>((top + _half) / _cell), last);
        const int lastZ = qBound(0, static_cast<int>((bottom + _half) / _cell), last);
        // 三角形经三个半平面裁剪最多六点；固定缓冲避免每个 DEM 单元的堆分配。
        struct ClipPolygon
        {
            std::array<QPointF, 8> points;
            int size = 0;
        };
        ClipPolygon source;
        source.points[0] = a;
        source.points[1] = b;
        source.points[2] = c;
        source.size = 3;
        const auto clip = [](const ClipPolygon &polygon, const QPointF &start, const QPointF &end) {
            ClipPolygon clipped;
            if (polygon.size == 0)
            {
                return clipped;
            }
            QPointF previous = polygon.points[polygon.size - 1];
            double previousSide = cross(start, end, previous);
            for (int i = 0; i < polygon.size; ++i)
            {
                const QPointF &current = polygon.points[i];
                const double side = cross(start, end, current);
                if ((side >= 0) != (previousSide >= 0))
                {
                    clipped.points[clipped.size++] = previous
                        + (current - previous) * (previousSide / (previousSide - side));
                }
                if (side >= 0)
                {
                    clipped.points[clipped.size++] = current;
                }
                previous = current;
                previousSide = side;
            }
            return clipped;
        };
        if (_surface.flatTerrain)
        {
            // 零高程平面只需裁到分块边界，不再逐 DEM 单元拆成大量共面三角形。
            ClipPolygon polygon = clip(source, QPointF(-_half, -_half), QPointF(_half, -_half));
            polygon = clip(polygon, QPointF(_half, -_half), QPointF(_half, _half));
            polygon = clip(polygon, QPointF(_half, _half), QPointF(-_half, _half));
            polygon = clip(polygon, QPointF(-_half, _half), QPointF(-_half, -_half));
            for (int i = 1; i + 1 < polygon.size; ++i)
            {
                if (_cancelled->load())
                {
                    return;
                }
                if (vertices.size() + 3 > MaximumLayerVertices)
                {
                    limited = true;
                    return;
                }
                const auto &points = polygon.points;
                if (std::abs(cross(points[0], points[i], points[i + 1])) > 0.00001)
                {
                    triangle(vertices, position(points[0], ground(points[0]) + offset),
                             position(points[i], ground(points[i]) + offset),
                             position(points[i + 1], ground(points[i + 1]) + offset), color);
                }
            }
            return;
        }
        for (int z = firstZ; z <= lastZ; ++z)
        {
            if (_cancelled->load())
            {
                return;
            }
            // 狭长斜道路只访问当前行相交的列，避免遍历整个三角形包围盒。
            const double rowTop = z * _cell - _half;
            const double rowBottom = rowTop + _cell;
            const ClipPolygon strip = clip(clip(source, QPointF(0, rowTop), QPointF(1, rowTop)),
                                           QPointF(1, rowBottom), QPointF(0, rowBottom));
            if (strip.size < 3)
            {
                continue;
            }
            double rowLeft = strip.points[0].x();
            double rowRight = rowLeft;
            for (int i = 1; i < strip.size; ++i)
            {
                rowLeft = qMin(rowLeft, strip.points[i].x());
                rowRight = qMax(rowRight, strip.points[i].x());
            }
            if (rowRight < left || rowLeft > right)
            {
                continue;
            }
            const int firstX = qBound(0, static_cast<int>((qMax(left, rowLeft) + _half - 1e-7) / _cell), last);
            const int lastX = qBound(0, static_cast<int>((qMin(right, rowRight) + _half + 1e-7) / _cell), last);
            for (int x = firstX; x <= lastX; ++x)
            {
                const QPointF northWest(x * _cell - _half, z * _cell - _half);
                const QPointF northEast = northWest + QPointF(_cell, 0);
                const QPointF southWest = northWest + QPointF(0, _cell);
                const QPointF southEast = northWest + QPointF(_cell, _cell);
                const QPointF cells[2][3] =
                {
                    {
                        northWest, northEast, southWest
                    },
                    {
                        northEast, southEast, southWest
                    }
                };
                for (int half = 0; half < 2; ++half)
                {
                    ClipPolygon polygon = source;
                    for (int edge = 0; edge < 3 && polygon.size > 0; ++edge)
                    {
                        polygon = clip(polygon, cells[half][edge], cells[half][(edge + 1) % 3]);
                    }
                    for (int i = 1; i + 1 < polygon.size; ++i)
                    {
                        if (vertices.size() + 3 > MaximumLayerVertices)
                        {
                            limited = true;
                            return;
                        }
                        const auto &points = polygon.points;
                        if (std::abs(cross(points[0], points[i], points[i + 1])) > 0.00001)
                        {
                            triangle(vertices, position(points[0], ground(points[0]) + offset),
                                     position(points[i], ground(points[i]) + offset),
                                     position(points[i + 1], ground(points[i + 1]) + offset), color);
                        }
                    }
                }
            }
        }
    }

    void road(const QJsonArray &geometry, const QJsonObject &tags, TerrainScene::Mesh &mesh) const
    {
        if (geometry.size() < 2 || geometry.size() > 2048
            || tags.value(QStringLiteral("tunnel")).toString() == QStringLiteral("yes")
            || tags.value(QStringLiteral("bridge")).toString() == QStringLiteral("yes")
            || tags.value(QStringLiteral("location")).toString() == QStringLiteral("underground"))
        {
            return;
        }
        if (mesh.roads >= 600)
        {
            mesh.limited = true;
            return;
        }
        const QString type = tags.value(QStringLiteral("highway")).toString();
        double width = lengthTag(tags.value(QStringLiteral("width")).toString());
        if (!std::isfinite(width) || width <= 0)
        {
            width = type == QStringLiteral("motorway") || type == QStringLiteral("trunk") ? 14
                : (type == QStringLiteral("primary") || type == QStringLiteral("secondary") ? 10
                : (type == QStringLiteral("footway") || type == QStringLiteral("path") || type == QStringLiteral("cycleway") ? 2.5 : 6));
        }
        width = qBound(1.0, width, 30.0);
        auto &vertices = mesh.layers[TerrainScene::Roads];
        const int initialSize = vertices.size();
        const QVector3D color(0.37f, 0.46f, 0.55f);
        const double halfWidth = width * 0.5;
        // 相邻路段共享斜接边后再裁到分块范围：逐段独立四边形会在每个拐点留下楔形裂缝，
        // 近景跟随和转弯时这些细缝边缘会持续闪烁。尖角限制为两倍半宽，避免长尖刺。
        QVector<QPointF> run;
        const auto flushRun = [&]() {
            if (run.size() < 2)
            {
                run.clear();
                return;
            }
            QVector<QPointF> offsets(run.size());
            for (qsizetype index = 0; index < run.size(); ++index)
            {
                const QPointF before = index > 0 ? run[index] - run[index - 1] : QPointF();
                const QPointF after = index + 1 < run.size() ? run[index + 1] - run[index] : QPointF();
                const double beforeLength = std::hypot(before.x(), before.y());
                const double afterLength = std::hypot(after.x(), after.y());
                const QPointF beforeUnit = beforeLength > 0 ? before / beforeLength : QPointF();
                const QPointF afterUnit = afterLength > 0 ? after / afterLength : QPointF();
                QPointF tangent = beforeUnit + afterUnit;
                if (std::hypot(tangent.x(), tangent.y()) < 0.1)
                {
                    tangent = afterLength > 0 ? afterUnit : beforeUnit;
                }
                const double tangentLength = std::hypot(tangent.x(), tangent.y());
                if (tangentLength <= 0)
                {
                    offsets[index] = QPointF();
                    continue;
                }
                tangent /= tangentLength;
                const QPointF normal(-tangent.y(), tangent.x());
                const QPointF referenceNormal = afterLength > 0 ? QPointF(-afterUnit.y(), afterUnit.x())
                                                               : QPointF(-beforeUnit.y(), beforeUnit.x());
                const double denominator = std::abs(normal.x() * referenceNormal.x() + normal.y() * referenceNormal.y());
                offsets[index] = normal * qMin(halfWidth * 2, halfWidth / qMax(0.5, denominator));
            }
            for (qsizetype index = 1; index < run.size(); ++index)
            {
                const QPointF a = run[index - 1] + offsets[index - 1];
                const QPointF b = run[index - 1] - offsets[index - 1];
                const QPointF c = run[index] + offsets[index];
                const QPointF d = run[index] - offsets[index];
                drape(a, b, c, color, TerrainScene::GroundOverlayOffset, vertices, mesh.limited);
                drape(c, b, d, color, TerrainScene::GroundOverlayOffset, vertices, mesh.limited);
                if (vertices.size() >= MaximumLayerVertices)
                {
                    mesh.limited = true;
                    break;
                }
            }
            run.clear();
        };
        for (const QJsonValue &value : geometry)
        {
            const QJsonObject node = value.toObject();
            if (!node.value(QStringLiteral("lat")).isDouble() || !node.value(QStringLiteral("lon")).isDouble())
            {
                flushRun();
                continue;
            }
            const double latitude = node.value(QStringLiteral("lat")).toDouble();
            const double longitude = node.value(QStringLiteral("lon")).toDouble();
            if (!QGeoCoordinate(latitude, longitude).isValid())
            {
                flushRun();
                continue;
            }
            const QPointF current = point(latitude, longitude);
            if (!run.isEmpty())
            {
                const double distance = QLineF(run.last(), current).length();
                if (distance < 0.1)
                {
                    continue;
                }
                if (distance > 100000)
                {
                    // 异常跳点不能把道路横穿整块图；断开后从新点继续。
                    flushRun();
                }
            }
            run.append(current);
        }
        flushRun();
        mesh.roads += vertices.size() > initialSize ? 1 : 0;
    }

    void waterway(const QJsonArray &geometry, const QJsonObject &tags, TerrainScene::Mesh &mesh) const
    {
        if (geometry.size() < 2 || geometry.size() > 2048 || tags.value(QStringLiteral("tunnel")).toString() == QStringLiteral("yes")
            || tags.value(QStringLiteral("tunnel")).toString() == QStringLiteral("culvert")
            || tags.value(QStringLiteral("location")).toString() == QStringLiteral("underground"))
        {
            return;
        }
        if (mesh.waterways >= 300)
        {
            mesh.limited = true;
            return;
        }
        auto &vertices = mesh.layers[TerrainScene::Waterways];
        const qsizetype initial = vertices.size();
        for (int index = 1; index < geometry.size(); ++index)
        {
            if (_cancelled->load())
            {
                return;
            }
            const QJsonObject first = geometry[index - 1].toObject();
            const QJsonObject second = geometry[index].toObject();
            if (!first.value(QStringLiteral("lat")).isDouble() || !first.value(QStringLiteral("lon")).isDouble()
                || !second.value(QStringLiteral("lat")).isDouble() || !second.value(QStringLiteral("lon")).isDouble())
            {
                continue;
            }
            const QGeoCoordinate firstCoordinate(first.value(QStringLiteral("lat")).toDouble(), first.value(QStringLiteral("lon")).toDouble());
            const QGeoCoordinate secondCoordinate(second.value(QStringLiteral("lat")).toDouble(), second.value(QStringLiteral("lon")).toDouble());
            if (!firstCoordinate.isValid() || !secondCoordinate.isValid())
            {
                continue;
            }
            const QPointF start = point(firstCoordinate.latitude(), firstCoordinate.longitude());
            const QPointF delta = point(secondCoordinate.latitude(), secondCoordinate.longitude()) - start;
            if (std::hypot(delta.x(), delta.y()) > 100000)
            {
                // 与道路相同，拒绝异常长的相邻点连接，避免跨日期线等数据产生穿城的假河段。
                continue;
            }
            double begin = 0;
            double end = 1;
            const auto clip = [&begin, &end](double p, double q) {
                if (std::abs(p) < 1e-12)
                {
                    return q >= 0;
                }
                if (p < 0)
                {
                    begin = qMax(begin, q / p);
                }
                else
                {
                    end = qMin(end, q / p);
                }
                return begin < end;
            };
            if (!clip(-delta.x(), start.x() + _half) || !clip(delta.x(), _half - start.x())
                || !clip(-delta.y(), start.y() + _half) || !clip(delta.y(), _half - start.y()))
            {
                continue;
            }
            const QPointF a = start + delta * begin;
            const QPointF b = start + delta * end;
            const QPointF direction = b - a;
            if (QLineF(a, b).length() < 0.01)
            {
                continue;
            }
            QVector<double> cuts;
            cuts << 0 << 1;
            const auto split = [this, &cuts](double value, double change, double origin, int cells) {
                if (std::abs(change) < 1e-12)
                {
                    return;
                }
                const int first = qMax(1, int(std::ceil((qMin(value, value + change) - origin) / _cell)));
                const int last = qMin(cells - 1, int(std::floor((qMax(value, value + change) - origin) / _cell)));
                for (int crossing = first; crossing <= last; ++crossing)
                {
                    const double fraction = (origin + crossing * _cell - value) / change;
                    if (fraction > 0 && fraction < 1)
                    {
                        cuts.append(fraction);
                    }
                }
            };
            // 沿 DEM 网格线和三角形对角线分段，避免长中心线穿入起伏地形。
            split(a.x(), direction.x(), -_half, _surface.gridSize - 1);
            split(a.y(), direction.y(), -_half, _surface.gridSize - 1);
            split(a.x() + a.y(), direction.x() + direction.y(), -2 * _half, 2 * (_surface.gridSize - 1));
            std::sort(cuts.begin(), cuts.end());
            cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
            for (int segment = 1; segment < cuts.size(); ++segment)
            {
                if (vertices.size() + 2 > MaximumLayerVertices)
                {
                    mesh.limited = true;
                    break;
                }
                for (int endpoint = segment - 1; endpoint <= segment; ++endpoint)
                {
                    const QPointF p = a + direction * cuts[endpoint];
                    TerrainScene::Vertex vertex;
                    vertex.x = float(p.x());
                    vertex.y = float(ground(p) + TerrainScene::GroundOverlayOffset);
                    vertex.z = float(p.y());
                    vertex.r = 0.16f;
                    vertex.g = 0.60f;
                    vertex.b = 0.88f;
                    vertices.append(vertex);
                }
            }
            if (mesh.limited && vertices.size() + 2 > MaximumLayerVertices)
            {
                break;
            }
        }
        mesh.waterways += vertices.size() > initial ? 1 : 0;
    }

    void tree(const QPointF &p, double height, double radius, TerrainScene::Mesh &mesh, bool symbolic, bool local = false) const
    {
        if (!inside(p, radius) || (!local && _vegetationCoverage.contains(p)))
        {
            return;
        }
        if ((local && mesh.localTrees >= MaximumLocalTrees) || (!local && mesh.trees - mesh.localTrees >= MaximumTrees))
        {
            mesh.limited = true;
            return;
        }
        auto &vertices = mesh.layers[TerrainScene::Vegetation];
        if (vertices.size() + 72 > MaximumLayerVertices)
        {
            mesh.limited = true;
            return;
        }
        const double base = ground(p);
        const QVector3D top = position(p, base + height);
        const QVector3D bottom = position(p, base + height * 0.25);
        for (int side = 0; side < 6; ++side)
        {
            const double angle = side * M_PI / 3;
            const double nextAngle = (side + 1) * M_PI / 3;
            const QPointF first = p + QPointF(std::cos(angle) * radius, std::sin(angle) * radius);
            const QPointF second = p + QPointF(std::cos(nextAngle) * radius, std::sin(nextAngle) * radius);
            const QVector3D a = position(first, base + height * 0.62);
            const QVector3D b = position(second, base + height * 0.62);
            const float shade = 0.82f + 0.16f * std::cos(angle);
            const QVector3D color = QVector3D(0.27f, 0.64f, 0.40f) * shade;
            triangle(vertices, a, top, b, color);
            triangle(vertices, a, b, bottom, color * 0.9f);
        }
        const double trunk = qMin(0.4, radius * 0.13);
        for (int side = 0; side < 4; ++side)
        {
            const double angle = side * M_PI * 0.5;
            const double nextAngle = (side + 1) * M_PI * 0.5;
            const QPointF first = p + QPointF(std::cos(angle) * trunk, std::sin(angle) * trunk);
            const QPointF second = p + QPointF(std::cos(nextAngle) * trunk, std::sin(nextAngle) * trunk);
            const QVector3D a = position(first, base);
            const QVector3D b = position(second, base);
            const QVector3D c = position(first, base + height * 0.5);
            const QVector3D d = position(second, base + height * 0.5);
            triangle(vertices, a, b, c, QVector3D(0.42f, 0.30f, 0.19f));
            triangle(vertices, c, b, d, QVector3D(0.42f, 0.30f, 0.19f));
        }
        ++mesh.trees;
        mesh.symbolicTrees += symbolic ? 1 : 0;
        mesh.localTrees += local ? 1 : 0;
        mesh.localForestTrees += local ? 1 : 0;
    }

    void crown(QVector<QPolygonF> rings, double height, double crownBase, TerrainScene::Mesh &mesh) const
    {
        QPainterPath outline;
        outline.setFillRule(Qt::OddEvenFill);
        for (const QPolygonF &ring : rings)
        {
            outline.addPolygon(ring);
            outline.closeSubpath();
        }
        QPainterPath boundary;
        boundary.addRect(QRectF(-_half, -_half, _surface.span, _surface.span));
        rings = outline.intersected(boundary).toSubpathPolygons().toVector();
        if (rings.isEmpty())
        {
            return;
        }
        const auto triangles = surfaceTriangles(rings);
        if (triangles.isEmpty())
        {
            ++mesh.skipped;
            return;
        }
        if (mesh.localTrees >= MaximumLocalTrees)
        {
            mesh.limited = true;
            return;
        }
        // 选取冠体内面积最大的三角形重心作为示意树干位置，避免树干落进凹区或内洞。
        QPointF anchor;
        double largest = 0;
        for (int i = 0; i < triangles.size(); i += 3)
        {
            const double size = std::abs(cross(triangles[i], triangles[i + 1], triangles[i + 2]));
            if (size > largest)
            {
                largest = size;
                anchor = (triangles[i] + triangles[i + 1] + triangles[i + 2]) / 3;
            }
        }
        const double base = ground(anchor);
        QVector<TerrainScene::Vertex> generated;
        for (int i = 0; i < triangles.size(); i += 3)
        {
            triangle(generated, position(triangles[i], base + height), position(triangles[i + 1], base + height),
                     position(triangles[i + 2], base + height), QVector3D(0.25f, 0.60f, 0.30f));
            triangle(generated, position(triangles[i], base + crownBase), position(triangles[i + 2], base + crownBase),
                     position(triangles[i + 1], base + crownBase), QVector3D(0.15f, 0.38f, 0.20f));
        }
        for (QPolygonF ring : rings)
        {
            if (ring.size() > 1 && QLineF(ring.first(), ring.last()).length() < 0.01)
            {
                ring.removeLast();
            }
            for (int i = 0; i < ring.size(); ++i)
            {
                const QPointF a = ring[i];
                const QPointF b = ring[(i + 1) % ring.size()];
                const QPointF left(-(b.y() - a.y()), b.x() - a.x());
                const bool reverse = outline.contains((a + b) * 0.5 + left * (0.05 / qMax(0.001, QLineF(a, b).length())));
                const QVector3D lowerA = position(a, base + crownBase);
                const QVector3D lowerB = position(b, base + crownBase);
                const QVector3D upperA = position(a, base + height);
                const QVector3D upperB = position(b, base + height);
                if (reverse)
                {
                    triangle(generated, lowerA, upperA, lowerB, QVector3D(0.19f, 0.48f, 0.25f));
                    triangle(generated, upperA, upperB, lowerB, QVector3D(0.19f, 0.48f, 0.25f));
                }
                else
                {
                    triangle(generated, lowerA, lowerB, upperA, QVector3D(0.19f, 0.48f, 0.25f));
                    triangle(generated, upperA, lowerB, upperB, QVector3D(0.19f, 0.48f, 0.25f));
                }
            }
        }
        const double radius = qMin(0.35, std::sqrt(largest) * 0.025);
        for (int side = 0; side < 6 && crownBase > 0; ++side)
        {
            const double angle = side * M_PI / 3;
            const double next = (side + 1) * M_PI / 3;
            const QPointF a = anchor + QPointF(std::cos(angle), std::sin(angle)) * radius;
            const QPointF b = anchor + QPointF(std::cos(next), std::sin(next)) * radius;
            triangle(generated, position(a, base), position(a, base + crownBase), position(b, base), QVector3D(0.40f, 0.28f, 0.16f));
            triangle(generated, position(a, base + crownBase), position(b, base + crownBase), position(b, base), QVector3D(0.40f, 0.28f, 0.16f));
        }
        auto &vertices = mesh.layers[TerrainScene::Vegetation];
        if (vertices.size() + generated.size() > MaximumLayerVertices)
        {
            mesh.limited = true;
            return;
        }
        vertices += generated;
        ++mesh.trees;
        ++mesh.localTrees;
        ++mesh.localCrowns;
    }

    void forest(const QVector<QPolygonF> &rings, double height, double spacing, TerrainScene::Mesh &mesh) const
    {
        if (rings.isEmpty())
        {
            return;
        }
        QPainterPath footprint;
        footprint.setFillRule(Qt::OddEvenFill);
        for (const QPolygonF &ring : rings)
        {
            footprint.addPolygon(ring);
            footprint.closeSubpath();
        }
        const QRectF bounds = footprint.boundingRect().intersected(QRectF(-_half, -_half, _surface.span, _surface.span));
        if (bounds.isEmpty())
        {
            return;
        }
        area(rings, false, false, mesh);
        ++mesh.localForests;
        const QPointF origin = rings.first().first();
        const double radius = qBound(0.8, height * 0.35, 8.0);
        int attempts = 0;
        // 格点锚定要素本身；相机平移后不会以新的地形原点重新随机种树。
        for (double z = origin.y() + std::ceil((bounds.top() - origin.y()) / spacing) * spacing; z < bounds.bottom(); z += spacing)
        {
            for (double x = origin.x() + std::ceil((bounds.left() - origin.x()) / spacing) * spacing; x < bounds.right(); x += spacing)
            {
                if (_cancelled->load() || ++attempts > 20000 || mesh.localTrees >= MaximumLocalTrees)
                {
                    mesh.limited = mesh.limited || attempts > 20000 || mesh.localTrees >= MaximumLocalTrees;
                    return;
                }
                if (footprint.contains(QRectF(x - radius, z - radius, radius * 2, radius * 2)))
                {
                    tree(QPointF(x, z), height, radius, mesh, true, true);
                }
            }
        }
    }

    void roadArea(const QVector<QPolygonF> &rings, TerrainScene::Mesh &mesh) const
    {
        const auto triangles = surfaceTriangles(rings);
        if (triangles.isEmpty())
        {
            ++mesh.skipped;
            return;
        }
        auto &vertices = mesh.layers[TerrainScene::Roads];
        const int initial = vertices.size();
        for (int i = 0; i < triangles.size(); i += 3)
        {
            if (_cancelled->load())
            {
                return;
            }
            drape(triangles[i], triangles[i + 1], triangles[i + 2], QVector3D(0.37f, 0.46f, 0.55f),
                  TerrainScene::GroundOverlayOffset, vertices, mesh.limited);
        }
        mesh.roads += vertices.size() > initial ? 1 : 0;
    }

    void waterArea(const QPainterPath &region, TerrainScene::Mesh &mesh) const
    {
        QVector<TerrainScene::Vertex> generated;
        const qsizetype available = MaximumLayerVertices - mesh.layers[TerrainScene::Water].size();
        if (_surface.flatTerrain)
        {
            // 平面水域优先整片三角化并保留岛洞；复杂岸线超额或异常时回退原有分格流程。
            bool limited = false;
            bool valid = true;
            const auto points = waterSurfaceTriangles(region.toSubpathPolygons().toVector(), int(available),
                                                      _cancelled, limited, valid);
            if (_cancelled->load())
            {
                return;
            }
            if (valid && !limited)
            {
                generated.reserve(points.size());
                const double altitude = -_surface.baseAltitude + TerrainScene::GroundOverlayOffset;
                for (int i = 0; i + 2 < points.size(); i += 3)
                {
                    if (_cancelled->load())
                    {
                        return;
                    }
                    triangle(generated, position(points[i], altitude), position(points[i + 1], altitude),
                             position(points[i + 2], altitude), QVector3D(0.16f, 0.60f, 0.88f));
                }
                if (!generated.isEmpty() && !_cancelled->load())
                {
                    mesh.layers[TerrainScene::Water] += generated;
                    ++mesh.areas;
                    ++mesh.waterAreas;
                }
                return;
            }
        }
        const QRectF bounds = region.boundingRect();
        const int last = _surface.gridSize - 2;
        const int firstZ = qBound(0, int(std::floor((bounds.top() + _half) / _cell)), last);
        const int lastZ = qBound(0, int(std::floor((bounds.bottom() + _half) / _cell)), last);
        for (int z = firstZ; z <= lastZ; ++z)
        {
            if (_cancelled->load())
            {
                return;
            }
            QPainterPath strip;
            strip.addRect(QRectF(-_half, z * _cell - _half, _surface.span, _cell));
            // 先按行裁剪，避免每个单元反复扫描整条长河的全部岸线。
            const QPainterPath row = region.intersected(strip);
            if (row.isEmpty())
            {
                continue;
            }
            const QRectF rowBounds = row.boundingRect();
            const int firstX = qBound(0, int(std::floor((rowBounds.left() + _half) / _cell)), last);
            const int lastX = qBound(0, int(std::floor((rowBounds.right() + _half) / _cell)), last);
            for (int x = firstX; x <= lastX; ++x)
            {
                if (_cancelled->load())
                {
                    return;
                }
                const QPointF a(x * _cell - _half, z * _cell - _half);
                const QPointF b = a + QPointF(_cell, 0);
                const QPointF c = a + QPointF(0, _cell);
                const QPointF d = a + QPointF(_cell, _cell);
                const QPointF cells[2][3] =
                {
                    {
                        a, c, b
                    },
                    {
                        b, c, d
                    }
                };
                const bool full = row.contains(QRectF(a, d));
                for (int half = 0; half < 2; ++half)
                {
                    QVector<QPointF> points;
                    bool limited = false;
                    bool valid = true;
                    if (full)
                    {
                        points << cells[half][0] << cells[half][1] << cells[half][2];
                    }
                    else
                    {
                        QPolygonF cell;
                        cell << cells[half][0] << cells[half][1] << cells[half][2];
                        QPainterPath boundary;
                        boundary.addPolygon(cell);
                        boundary.closeSubpath();
                        const auto clipped = row.intersected(boundary).toSubpathPolygons().toVector();
                        points = waterSurfaceTriangles(clipped, int(available - generated.size()), _cancelled, limited, valid);
                    }
                    if (!valid)
                    {
                        // 裁剪轮廓异常时不发布已有单元，避免仅留下带缺口的部分水面。
                        ++mesh.skipped;
                        return;
                    }
                    if (limited || generated.size() + points.size() > available)
                    {
                        // 达到预算时整片不提交，不能保留只画了一半的湖面或河面。
                        mesh.limited = true;
                        ++mesh.skipped;
                        return;
                    }
                    for (int i = 0; i + 2 < points.size(); i += 3)
                    {
                        // 水域是 DEM 上的可视化覆盖层，不从局部岸线中位数推测水平水位。
                        triangle(generated, position(points[i], ground(points[i]) + TerrainScene::GroundOverlayOffset),
                                 position(points[i + 1], ground(points[i + 1]) + TerrainScene::GroundOverlayOffset),
                                 position(points[i + 2], ground(points[i + 2]) + TerrainScene::GroundOverlayOffset),
                                 QVector3D(0.16f, 0.60f, 0.88f));
                    }
                }
            }
        }
        if (!generated.isEmpty() && !_cancelled->load())
        {
            mesh.layers[TerrainScene::Water] += generated;
            ++mesh.areas;
            ++mesh.waterAreas;
        }
    }

    void area(QVector<QPolygonF> rings, bool water, bool forest, TerrainScene::Mesh &mesh) const
    {
        // 水域独立配额，不能因附近绿地先达到上限而整片漏掉河流与湖泊。
        if ((water ? mesh.waterAreas : mesh.areas - mesh.waterAreas) >= 160)
        {
            mesh.limited = true;
            return;
        }
        QPainterPath region;
        region.setFillRule(Qt::OddEvenFill);
        for (const QPolygonF &ring : rings)
        {
            region.addPolygon(ring);
            region.closeSubpath();
        }
        QPainterPath boundary;
        boundary.addRect(QRectF(-_half, -_half, _surface.span, _surface.span));
        region = region.intersected(boundary);
        if (water)
        {
            waterArea(region, mesh);
            return;
        }
        rings = region.toSubpathPolygons().toVector();
        if (rings.isEmpty())
        {
            return;
        }
        const QVector<QPointF> triangles = surfaceTriangles(rings);
        if (triangles.isEmpty())
        {
            ++mesh.skipped;
            return;
        }
        auto &vertices = mesh.layers[TerrainScene::Vegetation];
        const int initialSize = vertices.size();
        const QVector3D color(0.63f, 0.80f, 0.58f);
        QPainterPath footprint;
        footprint.setFillRule(Qt::OddEvenFill);
        for (const QPolygonF &ring : rings)
        {
            footprint.addPolygon(ring);
            footprint.closeSubpath();
        }
        for (int i = 0; i < triangles.size(); i += 3)
        {
            if (_cancelled->load())
            {
                return;
            }
            // 绿地是贴地分类，不能沿用 30 cm 抬升，否则会盖住只有 1 cm 间隙的道路。
            drape(triangles[i], triangles[i + 1], triangles[i + 2], color,
                  TerrainScene::LandCoverOffset, vertices, mesh.limited);
        }
        mesh.areas += vertices.size() > initialSize ? 1 : 0;
        if (forest)
        {
            const QRectF bounds = footprint.boundingRect().intersected(QRectF(-_half, -_half, _surface.span, _surface.span));
            // 林地只有面状分类时，规则稀疏树冠仅作示意，不冒充逐株测绘点。
            const double spacing = qMax(45.0, _surface.span / 30);
            int attempts = 0;
            for (double z = std::ceil(bounds.top() / spacing) * spacing; z < bounds.bottom(); z += spacing)
            {
                for (double x = std::ceil(bounds.left() / spacing) * spacing; x < bounds.right(); x += spacing)
                {
                    if (++attempts > 1200 || mesh.symbolicTrees - mesh.localForestTrees >= 120 || mesh.trees - mesh.localTrees >= MaximumTrees)
                    {
                        return;
                    }
                    const QPointF p(x, z);
                    if (footprint.contains(p))
                    {
                        tree(p, 7, 3.3, mesh, true);
                    }
                }
            }
        }
    }

private:
    const TerrainScene::Surface &_surface;
    SimulationTerrain _groundSurface;
    const std::shared_ptr<std::atomic_bool> _cancelled;
    QPainterPath _vegetationCoverage;
    double _half = 0;
    double _cell = 1;
    double _longitudeScale = 1;
};
}

struct TerrainScene::CityTileCache
{
    struct Entry
    {
        std::shared_ptr<const Mesh> mesh;
        qint64 bytes = 0;
        quint64 lastUse = 0;
    };
    QMutex mutex;
    QHash<QString, Entry> entries;
    // 活跃网格由视图持有；弱引用允许它们超出 LRU 容量时仍直接复用，不额外常驻一份。
    QHash<QString, std::weak_ptr<const Mesh>> visible;
    qint64 bytes = 0;
    quint64 clock = 0;
    quint64 epoch = 0;
};

struct TerrainScene::CityTileProgress
{
    QMutex mutex;
    Mesh mesh;
    bool dirty = false;
};

TerrainScene::Mesh TerrainScene::buildCityTiles(const Surface &surface, const QString &sourceKey,
    const std::shared_ptr<CityTileCache> &cache, const std::shared_ptr<std::atomic_bool> &cancelled,
    const std::shared_ptr<CityTileProgress> &progress)
{
    constexpr double TileSpan = CityTileSpanMeters;
    constexpr qint64 CacheBytes = 64 * 1024 * 1024;
    constexpr qsizetype ActiveVertices = MaximumLayerVertices * LayerCount;
    QElapsedTimer timer;
    timer.start();
    QElapsedTimer progressTimer;
    progressTimer.start();
    struct Candidate
    {
        QString key;
        QGeoCoordinate center;
        double distance = 0;
        bool retained = false;
        bool containsCenter = false;
        bool inView = true;
    };
    const QFileInfo sourceBefore(surface.cityDatabase);
    if (!sourceBefore.isFile())
    {
        Mesh failed;
        failed.error = tr("城市数据库不存在：%1").arg(surface.cityDatabase);
        return failed;
    }
    if (citySourceKey(surface.cityDatabase) != sourceKey)
    {
        Mesh failed;
        failed.error = tr("城市数据库来源已变化，请重新加载");
        return failed;
    }
    quint64 epoch = 0;
    {
        QMutexLocker lock(&cache->mutex);
        epoch = cache->epoch;
        // 连续拖动可能一直取消任务，也要及时清理已经失效的分批快照弱引用。
        for (auto it = cache->visible.begin(); it != cache->visible.end();)
        {
            if (it->expired())
            {
                it = cache->visible.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
    // 纬向固定为 2 km，同一纬度行按其中心纬度确定经向步长；编号与相机原点无关。
    const double latitudeStep = TileSpan / MetersPerDegree;
    const int tileGrid = surface.gridSize == 129 ? 33 : (surface.gridSize == 65 ? 17 : 9);
    QVector<QPoint> tileCoordinates = surface.viewTiles;
    if (!surface.viewDependent)
    {
        // 没有相机信息的调用方继续按原来的中心范围加载，显式空视野则不回退查询背后的区域。
        const double north = surface.span * 0.5 / MetersPerDegree;
        const double east = north / std::cos(qDegreesToRadians(surface.center.latitude()));
        const int firstRow = int(std::floor((surface.center.latitude() - north) / latitudeStep));
        const int lastRow = int(std::floor((surface.center.latitude() + north) / latitudeStep));
        for (int row = firstRow; row <= lastRow; ++row)
        {
            const double latitude = (row + 0.5) * latitudeStep;
            const double longitudeStep = latitudeStep / std::cos(qDegreesToRadians(latitude));
            const int firstColumn = int(std::floor((surface.center.longitude() - east + 180) / longitudeStep));
            const int lastColumn = int(std::floor((surface.center.longitude() + east + 180) / longitudeStep));
            for (int column = firstColumn; column <= lastColumn; ++column)
            {
                tileCoordinates.append(QPoint(column, row));
            }
        }
    }
    const QGeoCoordinate focus = surface.viewFocus.isValid() ? surface.viewFocus : surface.center;
    QVector<Candidate> candidates;
    for (const auto &coordinate : tileCoordinates)
    {
        const int row = coordinate.y();
        const int column = coordinate.x();
        const double latitude = (row + 0.5) * latitudeStep;
        const double longitudeStep = latitudeStep / std::cos(qDegreesToRadians(latitude));
        Candidate candidate;
        candidate.center = QGeoCoordinate(latitude, -180 + (column + 0.5) * longitudeStep);
        if (!candidate.center.isValid())
        {
            continue;
        }
        const QString id = QStringLiteral("%1/%2").arg(row).arg(column);
        candidate.key = sourceKey + QStringLiteral("/%1/%2/").arg(epoch).arg(tileGrid) + id;
        candidate.distance = focus.distanceTo(candidate.center);
        candidate.retained = surface.retainedTileKeys.contains(candidate.key);
        candidate.inView = !surface.viewDependent || surface.visibleTileIds.contains(id);
        candidate.containsCenter = row == int(std::floor(focus.latitude() / latitudeStep))
            && column == int(std::floor((focus.longitude() + 180) / longitudeStep));
        candidates.append(candidate);
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) {
        // 先满足视野内地物，再用剩余预算预取边缘，防止旧的屏幕外分块挤占新视野。
        if (a.inView != b.inView)
        {
            return a.inView;
        }
        // 纬度行的经向网格彼此错开，按距离排序可能先加载不包含当前视图中心的块。
        if (a.containsCenter != b.containsCenter)
        {
            return a.containsCenter;
        }
        if (a.retained != b.retained)
        {
            return a.retained;
        }
        return a.distance == b.distance ? a.key < b.key : a.distance < b.distance;
    });
    int remainingRetained = int(std::count_if(candidates.cbegin(), candidates.cend(), [](const Candidate &candidate) {
        return candidate.retained && candidate.inView;
    }));
    const bool hasRetainedInView = remainingRetained > 0;
    bool firstBatch = true;
    Mesh result;
    qsizetype vertexCount = 0;
    QVector<qsizetype> layerVertices(LayerCount, 0);
    const auto acceptedVertexCount = [&](const Mesh &mesh) -> qsizetype {
        qsizetype count = 0;
        for (int layer = 0; layer < LayerCount; ++layer)
        {
            count += mesh.layers[layer].size();
            if (layerVertices[layer] + mesh.layers[layer].size() > MaximumLayerVertices)
            {
                return -1;
            }
        }
        return vertexCount + count <= ActiveVertices ? count : -1;
    };
    int hits = 0;
    int loaded = 0;
    int renderPreparationSkipped = 0;
    qint64 readMilliseconds = 0;
    qint64 buildMilliseconds = 0;
    qint64 renderMilliseconds = 0;
    QSet<QString> labelKeys;
    QHash<QString, std::weak_ptr<const Mesh>> visible;
    const auto readCache = CityVectorData::createReadCache(surface.cityDatabase);
    for (const auto &candidate : candidates)
    {
        if (cancelled->load())
        {
            return Mesh();
        }
        if (candidate.retained && candidate.inView)
        {
            --remainingRetained;
        }
        if (vertexCount >= ActiveVertices)
        {
            result.limited = true;
            break;
        }
        std::shared_ptr<const Mesh> tileMesh;
        {
            QMutexLocker lock(&cache->mutex);
            auto found = cache->entries.find(candidate.key);
            if (found != cache->entries.end())
            {
                found->lastUse = ++cache->clock;
                tileMesh = found->mesh;
            }
            else
            {
                tileMesh = cache->visible.value(candidate.key).lock();
            }
        }
        if (tileMesh)
        {
            ++hits;
        }
        else
        {
            Surface tileSurface;
            tileSurface.center = candidate.center;
            tileSurface.span = TileSpan;
            tileSurface.gridSize = tileGrid;
            tileSurface.heights = QList<double>(tileGrid * tileGrid, 0.0);
            tileSurface.flatTerrain = true;
            QElapsedTimer phaseTimer;
            phaseTimer.start();
            if (progress && firstBatch && result.tiles.isEmpty() && !hasRetainedInView)
            {
                // 首次进入或转向全新视野时先显示少量中心建筑，不等待道路、水面和植被完成。
                // 预览使用独立编号且不进入完整块缓存，后续整块替换时不会误用不完整几何。
                const auto previewData = CityVectorData::load(surface.cityDatabase, candidate.center, TileSpan,
                                                              cancelled, readCache, true, focus);
                const qint64 previewReadTime = phaseTimer.elapsed();
                if (cancelled->load())
                {
                    return Mesh();
                }
                if (!previewData.error.isEmpty())
                {
                    result.error = previewData.error;
                    return result;
                }
                Mesh preview = build(previewData.scene, tileSurface, cancelled);
                readMilliseconds += previewReadTime;
                buildMilliseconds += phaseTimer.elapsed() - previewReadTime;
                if (preview.valid && preview.buildings > 0 && !cancelled->load())
                {
                    QElapsedTimer renderTimer;
                    renderTimer.start();
                    if (!prepareCityRenderData(preview, cancelled))
                    {
                        return Mesh();
                    }
                    renderMilliseconds += renderTimer.elapsed();
                    if (citySourceKey(surface.cityDatabase) != sourceKey)
                    {
                        result.error = tr("城市数据库在加载期间发生变化，请重新加载");
                        return result;
                    }
                    preview.limited = preview.limited || previewData.limited;
                    preview.legacyWaterData = previewData.legacyWaterData;
                    Mesh snapshot;
                    Tile tile;
                    tile.key = candidate.key + QStringLiteral("/preview");
                    tile.center = candidate.center;
                    tile.mesh = std::make_shared<Mesh>(std::move(preview));
                    snapshot.tiles.append(tile);
                    snapshot.labels = tile.mesh->labels;
                    snapshot.buildings = tile.mesh->buildings;
                    snapshot.estimatedBuildings = tile.mesh->estimatedBuildings;
                    snapshot.limited = tile.mesh->limited;
                    snapshot.legacyWaterData = tile.mesh->legacyWaterData;
                    snapshot.valid = true;
                    {
                        QMutexLocker lock(&progress->mutex);
                        progress->mesh = std::move(snapshot);
                        progress->dirty = true;
                    }
                    qDebug() << "[TerrainPerformance] city building preview ready ms:" << timer.elapsed()
                             << "buildings:" << tile.mesh->buildings << "read ms:" << readMilliseconds
                             << "build ms:" << buildMilliseconds << "render prepare ms:" << renderMilliseconds;
                }
                phaseTimer.restart();
            }
            const auto data = CityVectorData::load(surface.cityDatabase, candidate.center, TileSpan, cancelled, readCache);
            const qint64 readTime = phaseTimer.elapsed();
            readMilliseconds += readTime;
            if (!data.error.isEmpty())
            {
                result.error = data.error;
                return result;
            }
            Mesh mesh = build(data.scene, tileSurface, cancelled);
            buildMilliseconds += phaseTimer.elapsed() - readTime;
            if (cancelled->load() || !mesh.valid)
            {
                return mesh;
            }
            ++loaded;
            if (acceptedVertexCount(mesh) < 0)
            {
                // 当前视野已容纳不下此块时，不再做法线、指纹和顶点去重，也不挤占网格 LRU。
                result.limited = true;
                ++renderPreparationSkipped;
                continue;
            }
            QElapsedTimer renderTimer;
            renderTimer.start();
            if (!prepareCityRenderData(mesh, cancelled))
            {
                return Mesh();
            }
            renderMilliseconds += renderTimer.elapsed();
            mesh.limited = mesh.limited || data.limited;
            mesh.legacyWaterData = data.legacyWaterData;
            tileMesh = std::make_shared<Mesh>(std::move(mesh));
            qint64 bytes = qint64(sizeof(Mesh)) + tileMesh->labels.size() * 256;
            for (const auto &vertices : tileMesh->layers)
            {
                bytes += vertices.size() * qint64(sizeof(Vertex));
            }
            // LRU 同时计入后台渲染缓冲，避免转换后实际常驻内存超出原有预算。
            for (const auto &batches : tileMesh->renderLayers)
            {
                for (const auto &batch : batches)
                {
                    bytes += qint64(sizeof(TerrainRenderData)) + batch->vertices.size() + batch->indices.size();
                }
            }
            QMutexLocker lock(&cache->mutex);
            // 取消后的半成品不能进入缓存；手动刷新也不能被旧任务重新填回。
            if (!cancelled->load() && epoch == cache->epoch && bytes <= CacheBytes)
            {
                auto previous = cache->entries.find(candidate.key);
                if (previous != cache->entries.end())
                {
                    cache->bytes -= previous->bytes;
                    cache->entries.erase(previous);
                }
                CityTileCache::Entry entry;
                entry.mesh = tileMesh;
                entry.bytes = bytes;
                entry.lastUse = ++cache->clock;
                cache->entries.insert(candidate.key, entry);
                cache->bytes += bytes;
                while (cache->bytes > CacheBytes || cache->entries.size() > 128)
                {
                    auto oldest = cache->entries.begin();
                    for (auto it = cache->entries.begin(); it != cache->entries.end(); ++it)
                    {
                        if (it->lastUse < oldest->lastUse)
                        {
                            oldest = it;
                        }
                    }
                    cache->bytes -= oldest->bytes;
                    cache->entries.erase(oldest);
                }
            }
        }
        const qsizetype tileVertices = acceptedVertexCount(*tileMesh);
        if (tileVertices < 0)
        {
            result.limited = true;
            continue;
        }
        vertexCount += tileVertices;
        for (int layer = 0; layer < LayerCount; ++layer)
        {
            layerVertices[layer] += tileMesh->layers[layer].size();
        }
        Tile tile;
        tile.key = candidate.key;
        tile.center = candidate.center;
        tile.mesh = tileMesh;
        result.tiles.append(tile);
        visible.insert(tile.key, tileMesh);
        {
            QMutexLocker lock(&cache->mutex);
            if (!cancelled->load() && epoch == cache->epoch)
            {
                // 分批显示中的块也属于活跃网格，取消后恢复仍能通过弱引用直接复用。
                cache->visible.insert(tile.key, tileMesh);
            }
        }
        result.buildings += tileMesh->buildings;
        result.estimatedBuildings += tileMesh->estimatedBuildings;
        result.roads += tileMesh->roads;
        result.trees += tileMesh->trees;
        result.symbolicTrees += tileMesh->symbolicTrees;
        result.localTrees += tileMesh->localTrees;
        result.localCrowns += tileMesh->localCrowns;
        result.localForests += tileMesh->localForests;
        result.localForestTrees += tileMesh->localForestTrees;
        result.areas += tileMesh->areas;
        result.waterAreas += tileMesh->waterAreas;
        result.waterways += tileMesh->waterways;
        result.skipped += tileMesh->skipped;
        result.limited = result.limited || tileMesh->limited;
        result.legacyWaterData = result.legacyWaterData || tileMesh->legacyWaterData;
        for (const auto &value : tileMesh->labels)
        {
            if (result.labels.size() >= 2000)
            {
                break;
            }
            const auto label = value.toObject();
            const QString key = label.value(QStringLiteral("layer")).toString() + QLatin1Char('/')
                + label.value(QStringLiteral("name")).toString() + QLatin1Char('/')
                + QString::number(label.value(QStringLiteral("latitude")).toDouble(), 'f', 7) + QLatin1Char('/')
                + QString::number(label.value(QStringLiteral("longitude")).toDouble(), 'f', 7);
            if (!labelKeys.contains(key))
            {
                labelKeys.insert(key);
                result.labels.append(value);
            }
        }
        // 先收齐新视野内的旧块再发布；屏幕外的预取块不阻塞可见区域更新。
        // 邮箱只保留最新一份结果，按时间合并通知，不为每个瓦片堆积历史大网格。
        if (progress && remainingRetained == 0 && (firstBatch || progressTimer.elapsed() >= CityProgressInterval)
            && !cancelled->load())
        {
            // 快照生成也按读取周期合并，避免缓存连续命中时反复复制瓦片列表和标注数组。
            if (citySourceKey(surface.cityDatabase) != sourceKey)
            {
                result.error = tr("城市数据库在加载期间发生变化，请重新加载");
                return result;
            }
            Mesh snapshot = result;
            snapshot.valid = true;
            {
                QMutexLocker lock(&progress->mutex);
                progress->mesh = std::move(snapshot);
                progress->dirty = true;
            }
            if (firstBatch)
            {
                qDebug() << "[TerrainPerformance] city first batch ready ms:" << timer.elapsed()
                         << "tiles:" << result.tiles.size() << "read ms:" << readMilliseconds
                         << "build ms:" << buildMilliseconds;
            }
            firstBatch = false;
            progressTimer.restart();
        }
    }
    const QFileInfo sourceAfter(surface.cityDatabase);
    if (sourceAfter.size() != sourceBefore.size() || sourceAfter.lastModified() != sourceBefore.lastModified()
        || citySourceKey(surface.cityDatabase) != sourceKey)
    {
        result.error = tr("城市数据库在加载期间发生变化，请重新加载");
        return result;
    }
    {
        QMutexLocker lock(&cache->mutex);
        if (!cancelled->load() && epoch == cache->epoch)
        {
            // 旧视图可能仍在等待 GUI 接收新结果；保留尚未释放的弱引用，避免取消时丢失复用入口。
            for (auto it = cache->visible.begin(); it != cache->visible.end();)
            {
                if (it->expired())
                {
                    it = cache->visible.erase(it);
                }
                else
                {
                    ++it;
                }
            }
            for (auto it = visible.cbegin(); it != visible.cend(); ++it)
            {
                cache->visible.insert(it.key(), it.value());
            }
        }
    }
    result.valid = !cancelled->load();
    qDebug() << "[TerrainPerformance] city tiles; reused:" << hits << "loaded:" << loaded
             << "visible:" << result.tiles.size() << "vertices:" << vertexCount << "elapsed ms:" << timer.elapsed()
             << "read ms:" << readMilliseconds << "build ms:" << buildMilliseconds
             << "render prepare ms:" << renderMilliseconds << "render prepare skipped:" << renderPreparationSkipped;
    return result;
}

TerrainScene::TerrainScene(QObject *parent) : QObject(parent), _cityTileCache(std::make_shared<CityTileCache>())
{
    _cityTileProgressTimer.setInterval(CityProgressInterval);
    connect(&_cityTileProgressTimer, &QTimer::timeout, this, [this]() {
        const auto progress = _cityTileProgress;
        if (!progress)
        {
            return;
        }
        BuildResult result;
        {
            QMutexLocker lock(&progress->mutex);
            if (!progress->dirty)
            {
                return;
            }
            result.mesh = progress->mesh;
            progress->dirty = false;
        }
        if (result.mesh.valid)
        {
            result.cacheLabel = tr("城市分块（中心优先）");
            publish(result, tr("已显示加载完成的区域，正在补充周边"), false);
        }
    });
    _timeout.setSingleShot(true);
    _timeout.setInterval(30000);
    connect(&_timeout, &QTimer::timeout, this, [this]() {
        if (_reply)
        {
            fallbackToCache(_activeRequest, _revision, tr("地物服务请求超时"));
        }
    });
}

TerrainScene::~TerrainScene()
{
    cancel();
}

void TerrainScene::abortNetwork()
{
    _timeout.stop();
    if (_reply)
    {
        _reply->disconnect(this);
        _reply->abort();
        _reply->deleteLater();
        _reply = nullptr;
    }
    _response.clear();
}

void TerrainScene::cancel()
{
    ++_revision;
    if (_cancelled)
    {
        _cancelled->store(true);
    }
    _cityTileProgressTimer.stop();
    _cityTileProgress.reset();
    abortNetwork();
}

void TerrainScene::request(const Surface &surface, const QUrl &endpoint, bool allowNetwork, bool forceRefresh)
{
    cancel();
    const quint64 revision = _revision;
    if (!surface.center.isValid() || std::abs(surface.center.latitude()) > 80 || !std::isfinite(surface.span)
        || !std::isfinite(surface.baseAltitude)
        || surface.span < 500 || surface.span > 20000 || surface.gridSize < 2 || surface.gridSize > 129
        || surface.heights.size() != surface.gridSize * surface.gridSize
        || (surface.offlineScene.isEmpty() && surface.cityDatabase.isEmpty() && ((endpoint.scheme() != QStringLiteral("https") && endpoint.scheme() != QStringLiteral("http"))
            || endpoint.host().isEmpty() || !endpoint.userInfo().isEmpty())))
    {
        emit completed(Mesh(), tr("场景范围或地物服务地址无效"));
        return;
    }
    if (!surface.offlineScene.isEmpty() || !surface.cityDatabase.isEmpty())
    {
        // 本地矢量走同一几何构建器，但不下载周边，也不写入在线地物数据库。
        _cancelled = std::make_shared<std::atomic_bool>(false);
        const auto cancelled = _cancelled;
        auto *watcher = new QFutureWatcher<Mesh>(this);
        const bool fullCity = !surface.cityDatabase.isEmpty();
        const bool tiled = fullCity && surface.flatTerrain && surface.offlineScene.isEmpty();
        connect(watcher, &QFutureWatcher<Mesh>::finished, this, [this, watcher, revision, fullCity, tiled]() {
            const auto mesh = watcher->result();
            watcher->deleteLater();
            if (revision != _revision)
            {
                return;
            }
            _cityTileProgressTimer.stop();
            _cityTileProgress.reset();
            BuildResult result;
            result.mesh = mesh;
            result.cacheLabel = tiled ? tr("城市分块（按需复用）")
                : (fullCity ? tr("全市公开矢量（当前地形范围）") : tr("本地离线矢量"));
            publish(result, QString());
        });
        emit statusChanged(tiled ? tr("正在补充当前区域的城市分块，保留已有地物…")
            : (surface.cityDatabase.isEmpty() ? tr("正在从本地矢量生成三维场景…") : tr("正在读取全市数据并生成当前区域…")));
        const auto cityCache = _cityTileCache;
        const QString sourceKey = citySourceKey(surface.cityDatabase);
        if (forceRefresh)
        {
            QMutexLocker lock(&cityCache->mutex);
            cityCache->entries.clear();
            cityCache->visible.clear();
            cityCache->bytes = 0;
            ++cityCache->epoch;
        }
        std::shared_ptr<CityTileProgress> progress;
        if (tiled)
        {
            progress = std::make_shared<CityTileProgress>();
            _cityTileProgress = progress;
            _cityTileProgressTimer.start();
        }
        watcher->setFuture(QtConcurrent::run([surface, cancelled, cityCache, sourceKey, progress]() {
            if (surface.cityDatabase.isEmpty())
            {
                return build(surface.offlineScene, surface, cancelled);
            }
            if (surface.flatTerrain && surface.offlineScene.isEmpty())
            {
                return buildCityTiles(surface, sourceKey, cityCache, cancelled, progress);
            }
            QElapsedTimer timer;
            timer.start();
            const auto data = CityVectorData::load(surface.cityDatabase, surface.center, surface.span, cancelled);
            const qint64 readMilliseconds = timer.elapsed();
            if (!data.error.isEmpty())
            {
                Mesh failed;
                failed.error = data.error;
                return failed;
            }
            Mesh mesh = build(data.scene, surface, cancelled);
            mesh.limited = mesh.limited || data.limited;
            mesh.legacyWaterData = data.legacyWaterData;
            qDebug() << "[TerrainPerformance] city scene; read ms:" << readMilliseconds
                     << "build ms:" << timer.elapsed() - readMilliseconds << "cancelled:" << cancelled->load();
            return mesh;
        }));
        return;
    }
    const double span = surface.fullCoverage ? surface.span : qMin(2000.0, surface.span);
    const double latitude = qRound64(surface.center.latitude() / 0.002) * 0.002;
    const double longitudeStep = 0.002 / std::cos(qDegreesToRadians(latitude));
    const double longitude = qRound64(surface.center.longitude() / longitudeStep) * longitudeStep;
    const double north = span * 0.5 / MetersPerDegree + 0.0011;
    const double east = span * 0.5 / (MetersPerDegree * std::cos(qDegreesToRadians(latitude))) + longitudeStep * 0.55;
    const QString bbox = QStringLiteral("(%1,%2,%3,%4)")
        .arg(latitude - north, 0, 'f', 7).arg(std::remainder(longitude - east, 360.0), 0, 'f', 7)
        .arg(latitude + north, 0, 'f', 7).arg(std::remainder(longitude + east, 360.0), 0, 'f', 7);
    Request request;
    request.surface = surface;
    request.endpoint = endpoint;
    request.allowNetwork = allowNetwork;
    // 新查询保存完整关系几何，使用独立版本；旧版数据库仅作为离线回退。
    request.query = QStringLiteral(
        "[out:json][timeout:20][maxsize:16777216];("
        "way[building][building!=no]%1;"
        "way[highway~\"^(motorway|trunk|primary|secondary|tertiary|unclassified|residential|service|living_street|pedestrian|footway|path|cycleway|track)$\"][area!=yes]%1;"
        "way[natural~\"^(water|wood|scrub|wetland)$\"]%1;"
        "way[landuse~\"^(forest|grass|meadow|reservoir)$\"]%1;"
        "way[leisure=park]%1;node[natural=tree]%1;"
        "rel[building][building!=no]%1;rel[natural~\"^(water|wood|scrub|wetland)$\"]%1;"
        "rel[landuse~\"^(forest|grass|meadow|reservoir)$\"]%1;rel[leisure=park]%1;)->.features;"
        "(.features;rel(bw.features)[type=multipolygon];);out body geom;").arg(bbox);
    request.area.key = QString::fromLatin1(QCryptographicHash::hash(endpoint.toEncoded() + request.query.toUtf8(),
                                                                  QCryptographicHash::Sha256).toHex());
    request.area.source = QString::fromLatin1(QCryptographicHash::hash(QByteArrayLiteral("scene-query-v2|") + endpoint.toEncoded(),
                                                                     QCryptographicHash::Sha256).toHex());
    const double latitudeHalf = span * 0.5 / MetersPerDegree;
    const double longitudeHalf = span * 0.5 / (MetersPerDegree * std::cos(qDegreesToRadians(surface.center.latitude())));
    request.area.south = surface.center.latitude() - latitudeHalf;
    request.area.north = surface.center.latitude() + latitudeHalf;
    request.area.west = surface.center.longitude() - longitudeHalf;
    request.area.east = surface.center.longitude() + longitudeHalf;
    request.downloadArea = request.area;
    // 数据库保存实际下载范围（含格网余量），经度保持连续以支持跨日期线查询。
    request.downloadArea.south = latitude - north;
    request.downloadArea.north = latitude + north;
    request.downloadArea.west = longitude - east;
    request.downloadArea.east = longitude + east;
    request.legacyArea = request.area;
    request.legacyArea.source = QString::fromLatin1(QCryptographicHash::hash(QByteArrayLiteral("scene-query-v1|") + endpoint.toEncoded(),
                                                                         QCryptographicHash::Sha256).toHex());
    if (!surface.fullCoverage)
    {
        const QString oldQuery = QStringLiteral(
            "[out:json][timeout:20][maxsize:16777216];("
            "way[building][building!=no]%1;"
            "way[highway~\"^(motorway|trunk|primary|secondary|tertiary|unclassified|residential|service|living_street|pedestrian|footway|path|cycleway|track)$\"][area!=yes]%1;"
            "way[natural~\"^(water|wood|scrub|wetland)$\"]%1;"
            "way[landuse~\"^(forest|grass|meadow|reservoir)$\"]%1;"
            "way[leisure=park]%1;node[natural=tree]%1;)->.features;"
            "rel(bw.features)[type=multipolygon];out body;.features out body geom;").arg(bbox);
        request.legacyArea.key = QString::fromLatin1(QCryptographicHash::hash(endpoint.toEncoded() + oldQuery.toUtf8(),
                                                                          QCryptographicHash::Sha256).toHex());
        request.legacyPath = QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
            + QStringLiteral("/terrain-scene-v1/") + request.legacyArea.key + QStringLiteral(".json");
    }
    _cancelled = std::make_shared<std::atomic_bool>(false);
    if (allowNetwork && forceRefresh)
    {
        startNetwork(request, revision);
    }
    else
    {
        // 自动切区只查缓存；普通“加载周边”也先查库，仅未覆盖当前位置时才联网。
        emit statusChanged(tr("正在读取地物数据库…"));
        startCache(request, revision);
    }
}

void TerrainScene::startCache(const Request &request, quint64 revision)
{
    auto *watcher = new QFutureWatcher<BuildResult>(this);
    const auto cancelled = _cancelled;
    connect(watcher, &QFutureWatcher<BuildResult>::finished, this, [this, watcher, request, revision]() {
        const BuildResult result = watcher->result();
        watcher->deleteLater();
        if (revision != _revision)
        {
            return;
        }
        if (result.needsNetwork)
        {
            startNetwork(request, revision);
        }
        else
        {
            publish(result, request.notice);
        }
    });
    watcher->setFuture(QtConcurrent::run([request, cancelled]() {
        BuildResult result;
        QJsonObject cachedRoot;
        TerrainSceneCache::Lookup candidate;
        bool databaseFailed = false;
        for (int attempt = 0; attempt < 3; ++attempt)
        {
            if (cancelled->load())
            {
                return result;
            }
            const auto cached = TerrainSceneCache::read(request.area, request.surface.center);
            if (!cached.error.isEmpty())
            {
                result.cacheError = cached.error;
                databaseFailed = !cached.found;
            }
            if (!cached.found)
            {
                break;
            }
            if (!parseSceneResponse(cached.data, cachedRoot))
            {
                // 不让损坏的最佳候选一直遮蔽附近有效记录，删除后进行有限次数重查。
                if (!cancelled->load())
                {
                    // 同时比较旧内容，避免被取消的查询删除同键刚更新的新数据。
                    TerrainSceneCache::remove(cached.region.key, cached.data);
                }
                result.cacheError = TerrainScene::tr("已忽略损坏的地物缓存");
                continue;
            }
            candidate = cached;
            if (!cached.complete)
            {
                // 部分邻区数据不能遮蔽当前精确旧文件；先尝试迁移完整旧缓存。
                break;
            }
            result.cacheLabel = TerrainScene::tr("数据库缓存");
            result.mesh = build(cachedRoot, request.surface, cancelled);
            return result;
        }
        if (!cancelled->load() && !candidate.found)
        {
            const auto legacy = TerrainSceneCache::read(request.legacyArea, request.surface.center);
            QJsonObject root;
            if (legacy.found && (!request.allowNetwork || legacy.complete || (!request.surface.fullCoverage && legacy.centerCovered))
                && parseSceneResponse(legacy.data, root))
            {
                result.mesh = build(root, request.surface, cancelled);
                result.partial = !legacy.complete;
                result.cacheLabel = TerrainScene::tr("旧版本地数据库");
                return result;
            }
        }
        if (!cancelled->load() && !request.legacyPath.isEmpty())
        {
            QFile legacy(request.legacyPath);
            if (legacy.open(QIODevice::ReadOnly) && legacy.size() <= MaximumResponseBytes)
            {
                const QByteArray data = legacy.read(MaximumResponseBytes + 1);
                QJsonObject root;
                if (parseSceneResponse(data, root))
                {
                    QString error;
                    auto area = request.downloadArea;
                    area.source = request.legacyArea.source;
                    area.key = request.legacyArea.key;
                    const bool saved = TerrainSceneCache::write(area, data, &error);
                    result.cacheLabel = saved ? TerrainScene::tr("数据库缓存 · 已迁移旧数据")
                                              : TerrainScene::tr("旧文件缓存");
                    result.cacheError = error;
                    result.mesh = build(root, request.surface, cancelled);
                    // 迁移不删除原文件，数据库写入失败时旧缓存仍然可读。
                    return result;
                }
            }
        }
        if (candidate.found && (!request.allowNetwork || candidate.complete || (!request.surface.fullCoverage && candidate.centerCovered)))
        {
            result.cacheLabel = TerrainScene::tr("数据库缓存");
            result.partial = !candidate.complete;
            result.mesh = build(cachedRoot, request.surface, cancelled);
            return result;
        }
        // 数据库读取失败不能被当成真正的缓存缺失，避免锁竞争或磁盘故障引发重复下载。
        result.needsNetwork = request.allowNetwork && !databaseFailed && !cancelled->load();
        if (!result.needsNetwork && (!request.surface.localBuildings.value(QStringLiteral("features")).toArray().isEmpty()
            || !request.surface.localVegetation.value(QStringLiteral("features")).toArray().isEmpty()))
        {
            result.mesh = build(QJsonObject(), request.surface, cancelled);
            result.cacheLabel = TerrainScene::tr("本地地物；此区域在线地物未缓存");
            return result;
        }
        result.mesh.error = databaseFailed ? TerrainScene::tr("暂时无法读取本地地物数据库，请稍后重试")
                                           : TerrainScene::tr("此区域尚无本地地物缓存");
        return result;
    }));
}

void TerrainScene::startNetwork(const Request &request, quint64 revision)
{
    if (revision != _revision)
    {
        return;
    }
    static QElapsedTimer lastRequest;
    if (lastRequest.isValid() && lastRequest.elapsed() < 60000)
    {
        fallbackToCache(request, revision, tr("请在 %1 秒后再次联网更新地物").arg((60000 - lastRequest.elapsed() + 999) / 1000));
        return;
    }
    lastRequest.start();
    _activeRequest = request;
    QNetworkRequest networkRequest(request.endpoint);
    networkRequest.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded; charset=UTF-8"));
    networkRequest.setRawHeader("User-Agent", QCoreApplication::applicationName().toUtf8() + QByteArrayLiteral("/TerrainScene"));
    networkRequest.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    QUrlQuery form;
    form.addQueryItem(QStringLiteral("data"), request.query);
    emit statusChanged(tr("正在联网加载周边地物，完成后存入数据库…"));
    _reply = _network.post(networkRequest, form.query(QUrl::FullyEncoded).toUtf8());
    _reply->setReadBufferSize(MaximumResponseBytes + 1);
    connect(_reply.data(), &QIODevice::readyRead, this, [this, request, revision]() {
        if (revision != _revision || !_reply)
        {
            return;
        }
        _response.append(_reply->readAll());
        if (_response.size() > MaximumResponseBytes)
        {
            fallbackToCache(request, revision, tr("地物数据过大，请缩小至 1 km 范围后重试"));
        }
    });
    connect(_reply.data(), &QNetworkReply::finished, this, [this, request, revision]() {
        if (revision != _revision || !_reply)
        {
            return;
        }
        _timeout.stop();
        QNetworkReply *reply = _reply.data();
        _reply = nullptr;
        if (reply->isOpen() && reply->isReadable())
        {
            _response.append(reply->readAll());
        }
        const bool success = reply->error() == QNetworkReply::NoError
            && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200;
        reply->deleteLater();
        const QByteArray data = _response;
        _response.clear();
        if (!success || data.size() > MaximumResponseBytes)
        {
            fallbackToCache(request, revision, tr("地物服务不可用或数据过大"));
            return;
        }
        emit statusChanged(tr("正在保存数据库并生成三维地物…"));
        startBuild(data, request, revision);
    });
    _timeout.start();
}

void TerrainScene::fallbackToCache(const Request &request, quint64 revision, const QString &notice)
{
    if (revision != _revision)
    {
        return;
    }
    abortNetwork();
    Request fallback = request;
    fallback.allowNetwork = false;
    fallback.notice = notice;
    emit statusChanged(tr("联网未完成，正在读取本地地物缓存…"));
    startCache(fallback, revision);
}

void TerrainScene::startBuild(const QByteArray &data, const Request &request, quint64 revision)
{
    auto *watcher = new QFutureWatcher<BuildResult>(this);
    const auto cancelled = _cancelled;
    connect(watcher, &QFutureWatcher<BuildResult>::finished, this, [this, watcher, request, revision]() {
        const BuildResult result = watcher->result();
        watcher->deleteLater();
        if (revision != _revision)
        {
            return;
        }
        if (!result.validResponse)
        {
            fallbackToCache(request, revision, tr("地物服务返回的数据不完整或格式无效"));
        }
        else
        {
            publish(result, request.notice);
        }
    });
    // 已完整下载的数据先持久化，再检查取消标记和建模，退出视图不丢掉已经取得的区域。
    watcher->setFuture(QtConcurrent::run([data, request, cancelled]() {
        BuildResult result;
        QJsonObject root;
        result.validResponse = parseSceneResponse(data, root);
        if (!result.validResponse)
        {
            return result;
        }
        result.saved = TerrainSceneCache::write(request.downloadArea, data, &result.cacheError);
        if (!cancelled->load())
        {
            result.mesh = build(root, request.surface, cancelled);
        }
        return result;
    }));
}

void TerrainScene::publish(const BuildResult &result, const QString &notice, bool complete)
{
    const Mesh &mesh = result.mesh;
    qDebug() << "[TerrainScene] mesh; valid:" << mesh.valid << "buildings:" << mesh.buildings << "trees:" << mesh.trees
        << "crowns:" << mesh.localCrowns << "forests:" << mesh.localForests << "roads:" << mesh.roads
        << "skipped:" << mesh.skipped << "limited:" << mesh.limited << "error:" << mesh.error;
    QString message = mesh.error;
    if (mesh.valid)
    {
        QString prefix = result.cacheLabel;
        if (prefix.isEmpty() && result.saved)
        {
            prefix = tr("已写入数据库");
        }
        if (result.partial)
        {
            prefix += tr(" · 部分区域已缓存");
        }
        message = tr("建筑 %1 · 道路 %2 · 树木 %3 · 水域 %4 · 河流中心线 %5")
            .arg(mesh.buildings).arg(mesh.roads).arg(mesh.trees).arg(mesh.waterAreas).arg(mesh.waterways);
        if (mesh.buildings == 0 && mesh.roads == 0 && mesh.trees == 0 && mesh.areas == 0 && mesh.waterways == 0)
        {
            message = tr("此区域暂无可显示地物，保留地图地面");
        }
        if (!prefix.isEmpty())
        {
            message = prefix + QStringLiteral(" · ") + message;
        }
        if (mesh.limited)
        {
            message += tr(" · 已限制场景细节");
        }
        if (mesh.legacyWaterData)
        {
            message += tr(" · 当前城市库未标记新版河流数据，请重新生成含水域与河流线的城市库");
        }
    }
    if (!result.cacheError.isEmpty())
    {
        message += tr(" · 缓存提示：%1").arg(result.cacheError);
    }
    if (!notice.isEmpty())
    {
        message = notice + QStringLiteral("；") + message;
    }
    if (complete)
    {
        emit completed(mesh, message);
    }
    else
    {
        emit updated(mesh, message);
    }
}

TerrainScene::Mesh TerrainScene::build(const QJsonObject &root, const Surface &surface,
                                              const std::shared_ptr<std::atomic_bool> &cancelled)
{
    QElapsedTimer timer;
    timer.start();
    Mesh mesh;
    mesh.labels = root.value(QStringLiteral("labels")).toArray();
    for (double height : surface.heights)
    {
        if (!std::isfinite(height))
        {
            mesh.error = tr("地形高程不可用，暂不生成地物");
            return mesh;
        }
    }
    const QJsonArray elements = root.value(QStringLiteral("elements")).toArray();
    QSet<qint64> multipartWays;
    QHash<qint64, QJsonObject> wayTags;
    // 关系的成员由完整关系统一建模，避免内外环再次作为独立建筑或水域填充。
    for (const QJsonValue &value : elements)
    {
        const QJsonObject element = value.toObject();
        if (element.value(QStringLiteral("type")).toString() == QStringLiteral("way"))
        {
            wayTags.insert(static_cast<qint64>(element.value(QStringLiteral("id")).toDouble()),
                           element.value(QStringLiteral("tags")).toObject());
        }
        if (element.value(QStringLiteral("type")).toString() == QStringLiteral("relation"))
        {
            for (const QJsonValue &member : element.value(QStringLiteral("members")).toArray())
            {
                const QJsonObject object = member.toObject();
                if (object.value(QStringLiteral("type")).toString() == QStringLiteral("way"))
                {
                    multipartWays.insert(static_cast<qint64>(object.value(QStringLiteral("ref")).toDouble()));
                }
            }
        }
    }
    SceneBuilder builder(surface, cancelled);
    QPainterPath localCoverage;
    localCoverage.setFillRule(Qt::WindingFill);
    for (const QJsonValue &value : surface.localBuildings.value(QStringLiteral("features")).toArray())
    {
        if (cancelled->load())
        {
            return Mesh();
        }
        const QJsonObject feature = value.toObject();
        const QJsonObject geometry = feature.value(QStringLiteral("geometry")).toObject();
        const QString type = geometry.value(QStringLiteral("type")).toString();
        QJsonArray polygons;
        if (type == QStringLiteral("Polygon"))
        {
            polygons.append(geometry.value(QStringLiteral("coordinates")));
        }
        else if (type == QStringLiteral("MultiPolygon"))
        {
            polygons = geometry.value(QStringLiteral("coordinates")).toArray();
        }
        for (const QJsonValue &polygon : polygons)
        {
            const auto rings = builder.geoRings(polygon.toArray());
            const int previousCount = mesh.buildings;
            builder.building(rings, stringTags(feature.value(QStringLiteral("properties")).toObject()), mesh);
            if (!rings.isEmpty() && mesh.buildings > previousCount)
            {
                QPainterPath covered;
                covered.setFillRule(Qt::OddEvenFill);
                for (const QPolygonF &ring : rings)
                {
                    covered.addPolygon(ring);
                    covered.closeSubpath();
                }
                localCoverage = localCoverage.united(covered);
            }
        }
    }
    QPainterPath vegetationCoverage;
    auto cover = [](const QVector<QPolygonF> &rings) {
        QPainterPath path;
        path.setFillRule(Qt::OddEvenFill);
        for (const auto &ring : rings)
        {
            path.addPolygon(ring);
            path.closeSubpath();
        }
        return path;
    };
    auto vegetation = [&](const QJsonObject &feature) {
        const auto properties = feature.value(QStringLiteral("properties")).toObject();
        const auto geometry = feature.value(QStringLiteral("geometry")).toObject();
        QJsonArray polygons;
        if (geometry.value(QStringLiteral("type")).toString() == QStringLiteral("Polygon"))
        {
            polygons.append(geometry.value(QStringLiteral("coordinates")));
        }
        else
        {
            polygons = geometry.value(QStringLiteral("coordinates")).toArray();
        }
        for (const auto &polygon : polygons)
        {
            const auto rings = builder.geoRings(polygon.toArray());
            if (rings.isEmpty())
            {
                ++mesh.skipped;
                continue;
            }
            const double height = properties.value(QStringLiteral("height")).toDouble(7);
            if (properties.value(QStringLiteral("mapviewer:vegetation")).toString() == QStringLiteral("forest"))
            {
                builder.forest(rings, height, properties.value(QStringLiteral("tree_spacing")).toDouble(16), mesh);
            }
            else
            {
                builder.crown(rings, height, properties.value(QStringLiteral("crown_base")).toDouble(height * 0.25), mesh);
            }
            vegetationCoverage = vegetationCoverage.united(cover(rings));
        }
    };
    for (const auto &feature : surface.localVegetation.value(QStringLiteral("features")).toArray())
    {
        if (cancelled->load())
        {
            return Mesh();
        }
        vegetation(feature.toObject());
    }
    builder.setVegetationCoverage(vegetationCoverage);
    struct SortedFeature
    {
        QJsonObject element;
        double distanceSquared = 0;
        int priority = 2;
    };
    QVector<SortedFeature> features;
    features.reserve(qMin(elements.size(), qsizetype(12000)));
    for (const QJsonValue &value : elements)
    {
        if (cancelled->load())
        {
            return Mesh();
        }
        const QJsonObject element = value.toObject();
        // 排序键只解析一次，比较器不再反复提取 JSON 和换算地理坐标。
        SortedFeature feature;
        feature.element = element;
        const QJsonArray geometry = element.value(QStringLiteral("geometry")).toArray();
        const QJsonObject coordinate = geometry.isEmpty() ? element : geometry.first().toObject();
        const QPointF p = builder.point(coordinate.value(QStringLiteral("lat")).toDouble(),
                                        coordinate.value(QStringLiteral("lon")).toDouble());
        feature.distanceSquared = p.x() * p.x() + p.y() * p.y();
        const auto tags = element.value(QStringLiteral("tags")).toObject();
        if (element.value(QStringLiteral("type")).toString() == QStringLiteral("node")
            && tags.value(QStringLiteral("natural")).toString() == QStringLiteral("tree"))
        {
            feature.priority = tags.value(QStringLiteral("mapviewer:symbolic_tree")).toString() == QStringLiteral("yes") ? 1 : 0;
        }
        features.append(feature);
        if (features.size() >= 12000)
        {
            mesh.limited = true;
            break;
        }
    }
    std::sort(features.begin(), features.end(), [](const SortedFeature &a, const SortedFeature &b) {
        return a.priority == b.priority ? a.distanceSquared < b.distanceSquared : a.priority < b.priority;
    });
    // 先保留真实单株树点，再为林地添加有限数量的示意树，避免配额被林地先占满。
    for (const SortedFeature &feature : features)
    {
        if (cancelled->load())
        {
            return Mesh();
        }
        const QJsonObject &element = feature.element;
        const QJsonObject tags = element.value(QStringLiteral("tags")).toObject();
        if (element.value(QStringLiteral("type")).toString() == QStringLiteral("node")
            && tags.value(QStringLiteral("natural")).toString() == QStringLiteral("tree")
            && element.value(QStringLiteral("lat")).isDouble() && element.value(QStringLiteral("lon")).isDouble()
            && QGeoCoordinate(element.value(QStringLiteral("lat")).toDouble(), element.value(QStringLiteral("lon")).toDouble()).isValid())
        {
            const QPointF p = builder.point(element.value(QStringLiteral("lat")).toDouble(), element.value(QStringLiteral("lon")).toDouble());
            const double height = lengthTag(tags.value(QStringLiteral("height")).toString());
            const double crown = lengthTag(tags.value(QStringLiteral("diameter_crown")).toString());
            builder.tree(p, std::isfinite(height) ? qBound(2.0, height, 50.0) : 7,
                         std::isfinite(crown) ? qBound(0.8, crown * 0.5, 12.0) : 3, mesh,
                         tags.value(QStringLiteral("mapviewer:symbolic_tree")).toString() == QStringLiteral("yes"));
        }
    }
    for (const SortedFeature &feature : features)
    {
        if (cancelled->load())
        {
            return Mesh();
        }
        const QJsonObject &element = feature.element;
        const QString type = element.value(QStringLiteral("type")).toString();
        if (type != QStringLiteral("way") && type != QStringLiteral("relation"))
        {
            continue;
        }
        QJsonObject tags = element.value(QStringLiteral("tags")).toObject();
        const QJsonArray geometry = element.value(QStringLiteral("geometry")).toArray();
        const QString waterway = tags.value(QStringLiteral("waterway")).toString();
        const bool waterOutline = tags.value(QStringLiteral("natural")).toString() == QStringLiteral("water")
            || tags.value(QStringLiteral("landuse")).toString() == QStringLiteral("reservoir")
            || waterway == QStringLiteral("riverbank");
        if (type == QStringLiteral("way") && tags.value(QStringLiteral("area")).toString() != QStringLiteral("yes")
            && (!waterOutline || tags.value(QStringLiteral("mapviewer:waterway")).toString() == QStringLiteral("yes"))
            && (tags.value(QStringLiteral("mapviewer:waterway")).toString() == QStringLiteral("yes")
                || waterway == QStringLiteral("river") || waterway == QStringLiteral("stream")
                || waterway == QStringLiteral("canal") || waterway == QStringLiteral("ditch") || waterway == QStringLiteral("drain")))
        {
            builder.waterway(geometry, tags, mesh);
        }
        else if (tags.contains(QStringLiteral("highway")))
        {
            builder.road(geometry, tags, mesh);
        }
        else if (type == QStringLiteral("relation")
                 || !multipartWays.contains(static_cast<qint64>(element.value(QStringLiteral("id")).toDouble())))
        {
            // 长河岸线保留到 DEM 单元裁剪，建筑仍保持原有的小轮廓上限。
            const int maximumPoints = waterOutline ? 32768 : 513;
            QVector<QPolygonF> rings;
            if (type == QStringLiteral("relation"))
            {
                rings = builder.osmRings(element.value(QStringLiteral("members")).toArray(), maximumPoints);
                if (!tags.contains(QStringLiteral("building")))
                {
                    for (const QJsonValue &member : element.value(QStringLiteral("members")).toArray())
                    {
                        const QJsonObject outer = member.toObject();
                        if (outer.value(QStringLiteral("role")).toString() == QStringLiteral("inner"))
                        {
                            continue;
                        }
                        const auto inherited = wayTags.value(static_cast<qint64>(outer.value(QStringLiteral("ref")).toDouble()));
                        for (auto it = inherited.begin(); it != inherited.end(); ++it)
                        {
                            if (!tags.contains(it.key()))
                            {
                                tags.insert(it.key(), it.value());
                            }
                        }
                    }
                }
            }
            else
            {
                const QPolygonF ring = builder.ring(geometry, maximumPoints);
                if (!ring.isEmpty())
                {
                    rings.append(ring);
                }
            }
            if (rings.isEmpty())
            {
                ++mesh.skipped;
                continue;
            }
            const QString building = tags.value(QStringLiteral("building")).toString();
            if (tags.value(QStringLiteral("mapviewer:road_area")).toString() == QStringLiteral("yes"))
            {
                builder.roadArea(rings, mesh);
            }
            else if (!building.isEmpty() && building != QStringLiteral("no"))
            {
                if (!localCoverage.contains(rings.first().boundingRect().center()))
                {
                    builder.building(rings, tags, mesh);
                }
            }
            else
            {
                const QString natural = tags.value(QStringLiteral("natural")).toString();
                const QString landuse = tags.value(QStringLiteral("landuse")).toString();
                // 湖泊、池塘、水库及旧式河面都以真实轮廓覆盖 DEM，不推测水位。
                const bool water = natural == QStringLiteral("water") || landuse == QStringLiteral("reservoir")
                    || tags.value(QStringLiteral("waterway")).toString() == QStringLiteral("riverbank");
                builder.area(rings, water,
                             natural == QStringLiteral("wood") || landuse == QStringLiteral("forest"), mesh);
            }
        }
    }
    mesh.valid = true;
    qDebug() << "[TerrainPerformance] geometry ms:" << timer.elapsed() << "features:" << features.size()
             << "buildings:" << mesh.buildings << "roads:" << mesh.roads << "areas:" << mesh.areas
             << "grid:" << surface.gridSize << "limited:" << mesh.limited;
    return mesh;
}

QVector<TerrainScene::Vertex> TerrainScene::aircraft()
{
    QVector<Vertex> vertices;
    const QVector3D blue(0.04f, 0.39f, 0.78f);
    const QVector3D dark(0.10f, 0.23f, 0.36f);
    const QVector3D white(0.94f, 0.98f, 1.0f);
    const QVector3D nose(0, 0, -0.75f);
    const QVector3D left(-0.3f, 0, 0.4f);
    const QVector3D right(0.3f, 0, 0.4f);
    const QVector3D top(0, 0.28f, 0);
    triangle(vertices, nose, left, top, blue);
    triangle(vertices, nose, top, right, blue * 0.8f);
    triangle(vertices, left, right, top, blue * 0.65f);
    triangle(vertices, nose, right, left, dark);
    for (int corner = 0; corner < 4; ++corner)
    {
        const QVector3D hub(corner % 2 == 0 ? -0.8f : 0.8f, 0, corner < 2 ? -0.6f : 0.6f);
        const QVector3D side(-hub.z(), 0, hub.x());
        const QVector3D offset = side.normalized() * 0.065f;
        triangle(vertices, -offset, hub - offset, offset, dark);
        triangle(vertices, offset, hub - offset, hub + offset, dark);

        const auto rotorTriangle = [&vertices, hub, white, corner](const QVector3D &a, const QVector3D &b,
                                                                  const QVector3D &c) {
            const qsizetype firstVertex = vertices.size();
            triangle(vertices, a, b, c, white);
            for (qsizetype index = firstVertex; index < vertices.size(); ++index)
            {
                vertices[index].rotorIndex = corner;
                vertices[index].rotorPivotX = hub.x();
                vertices[index].rotorPivotZ = hub.z();
            }
        };
        for (int blade = 0; blade < 2; ++blade)
        {
            const float angle = corner * float(M_PI / 4) + blade * float(M_PI);
            const QVector3D direction(std::cos(angle), 0, std::sin(angle));
            const QVector3D bladeSide(-direction.z(), 0, direction.x());
            const QVector3D root = hub + direction * 0.06f;
            const QVector3D tip = hub + direction * 0.34f;
            const QVector3D halfWidth = bladeSide * 0.025f;
            const QVector3D rootLeft = root - halfWidth + QVector3D(0, 0.04f, 0);
            const QVector3D rootRight = root + halfWidth + QVector3D(0, 0.04f, 0);
            const QVector3D tipLeft = tip - halfWidth * 0.65f + QVector3D(0, 0.04f, 0);
            const QVector3D tipRight = tip + halfWidth * 0.65f + QVector3D(0, 0.04f, 0);
            rotorTriangle(rootLeft, tipLeft, tipRight);
            rotorTriangle(rootLeft, tipRight, rootRight);
        }
        for (int segment = 0; segment < 12; ++segment)
        {
            const double first = segment * M_PI / 6;
            const double second = (segment + 1) * M_PI / 6;
            triangle(vertices, hub + QVector3D(0, 0.06f, 0),
                     hub + QVector3D(std::cos(first) * 0.055f, 0.06f, std::sin(first) * 0.055f),
                     hub + QVector3D(std::cos(second) * 0.055f, 0.06f, std::sin(second) * 0.055f), dark);
        }
    }
    return vertices;
}
