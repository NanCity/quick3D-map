#include "AksuCityView.h"
#include "map/CityVectorData.h"
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuick3D>
#include <QQuickStyle>
#include <QSurfaceFormat>
#include <QThreadPool>
#include <cstdio>

int main(int argc, char *argv[])
{
    QSurfaceFormat::setDefaultFormat(QQuick3D::idealSurfaceFormat());
    QGuiApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("NanCity"));
    app.setApplicationName(QStringLiteral("AksuWebDemo"));
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    // 线程池不能超过提前创建的 Web Worker 数，避免忙碌时再同步创建线程。
    QThreadPool::globalInstance()->setMaxThreadCount(2);
    QThreadPool::globalInstance()->setExpiryTimeout(-1);
    if (CityVectorData::indexPath(QStringLiteral("/cities/aksu")).isEmpty()
        || CityVectorData::indexPath(QStringLiteral("/cities/nanjing")).isEmpty())
    {
        std::fprintf(stderr, "City data is missing or incomplete.\n");
        return 2;
    }
    qmlRegisterType<AksuCityView>("AksuMap", 1, 0, "CityView");
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qml/Aksu.qml")));
    if (engine.rootObjects().isEmpty())
    {
        return 1;
    }
    return app.exec();
}
