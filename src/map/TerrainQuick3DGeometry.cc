#include "TerrainQuick3DGeometry.h"
#include <QVector3D>

#include <QCryptographicHash>
#include <QByteArrayView>
#include <QImage>
#include <QHash>
#include <QSet>
#include <cstddef>
#include <cstring>
#include <limits>
#include <utility>

TerrainSceneChunkModel::TerrainSceneChunkModel(QObject *parent) : QAbstractListModel(parent)
{
}

int TerrainSceneChunkModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(_chunks.size());
}

QVariant TerrainSceneChunkModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= _chunks.size())
    {
        return QVariant();
    }
    const auto &chunk = _chunks[index.row()];
    switch (role)
    {
    case GeometryRole:
        return chunk.value(QStringLiteral("geometry"));
    case LayerRole:
        return chunk.value(QStringLiteral("layer"));
    case PositionRole:
        return chunk.value(QStringLiteral("position"));
    case ScaleRole:
        return chunk.value(QStringLiteral("scale"));
    case CenterRole:
        return chunk.value(QStringLiteral("center"));
    case RadiusRole:
        return chunk.value(QStringLiteral("radius"));
    default:
        return QVariant();
    }
}

QHash<int, QByteArray> TerrainSceneChunkModel::roleNames() const
{
    QHash<int, QByteArray> roles;
    roles.insert(GeometryRole, QByteArrayLiteral("chunkGeometry"));
    roles.insert(LayerRole, QByteArrayLiteral("chunkLayer"));
    roles.insert(PositionRole, QByteArrayLiteral("chunkPosition"));
    roles.insert(ScaleRole, QByteArrayLiteral("chunkScale"));
    roles.insert(CenterRole, QByteArrayLiteral("chunkCenter"));
    roles.insert(RadiusRole, QByteArrayLiteral("chunkRadius"));
    return roles;
}

void TerrainSceneChunkModel::synchronize(const QVariantList &chunks)
{
    if (chunks.size() >= _chunks.size())
    {
        qsizetype prefix = 0;
        while (prefix < _chunks.size() && _chunks[prefix] == chunks[prefix].toMap())
        {
            ++prefix;
        }
        if (prefix == _chunks.size())
        {
            if (prefix == chunks.size())
            {
                return;
            }
            // 分批上传通常只在尾部追加，直接批量插入，省去全表键索引与逐条行通知。
            _chunks.reserve(chunks.size());
            beginInsertRows(QModelIndex(), int(prefix), int(chunks.size() - 1));
            for (qsizetype row = prefix; row < chunks.size(); ++row)
            {
                _chunks.append(chunks[row].toMap());
            }
            endInsertRows();
            return;
        }
    }
    QSet<QString> desired;
    for (const QVariant &value : chunks)
    {
        desired.insert(value.toMap().value(QStringLiteral("key")).toString());
    }
    QHash<QString, int> rows;
    for (int row = 0; row < _chunks.size(); ++row)
    {
        rows.insert(_chunks[row].value(QStringLiteral("key")).toString(), row);
    }
    for (const QVariant &value : chunks)
    {
        const QVariantMap chunk = value.toMap();
        const QString key = chunk.value(QStringLiteral("key")).toString();
        const int row = rows.value(key, -1);
        if (row < 0)
        {
            const int next = int(_chunks.size());
            beginInsertRows(QModelIndex(), next, next);
            _chunks.append(chunk);
            endInsertRows();
            rows.insert(key, next);
        }
        else if (_chunks[row] != chunk)
        {
            // 只发出实际变化的角色；移动原点时已有模型仅更新 position / scale。
            QList<int> changed;
            const auto old = _chunks[row];
            if (old.value(QStringLiteral("geometry")) != chunk.value(QStringLiteral("geometry")))
            {
                changed.append(GeometryRole);
            }
            if (old.value(QStringLiteral("layer")) != chunk.value(QStringLiteral("layer")))
            {
                changed.append(LayerRole);
            }
            if (old.value(QStringLiteral("position")) != chunk.value(QStringLiteral("position")))
            {
                changed.append(PositionRole);
            }
            if (old.value(QStringLiteral("scale")) != chunk.value(QStringLiteral("scale")))
            {
                changed.append(ScaleRole);
            }
            if (old.value(QStringLiteral("center")) != chunk.value(QStringLiteral("center")))
            {
                changed.append(CenterRole);
            }
            if (old.value(QStringLiteral("radius")) != chunk.value(QStringLiteral("radius")))
            {
                changed.append(RadiusRole);
            }
            _chunks[row] = chunk;
            if (!changed.isEmpty())
            {
                emit dataChanged(index(row, 0), index(row, 0), changed);
            }
        }
    }
    // 先创建新委托并更新复用对象，最后退役旧行，避免交接过程先清空可见路面。
    for (int row = int(_chunks.size()) - 1; row >= 0; --row)
    {
        if (!desired.contains(_chunks[row].value(QStringLiteral("key")).toString()))
        {
            beginRemoveRows(QModelIndex(), row, row);
            _chunks.removeAt(row);
            endRemoveRows();
        }
    }
}

