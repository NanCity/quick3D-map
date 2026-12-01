#include "AksuCityView.h"
#include "map/CityVectorData.h"
#include <QGuiApplication>
#include <QFont>
#include <QFontDatabase>
#include <QQmlApplicationEngine>
#include <QQuick3D>
#include <QQuickStyle>
#include <QSurfaceFormat>
#include <QThreadPool>
#include <cstdio>

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    // Quick 3D 会查询平台图形能力，必须在 QGuiApplication 创建后选择表面格式。
    QSurfaceFormat::setDefaultFormat(QQuick3D::idealSurfaceFormat());
    // 阿克苏数据中的维吾尔文使用阿拉伯字母，按文字脚本选用备用字体完成连写。
    QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/CityDemoArabic-Regular.ttf"));
    QFontDatabase::addApplicationFallbackFontFamily(QChar::Script_Arabic, QStringLiteral("City Demo Arabic"));
    const int fontId = QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/CityDemoSC-Regular.ttf"));
    const QStringList families = QFontDatabase::applicationFontFamilies(fontId);
    if (!families.isEmpty())
    {
        QFont font = app.font();
        font.setFamily(families.first());
        app.setFont(font);
    }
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
