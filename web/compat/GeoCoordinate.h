#pragma once

#include <QDebug>
#include <QMetaType>
#include <QObject>
#include <algorithm>
#include <cmath>
#include <limits>

// 官方 WASM 包不含 Qt Positioning；这里只实现地图核心实际使用的坐标值接口。
// 头文件仅加入 web 目标的包含路径，桌面程序仍使用真正的 Qt Positioning。
class QGeoCoordinate
{
    Q_GADGET
    Q_PROPERTY(double latitude READ latitude CONSTANT)
    Q_PROPERTY(double longitude READ longitude CONSTANT)
    Q_PROPERTY(double altitude READ altitude CONSTANT)
public:
    QGeoCoordinate() = default;
    QGeoCoordinate(double latitude, double longitude, double altitude = std::numeric_limits<double>::quiet_NaN())
        : _latitude(latitude), _longitude(longitude), _altitude(altitude)
    {
    }
    double latitude() const
    {
        return _latitude;
    }
    double longitude() const
    {
        return _longitude;
    }
    double altitude() const
    {
        return _altitude;
    }
    bool isValid() const
    {
        return std::isfinite(_latitude) && std::isfinite(_longitude)
            && std::abs(_latitude) <= 90 && std::abs(_longitude) <= 180;
    }
    double distanceTo(const QGeoCoordinate &other) const
    {
        if (!isValid() || !other.isValid())
        {
            return 0;
        }
        // Haversine 使用米制球面距离，夹紧舍入误差，避免反三角函数得到 NaN。
        constexpr double Radians = 0.017453292519943295;
        const double latitudeDelta = std::sin((other._latitude - _latitude) * Radians * 0.5);
        const double longitudeDelta = std::sin((other._longitude - _longitude) * Radians * 0.5);
        const double a = latitudeDelta * latitudeDelta
            + std::cos(_latitude * Radians) * std::cos(other._latitude * Radians) * longitudeDelta * longitudeDelta;
        return 12742014.4 * std::asin(std::sqrt(std::clamp(a, 0.0, 1.0)));
    }
    friend bool operator==(const QGeoCoordinate &a, const QGeoCoordinate &b)
    {
        const auto same = [](double x, double y) { return x == y || (std::isnan(x) && std::isnan(y)); };
        return same(a._latitude, b._latitude) && same(a._longitude, b._longitude) && same(a._altitude, b._altitude);
    }
    friend bool operator!=(const QGeoCoordinate &a, const QGeoCoordinate &b)
    {
        return !(a == b);
    }
    friend QDebug operator<<(QDebug debug, const QGeoCoordinate &coordinate)
    {
        QDebugStateSaver saver(debug);
        debug.nospace() << "Coordinate(" << coordinate._latitude << "," << coordinate._longitude << ")";
        return debug;
    }
private:
    double _latitude = std::numeric_limits<double>::quiet_NaN();
    double _longitude = std::numeric_limits<double>::quiet_NaN();
    double _altitude = std::numeric_limits<double>::quiet_NaN();
};
Q_DECLARE_METATYPE(QGeoCoordinate)