namespace
{
struct RenderVertex
{
    float position[3];
    float normal[3];
    float color[4];
};
static_assert(sizeof(RenderVertex) == 10 * sizeof(float), "RenderVertex must not contain padding");

bool operator==(const RenderVertex &left, const RenderVertex &right) noexcept
{
    return std::memcmp(&left, &right, sizeof(RenderVertex)) == 0;
}

size_t qHash(const RenderVertex &vertex, size_t seed = 0) noexcept
{
    return qHashBits(&vertex, sizeof(RenderVertex), seed);
}

float canonicalZero(float value)
{
    // 只统一正负零的位表示，便于共面顶点复用，不量化坐标、法线或颜色。
    return value == 0.0f ? 0.0f : value;
}

void compactVertices(QByteArray &data, QByteArray &indexData, bool &shortIndices, bool lines)
{
    const qsizetype count = data.size() / qsizetype(sizeof(RenderVertex));
    if (count < 6 || quint64(count) > std::numeric_limits<quint32>::max())
    {
        return;
    }
    const auto *vertices = reinterpret_cast<const RenderVertex *>(data.constData());
    QHash<RenderVertex, quint32> unique;
    if (!lines)
    {
        unique.reserve(qMin(count, qsizetype(65536)));
    }
    QVector<quint32> sources;
    QVector<quint32> indices;
    indices.reserve(count);
    // 仅合并所有渲染属性完全一致的顶点，保留硬边法线、颜色边界和原有图元顺序。
    for (qsizetype index = 0; index < count; ++index)
    {
        const RenderVertex &vertex = vertices[index];
        const auto existing = lines ? unique.cend() : unique.constFind(vertex);
        if (lines && !sources.isEmpty() && vertex == vertices[sources.last()])
        {
            // 航迹频繁追加，线段只复用相邻端点，避免每次重建整条航迹的顶点哈希表。
            indices.append(quint32(sources.size() - 1));
        }
        else if (existing != unique.cend())
        {
            indices.append(existing.value());
        }
        else
        {
            const quint32 next = quint32(sources.size());
            if (!lines)
            {
                unique.insert(vertex, next);
            }
            sources.append(quint32(index));
            indices.append(next);
        }
    }
    shortIndices = sources.size() <= qsizetype(std::numeric_limits<quint16>::max()) + 1;
    const qsizetype indexStride = shortIndices ? sizeof(quint16) : sizeof(quint32);
    const qsizetype vertexBytes = sources.size() * qsizetype(sizeof(RenderVertex));
    // 包含索引后的总缓冲必须更小；缺少可复用顶点的网格继续使用原始绘制方式。
    if (vertexBytes + count * indexStride >= data.size())
    {
        return;
    }
    QByteArray compact(vertexBytes, Qt::Uninitialized);
    auto *output = reinterpret_cast<RenderVertex *>(compact.data());
    for (qsizetype index = 0; index < sources.size(); ++index)
    {
        output[index] = vertices[sources[index]];
    }
    indexData.resize(count * indexStride);
    if (shortIndices)
    {
        auto *outputIndices = reinterpret_cast<quint16 *>(indexData.data());
        for (qsizetype index = 0; index < count; ++index)
        {
            outputIndices[index] = quint16(indices[index]);
        }
    }
    else
    {
        std::memcpy(indexData.data(), indices.constData(), size_t(indexData.size()));
    }
    data = std::move(compact);
}
}

TerrainQuick3DGeometry::TerrainQuick3DGeometry(QObject *owner)
{
    QObject::setParent(owner);
}

void TerrainQuick3DGeometry::setVertices(const QVector<TerrainScene::Vertex> &vertices, bool lines)
{
    const QByteArrayView source(reinterpret_cast<const char *>(vertices.constData()),
                                vertices.size() * qsizetype(sizeof(TerrainScene::Vertex)));
    QByteArray fingerprint = QCryptographicHash::hash(source, QCryptographicHash::Sha256);
    fingerprint.append(lines ? 'L' : 'T');
    if (_fingerprint == fingerprint)
    {
        return;
    }
    setPreparedVertices(convertVertices(vertices, lines, 0, vertices.size(), std::move(fingerprint)));
}

TerrainRenderData TerrainQuick3DGeometry::prepareVertices(const QVector<TerrainScene::Vertex> &vertices,
                                                         bool lines, qsizetype first, qsizetype count)
{
    first = qBound(qsizetype(0), first, vertices.size());
    count = count < 0 ? vertices.size() - first : qMin(count, vertices.size() - first);
    const QByteArrayView source(count == 0 ? nullptr : reinterpret_cast<const char *>(vertices.constData() + first),
                                count * qsizetype(sizeof(TerrainScene::Vertex)));
    QByteArray fingerprint = QCryptographicHash::hash(source, QCryptographicHash::Sha256);
    fingerprint.append(lines ? 'L' : 'T');
    return convertVertices(vertices, lines, first, count, std::move(fingerprint));
}

