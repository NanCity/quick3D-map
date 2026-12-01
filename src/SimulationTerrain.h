#pragma once

#include <QGeoCoordinate>
#include <QList>

// 可跨线程复制的 DEM 数据，不持有地图、渲染器或查询对象。
struct SimulationTerrain
{
    QGeoCoordinate center;
    double span = 0;
    int gridSize = 0;
    QList<double> heights;
    bool valid() const;
    double altitudeAt(const QGeoCoordinate &coordinate) const;
    double altitudeAtLocal(double east, double south) const;
};
