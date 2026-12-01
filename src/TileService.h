#pragma once

#include <QNetworkRequest>
#include <QString>

class QImage;
class QNetworkAccessManager;

// 仅提供查询配置和三维影像下载，不包含二维地图插件或私有瓦片类型。
namespace TileService
{
QString cacheRoot();
QString tiandituKey();
bool isPlaceholderTile(const QImage &image);
QNetworkRequest imageryRequest(int zoom, int x, int y, const QString &mapType);
void configureCache(QNetworkAccessManager *network, const QString &name);
}
