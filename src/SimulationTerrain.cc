#include "SimulationTerrain.h"

#include <QtMath>
#include <cmath>
#include <limits>

bool SimulationTerrain::valid() const
{
    return center.isValid() && std::abs(center.latitude()) <= 85
        && std::isfinite(span) && span > 0 && gridSize >= 2 && gridSize <= 513
        && heights.size() == gridSize * gridSize;
}

double SimulationTerrain::altitudeAt(const QGeoCoordinate &coordinate) const
{
    if (!valid() || !coordinate.isValid())
    {
        return std::numeric_limits<double>::quiet_NaN();
    }
    // 与三维网格的 localPosition 保持相同的经纬度尺度和跨日期变更线处理。
    constexpr double MetersPerDegree = 111319.490793;
    const double east = std::remainder(coordinate.longitude() - center.longitude(), 360.0)
        * MetersPerDegree * std::cos(qDegreesToRadians(center.latitude()));
    const double south = -(coordinate.latitude() - center.latitude()) * MetersPerDegree;
    return altitudeAtLocal(east, south);
}

double SimulationTerrain::altitudeAtLocal(double east, double south) const
{
    if (!valid() || !std::isfinite(east) || !std::isfinite(south)
        || std::abs(east) > span * 0.5 || std::abs(south) > span * 0.5)
    {
        // 覆盖范围外返回无效值，不能把网格边缘高度当成另一处的真实地面。
        return std::numeric_limits<double>::quiet_NaN();
    }
    const double column = qBound(0.0, (east / span + 0.5) * (gridSize - 1), double(gridSize - 1));
    const double row = qBound(0.0, (south / span + 0.5) * (gridSize - 1), double(gridSize - 1));
    const int left = qMin(int(column), gridSize - 2);
    const int top = qMin(int(row), gridSize - 2);
    const double x = column - left;
    const double z = row - top;
    const int index = top * gridSize + left;
    const double a = heights[index];
    const double b = heights[index + 1];
    const double c = heights[index + gridSize];
    const double d = heights[index + gridSize + 1];
    if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c) || !std::isfinite(d))
    {
        return std::numeric_limits<double>::quiet_NaN();
    }
    // 对应绘制时的 a-c-b 和 b-c-d 三角面，避免双线性插值与可见地表不一致。
    return x + z <= 1 ? a + (b - a) * x + (c - a) * z
                      : d + (c - d) * (1 - x) + (b - d) * (1 - z);
}