TerrainRenderData TerrainQuick3DGeometry::convertVertices(const QVector<TerrainScene::Vertex> &vertices,
                                                         bool lines, qsizetype first, qsizetype count, QByteArray fingerprint)
{
    TerrainRenderData prepared;
    prepared.lines = lines;
    prepared.fingerprint = std::move(fingerprint);
    // 当前材质只读取位置、法线和颜色，避免上传未使用的纹理与覆盖字段。
    QByteArray data(count * qsizetype(sizeof(RenderVertex)), Qt::Uninitialized);
    auto *output = reinterpret_cast<RenderVertex *>(data.data());
    QVector3D lower(std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
    QVector3D upper = -lower;
    QVector3D normal(0, 1, 0);
    for (qsizetype index = 0; index < count; ++index)
    {
        if (!lines && index % 3 == 0 && index + 2 < count)
        {
            const auto &a = vertices[first + index];
            const auto &b = vertices[first + index + 1];
            const auto &c = vertices[first + index + 2];
            normal = QVector3D::crossProduct(QVector3D(b.x - a.x, b.y - a.y, b.z - a.z),
                                             QVector3D(c.x - a.x, c.y - a.y, c.z - a.z)).normalized();
            if (normal.isNull())
            {
                normal = QVector3D(0, 1, 0);
            }
        }
        const auto &sourceVertex = vertices[first + index];
        RenderVertex &vertex = output[index];
        vertex.position[0] = canonicalZero(sourceVertex.x);
        vertex.position[1] = canonicalZero(sourceVertex.y);
        vertex.position[2] = canonicalZero(sourceVertex.z);
        vertex.normal[0] = canonicalZero(normal.x());
        vertex.normal[1] = canonicalZero(normal.y());
        vertex.normal[2] = canonicalZero(normal.z());
        // DEM 原色已乘旧渲染器的固定光照，此处还原后由场景灯光统一着色。
        const float shade = qMax(0.1f, sourceVertex.lighting);
        vertex.color[0] = qBound(0.0f, sourceVertex.r / shade, 1.0f);
        vertex.color[1] = qBound(0.0f, sourceVertex.g / shade, 1.0f);
        vertex.color[2] = qBound(0.0f, sourceVertex.b / shade, 1.0f);
        vertex.color[3] = 1;
        for (int axis = 0; axis < 3; ++axis)
        {
            lower[axis] = qMin(lower[axis], vertex.position[axis]);
            upper[axis] = qMax(upper[axis], vertex.position[axis]);
        }
    }
    prepared.lower = count == 0 ? QVector3D() : lower;
    prepared.upper = count == 0 ? QVector3D() : upper;
    compactVertices(data, prepared.indices, prepared.shortIndices, lines);
    prepared.vertices = std::move(data);
    return prepared;
}

void TerrainQuick3DGeometry::setPreparedVertices(const TerrainRenderData &data)
{
    if (_fingerprint == data.fingerprint)
    {
        return;
    }
    _fingerprint = data.fingerprint;
    clear();
    setStride(sizeof(RenderVertex));
    setPrimitiveType(data.lines ? PrimitiveType::Lines : PrimitiveType::Triangles);
    addAttribute(Attribute::PositionSemantic, offsetof(RenderVertex, position), Attribute::F32Type);
    addAttribute(Attribute::NormalSemantic, offsetof(RenderVertex, normal), Attribute::F32Type);
    addAttribute(Attribute::ColorSemantic, offsetof(RenderVertex, color), Attribute::F32Type);
    // 包围盒与缓冲一起提交，空网格不携带无穷大的范围。
    setBounds(data.lower, data.upper);
    if (!data.indices.isEmpty())
    {
        addAttribute(Attribute::IndexSemantic, 0, data.shortIndices ? Attribute::U16Type : Attribute::U32Type);
        setIndexData(data.indices);
    }
    setVertexData(data.vertices);
    update();
}

TerrainQuick3DTexture::TerrainQuick3DTexture(QObject *owner)
{
    QObject::setParent(owner);
    setFormat(RGBA8);
    setHasTransparency(false);
}

void TerrainQuick3DTexture::setImage(const QImage &source)
{
    QImage image = source.convertToFormat(QImage::Format_RGBA8888);
    if (image.isNull())
    {
        image = QImage(1, 1, QImage::Format_RGBA8888);
        image.fill(Qt::white);
    }
    // 卫星图集首行为北侧，保留原始行序；垂直坐标在材质中统一处理。
    const QByteArray bytes(reinterpret_cast<const char *>(image.constBits()), image.sizeInBytes());
    setSize(image.size());
    setTextureData(bytes);
}
