#pragma once

#include <QGeoCoordinate>
#include <QJsonObject>
#include <QString>
#include <atomic>
#include <memory>

// 在后台按范围索引读取城市 MVT；数据库连接仅在一次后台任务内复用，不持有 GUI。
class CityVectorData
{
public:
    // 仅返回完整发布且大小校验一致的 MVT 索引，不回退到旧城市库。
    static QString indexPath(const QString &directory);
    struct PreviewLocation
    {
        QGeoCoordinate center;
        QString error;
        bool adjusted = false;
        bool hasBuildings = false;
    };
    // 行政区内部点未必在建成区；后台确认预览范围，并在必要时定位到已有建筑附近。
    static PreviewLocation previewLocation(const QString &path, const QGeoCoordinate &preferredCenter,
                                          bool adjustToBuildings = true);
    struct Result
    {
        QJsonObject scene;
        QString error;
        bool legacyWaterData = false;
        bool limited = false;
    };
    // 同一次后台补块任务复用数据库连接、元数据和有界解码缓存；仅限创建它的工作线程使用。
    struct ReadCache;
    static std::shared_ptr<ReadCache> createReadCache(const QString &path);
    static Result load(const QString &path, const QGeoCoordinate &center, double span,
                       const std::shared_ptr<std::atomic_bool> &cancelled,
                       const std::shared_ptr<ReadCache> &cache = nullptr, bool buildingsOnly = false,
                       const QGeoCoordinate &priorityCenter = QGeoCoordinate());
};
