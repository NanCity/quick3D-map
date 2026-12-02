#include "PlaceSearch.h"
#include "NavigationController.h"
#include "TerrainView.h"
#include "TileService.h"

#include <QApplication>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QSettings>
#include <QSslSocket>
#include <QVariantMap>

int main(int argc, char *argv[])
{
    qSetMessagePattern(QStringLiteral("[%{time yyyy-MM-dd hh:mm:ss.zzz}] %{message}"));
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("MapTools"));
    // 独立应用标识隔离配置与缓存，避免修改原 MapViewer 的使用状态。
    app.setApplicationName(QStringLiteral("quick3D-map"));
    app.setApplicationVersion(QStringLiteral("1.0"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    const QString profile = qEnvironmentVariable("QUICK3D_MAP_PROFILE_ROOT");
    if (!profile.isEmpty())
    {
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, profile);
    }
    if (QSslSocket::availableBackends().contains(QStringLiteral("schannel")))
    {
        QSslSocket::setActiveBackend(QStringLiteral("schannel"));
    }
    QQuickStyle::setStyle(QStringLiteral("Fusion"));
    qmlRegisterUncreatableType<TerrainMapView>("Quick3DMap", 1, 0, "TerrainMapView", QStringLiteral("Use TerrainView"));
    qmlRegisterType<TerrainView>("Quick3DMap", 1, 0, "TerrainView");
    qmlRegisterType<NavigationController>("Quick3DMap", 1, 0, "NavigationController");
    PlaceSearch search;
    search.setApiKey(TileService::tiandituKey());
    // 导航名称搜索使用独立状态，不加载联网缓存，也不打断顶部的全国地名搜索。
    PlaceSearch navigationSearch(nullptr, false);
    QQmlApplicationEngine engine;
    QVariantMap initialProperties;
    initialProperties.insert(QStringLiteral("placeSearch"), QVariant::fromValue(&search));
    initialProperties.insert(QStringLiteral("navigationSearch"), QVariant::fromValue(&navigationSearch));
    engine.setInitialProperties(initialProperties);
    engine.load(QUrl(QStringLiteral("qrc:/qml/Main.qml")));
    if (engine.rootObjects().isEmpty())
    {
        return 1;
    }
    return app.exec();
}
