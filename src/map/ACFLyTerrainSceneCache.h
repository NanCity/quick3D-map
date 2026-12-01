#pragma once

#include <QByteArray>
#include <QGeoCoordinate>
#include <QString>

// 本助手在调用线程内完成一次数据库访问，不跨线程保留连接或查询对象。
class ACFLyTerrainSceneCache
{
public:
    struct Region
    {
        QString key;
        QString source;
        double south = 0;
        double north = 0;
        double west = 0;
        double east = 0;
    };

    struct Lookup
    {
        QByteArray data;
        Region region;
        bool found = false;
        bool centerCovered = false;
        bool complete = false;
        QString error;
    };

    static QString databasePath();
    static Lookup read(const Region &requested, const QGeoCoordinate &center);
    static bool write(const Region &region, const QByteArray &data, QString *error = nullptr);
    static void remove(const QString &key, const QByteArray &expectedData);
};
