#include "CityMvtData.h"

#include <QByteArrayView>
#include <QJsonArray>
#include <QPoint>
#include <QSet>
#include <QVariant>
#include <QVector>
#include <QtEndian>
#include <cmath>
#include <cstring>
#include <limits>

namespace
{
constexpr int MaximumPoints = 1000000;
constexpr int MaximumWords = 4 * MaximumPoints;
constexpr double Pi = 3.14159265358979323846;

class Reader
{
public:
    explicit Reader(QByteArrayView bytes) : data(bytes)
    {
    }
    bool next(quint32 &field, quint32 &wire)
    {
        if (!ok || position == data.size())
        {
            return false;
        }
        const quint64 key = integer();
        if (key < 8 || (key >> 3) > 0x1fffffff)
        {
            ok = false;
        }
        field = quint32(key >> 3);
        wire = quint32(key & 7);
        return ok;
    }
    quint64 integer()
    {
        quint64 value = 0;
        for (int byte = 0; byte < 10 && ok; ++byte)
        {
            if (position >= data.size())
            {
                break;
            }
            const quint8 part = quint8(data[position++]);
            if (byte == 9 && part > 1)
            {
                break;
            }
            value |= quint64(part & 127) << (byte * 7);
            if (!(part & 128))
            {
                return value;
            }
        }
        ok = false;
        return 0;
    }
    QByteArrayView take(quint64 length)
    {
        if (!ok || length > quint64(data.size() - position))
        {
            ok = false;
            return QByteArrayView();
        }
        const QByteArrayView result(data.data() + position, qsizetype(length));
        position += qsizetype(length);
        return result;
    }
    QByteArrayView bytes()
    {
        const quint64 length = integer();
        return take(length);
    }
    void skip(quint32 wire)
    {
        if (wire == 0)
        {
            integer();
        }
        else if (wire == 1 || wire == 5)
        {
            take(wire == 1 ? 8 : 4);
        }
        else if (wire == 2)
        {
            bytes();
        }
        else
        {
            ok = false;
        }
    }
    QByteArrayView data;
    qsizetype position = 0;
    bool ok = true;
};

QString string(QByteArrayView bytes)
{
    return QString::fromUtf8(bytes.data(), bytes.size());
}

bool words(Reader &reader, quint32 wire, QVector<quint32> &result)
{
    const auto append = [&result](quint64 value) {
        if (value > std::numeric_limits<quint32>::max() || result.size() >= MaximumWords)
        {
            return false;
        }
        result.append(quint32(value));
        return true;
    };
    if (wire == 0)
    {
        return append(reader.integer()) && reader.ok;
    }
    if (wire != 2)
    {
        return false;
    }
    Reader packed(reader.bytes());
    while (packed.position < packed.data.size() && packed.ok)
    {
        if (!append(packed.integer()))
        {
            return false;
        }
    }
    return reader.ok && packed.ok;
}

bool value(QByteArrayView bytes, QVariant &result)
{
    Reader reader(bytes);
    quint32 field = 0;
    quint32 wire = 0;
    bool found = false;
    while (reader.next(field, wire))
    {
        if (field >= 1 && field <= 7)
        {
            if (found)
            {
                return false;
            }
            found = true;
            if (field == 1 && wire == 2)
            {
                result = string(reader.bytes());
            }
            else if ((field == 2 && wire == 5) || (field == 3 && wire == 1))
            {
                const auto raw = reader.take(field == 2 ? 4 : 8);
                if (!reader.ok)
                {
                    return false;
                }
                double decoded = 0;
                if (field == 2)
                {
                    const quint32 bits = qFromLittleEndian<quint32>(raw.data());
                    float number = 0;
                    std::memcpy(&number, &bits, sizeof(number));
                    decoded = number;
                }
                else
                {
                    const quint64 bits = qFromLittleEndian<quint64>(raw.data());
                    std::memcpy(&decoded, &bits, sizeof(decoded));
                }
                if (!std::isfinite(decoded))
                {
                    return false;
                }
                result = decoded;
            }
            else if (field >= 4 && wire == 0)
            {
                const quint64 number = reader.integer();
                if (field == 4)
                {
                    result = QVariant::fromValue(qint64(number));
                }
                else if (field == 5)
                {
                    result = QVariant::fromValue(number);
                }
                else if (field == 6)
                {
                    result = QVariant::fromValue(qint64(number >> 1) ^ -qint64(number & 1));
                }
                else if (number <= 1)
                {
                    result = bool(number);
                }
                else
                {
                    return false;
                }
            }
            else
            {
                return false;
            }
        }
        else
        {
            reader.skip(wire);
        }
    }
    return reader.ok && found;
}

bool geometry(const QVector<quint32> &commands, int type, int zoom, int tileX, int tileY, quint32 extent,
              QJsonObject &result, int &pointCount, const std::atomic_bool *cancelled)
{
    QVector<QVector<QPoint>> paths;
    qint64 x = 0;
    qint64 y = 0;
    qsizetype offset = 0;
    bool active = false;
    while (offset < commands.size())
    {
        if (cancelled && cancelled->load(std::memory_order_relaxed))
        {
            return false;
        }
        const quint32 command = commands[offset++];
        const quint32 identifier = command & 7;
        const quint32 count = command >> 3;
        if (count == 0)
        {
            return false;
        }
        if (identifier == 7)
        {
            if (type != 3 || count != 1 || !active || paths.last().size() < 3)
            {
                return false;
            }
            active = false;
            continue;
        }
        if ((identifier != 1 && identifier != 2) || count > quint64(commands.size() - offset) / 2
            || (type == 1 && identifier != 1) || (identifier == 2 && !active)
            || (identifier == 1 && type != 1 && count != 1))
        {
            return false;
        }
        if (identifier == 1)
        {
            if (type != 1 && active && (type == 3 || paths.last().size() < 2))
            {
                return false;
            }
            if (type != 1 || paths.isEmpty())
            {
                paths.append(QVector<QPoint>());
            }
            active = true;
        }
        for (quint32 index = 0; index < count; ++index)
        {
            if (index % 1024 == 0 && cancelled && cancelled->load(std::memory_order_relaxed))
            {
                return false;
            }
            const quint32 dx = commands[offset++];
            const quint32 dy = commands[offset++];
            x += qint64(dx >> 1) ^ -qint64(dx & 1);
            y += qint64(dy >> 1) ^ -qint64(dy & 1);
            if (++pointCount > MaximumPoints || x < std::numeric_limits<int>::min() || x > std::numeric_limits<int>::max()
                || y < std::numeric_limits<int>::min() || y > std::numeric_limits<int>::max())
            {
                return false;
            }
            paths.last().append(QPoint(int(x), int(y)));
        }
    }
    if (paths.isEmpty() || (type == 3 && active))
    {
        return false;
    }
    QJsonArray coordinates;
    QJsonArray polygon;
    const double scale = std::ldexp(1.0, zoom);
    for (const auto &path : paths)
    {
        if (path.size() < (type == 3 ? 3 : type == 2 ? 2 : 1))
        {
            return false;
        }
        QJsonArray line;
        for (const QPoint &point : path)
        {
            const double worldX = tileX + double(point.x()) / extent;
            const double worldY = tileY + double(point.y()) / extent;
            if (worldX < 0 || worldX > scale || worldY < 0 || worldY > scale)
            {
                return false;
            }
            QJsonArray coordinate;
            coordinate.append(worldX / scale * 360 - 180);
            coordinate.append(std::atan(std::sinh(Pi * (1 - 2 * worldY / scale))) * 180 / Pi);
            line.append(coordinate);
        }
        if (type == 3)
        {
            // 使用整数局部坐标判断环方向，避免地理坐标转换后将内洞误判为外环。
            long double area = 0;
            const QPoint origin = path.first();
            for (qsizetype index = 0; index < path.size(); ++index)
            {
                const QPoint a = path[index];
                const QPoint b = path[(index + 1) % path.size()];
                area += (qint64(a.x()) - origin.x()) * static_cast<long double>(qint64(b.y()) - origin.y())
                    - (qint64(b.x()) - origin.x()) * static_cast<long double>(qint64(a.y()) - origin.y());
            }
            if (area == 0 || (area < 0 && polygon.isEmpty()))
            {
                return false;
            }
            if (area > 0 && !polygon.isEmpty())
            {
                coordinates.append(polygon);
                polygon = QJsonArray();
            }
            if (line.at(0) != line.at(line.size() - 1))
            {
                line.append(line.at(0));
            }
            polygon.append(line);
        }
        else if (type == 1)
        {
            coordinates = line;
        }
        else
        {
            coordinates.append(line);
        }
    }
    if (type == 3)
    {
        coordinates.append(polygon);
    }
    const bool single = coordinates.size() == 1;
    result.insert(QStringLiteral("type"), type == 1 ? (single ? QStringLiteral("Point") : QStringLiteral("MultiPoint"))
        : type == 2 ? (single ? QStringLiteral("LineString") : QStringLiteral("MultiLineString"))
        : (single ? QStringLiteral("Polygon") : QStringLiteral("MultiPolygon")));
    result.insert(QStringLiteral("coordinates"), single ? coordinates.at(0) : QJsonValue(coordinates));
    return true;
}

bool feature(QByteArrayView bytes, const QString &layer, const QVector<QString> &keys, const QVector<QVariant> &values,
             int zoom, int x, int y, quint32 extent, QHash<qint64, CityMvtData::Feature> &features,
             int &pointCount, const std::atomic_bool *cancelled)
{
    Reader reader(bytes);
    quint64 id = 0;
    quint64 type = 0;
    QVector<quint32> tags;
    QVector<quint32> commands;
    quint32 field = 0;
    quint32 wire = 0;
    while (reader.next(field, wire))
    {
        if ((field == 1 || field == 3) && wire == 0)
        {
            const quint64 number = reader.integer();
            (field == 1 ? id : type) = number;
        }
        else if (field == 2 || field == 4)
        {
            if (!words(reader, wire, field == 2 ? tags : commands))
            {
                return false;
            }
        }
        else
        {
            reader.skip(wire);
        }
    }
    if (!reader.ok || id == 0 || id > quint64(std::numeric_limits<qint64>::max()) || type < 1 || type > 3
        || tags.size() % 2 != 0 || features.contains(qint64(id)))
    {
        return false;
    }
    QJsonObject properties;
    for (qsizetype index = 0; index < tags.size(); index += 2)
    {
        if (tags[index] >= quint64(keys.size()) || tags[index + 1] >= quint64(values.size()))
        {
            return false;
        }
        properties.insert(keys[tags[index]], QJsonValue::fromVariant(values[tags[index + 1]]));
    }
    QJsonObject decodedGeometry;
    if (!geometry(commands, int(type), zoom, x, y, extent, decodedGeometry, pointCount, cancelled))
    {
        return false;
    }
    CityMvtData::Feature decoded;
    decoded.layer = layer;
    decoded.object.insert(QStringLiteral("type"), QStringLiteral("Feature"));
    decoded.object.insert(QStringLiteral("properties"), properties);
    decoded.object.insert(QStringLiteral("geometry"), decodedGeometry);
    features.insert(qint64(id), decoded);
    return true;
}

bool layer(QByteArrayView bytes, int zoom, int x, int y, QHash<qint64, CityMvtData::Feature> &features,
           QSet<QString> &names, int &pointCount, const std::atomic_bool *cancelled)
{
    Reader reader(bytes);
    QString name;
    quint64 extent = 4096;
    quint64 version = 0;
    QVector<QString> keys;
    QVector<QVariant> values;
    QVector<QByteArrayView> encodedFeatures;
    quint32 field = 0;
    quint32 wire = 0;
    while (reader.next(field, wire))
    {
        if ((field == 5 || field == 15) && wire == 0)
        {
            (field == 5 ? extent : version) = reader.integer();
        }
        else if (field >= 1 && field <= 4 && wire == 2)
        {
            const auto raw = reader.bytes();
            if (field == 1)
            {
                name = string(raw);
            }
            else if (field == 2)
            {
                if (encodedFeatures.size() >= 4096)
                {
                    return false;
                }
                encodedFeatures.append(raw);
            }
            else if (field == 3)
            {
                if (keys.size() >= 65536)
                {
                    return false;
                }
                keys.append(string(raw));
            }
            else
            {
                if (values.size() >= 65536)
                {
                    return false;
                }
                QVariant decoded;
                if (!value(raw, decoded))
                {
                    return false;
                }
                values.append(decoded);
            }
        }
        else
        {
            reader.skip(wire);
        }
    }
    if (!reader.ok || version != 2 || extent == 0 || extent > (1 << 24) || name.isEmpty()
        || encodedFeatures.isEmpty() || names.contains(name))
    {
        return false;
    }
    names.insert(name);
    for (const auto &raw : encodedFeatures)
    {
        if ((cancelled && cancelled->load(std::memory_order_relaxed))
            || !feature(raw, name, keys, values, zoom, x, y, quint32(extent), features, pointCount, cancelled))
        {
            return false;
        }
    }
    return true;
}
}

bool CityMvtData::decode(const QByteArray &data, int zoom, int tileX, int tileY,
                         QHash<qint64, Feature> &features, QString &error, const std::atomic_bool *cancelled)
{
    features.clear();
    error.clear();
    if (data.isEmpty() || data.size() > 32 * 1024 * 1024 || zoom < 0 || zoom > 22
        || tileX < 0 || tileY < 0 || tileX >= (1 << zoom) || tileY >= (1 << zoom))
    {
        error = QStringLiteral("MVT 大小或瓦片坐标无效");
        return false;
    }
    Reader reader(QByteArrayView(data.constData(), data.size()));
    QSet<QString> names;
    int points = 0;
    quint32 field = 0;
    quint32 wire = 0;
    while (reader.next(field, wire))
    {
        if (field == 3 && wire == 2)
        {
            if (!layer(reader.bytes(), zoom, tileX, tileY, features, names, points, cancelled))
            {
                reader.ok = false;
            }
        }
        else
        {
            reader.skip(wire);
        }
    }
    if (!reader.ok || names.isEmpty())
    {
        features.clear();
        error = QStringLiteral("MVT 结构、属性或几何无效，或读取已取消");
        return false;
    }
    return true;
}
