#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <atomic>

// 解码 MVT 2.x 的几何和属性；封包索引及文件读取由城市数据入口负责。
class CityMvtData
{
public:
    struct Feature
    {
        QString layer;
        QJsonObject object;
    };
    static bool decode(const QByteArray &data, int zoom, int tileX, int tileY,
                       QHash<qint64, Feature> &features, QString &error,
                       const std::atomic_bool *cancelled = nullptr);
};
