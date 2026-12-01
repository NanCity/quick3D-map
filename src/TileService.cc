#include "TileService.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QCryptographicHash>
#include <QImage>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkDiskCache>
#include <QStandardPaths>
#include <QStringList>

QString TileService::tiandituKey()
{
    // 凭据只从环境或本机配置读取，仓库不保存实际 Key。
    const QString environmentKey = qEnvironmentVariable("QUICK3D_MAP_TIANDITU_KEY").trimmed();
    if (!environmentKey.isEmpty())
    {
        return environmentKey;
    }
    const QString configuredFile = qEnvironmentVariable("QUICK3D_MAP_TIANDITU_CONFIG");
    if (!configuredFile.isEmpty())
    {
        // 显式指定配置时不回退其他文件，避免误用另一份本机凭据。
        return QSettings(configuredFile, QSettings::IniFormat).value(QStringLiteral("tianditu/key")).toString().trimmed();
    }
    const QStringList roots =
    {
        QDir::currentPath(), QCoreApplication::applicationDirPath()
    };
    for (const QString &root : roots)
    {
        QDir directory(root);
        for (int depth = 0; depth < 7; ++depth)
        {
            const QString path = directory.filePath(QStringLiteral("tianditu.local.ini"));
            if (QFileInfo(path).isFile())
            {
                return QSettings(path, QSettings::IniFormat).value(QStringLiteral("tianditu/key")).toString().trimmed();
            }
            if (!directory.cdUp())
            {
                break;
            }
        }
    }
    return QString();
}

QString TileService::cacheRoot()
{
    const QString overridePath = qEnvironmentVariable("QUICK3D_MAP_CACHE_ROOT");
    return overridePath.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + QStringLiteral("/MapCache") : overridePath;
}

bool TileService::isPlaceholderTile(const QImage &image)
{
    if (image.size() != QSize(256, 256))
    {
        return false;
    }
    // 缺图可能以 HTTP 200 返回，只按原像素指纹识别，避免误判白色建筑。
    const QImage pixels = image.convertToFormat(QImage::Format_RGBA8888);
    const QByteArray bytes(reinterpret_cast<const char *>(pixels.constBits()), pixels.bytesPerLine() * pixels.height());
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()
        == QByteArrayLiteral("734b704e6bc2373ac63fb15d957dccb528a50d83a526b0d44f2fe6f698fb37c0");
}

QNetworkRequest TileService::imageryRequest(int zoom, int x, int y, const QString &mapType)
{
    if ((mapType != QStringLiteral("Bing Satellite") && mapType != QStringLiteral("Bing Hybrid"))
        || zoom < 1 || zoom > 20 || x < 0 || y < 0 || x >= (1 << zoom) || y >= (1 << zoom))
    {
        return QNetworkRequest();
    }
    QString quadKey;
    for (int level = zoom; level > 0; --level)
    {
        const int mask = 1 << (level - 1);
        const int digit = ((x & mask) ? 1 : 0) + ((y & mask) ? 2 : 0);
        quadKey.append(QChar(QLatin1Char('0').unicode() + digit));
    }
    const QStringList languages = QLocale::system().uiLanguages();
    const QString language = languages.isEmpty() ? QStringLiteral("en-US") : languages.first();
    // 保留原 Bing QuadKey、版本与分片规则；下载仅依赖公开 Qt Network API。
    const QString layer = mapType == QStringLiteral("Bing Hybrid") ? QStringLiteral("h") : QStringLiteral("a");
    const QUrl url(QStringLiteral("http://ecn.t%1.tiles.virtualearth.net/tiles/%2%3.jpeg?g=563&mkt=%4")
        .arg((x + 2 * y) % 4).arg(layer, quadKey, language));
    QNetworkRequest request(url);
    request.setRawHeader("User-Agent", "quick3D-map/1.0");
    request.setRawHeader("Accept", "*/*");
    request.setRawHeader("Referrer", "https://www.bing.com/maps/");
    request.setTransferTimeout(15000);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, true);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    return request;
}

void TileService::configureCache(QNetworkAccessManager *network, const QString &name)
{
    auto *cache = new QNetworkDiskCache(network);
    cache->setCacheDirectory(cacheRoot() + QStringLiteral("/tiles/") + name);
    cache->setMaximumCacheSize(128LL * 1024 * 1024);
    network->setCache(cache);
}
