#include "CityDataPaths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStringList>

QString CityDataPaths::findDirectory(const QString &relative)
{
    const QString configured = qEnvironmentVariable("QUICK3D_MAP_DATA_ROOT");
    if (!configured.isEmpty())
    {
        // 显式数据根目录优先，缺失时不回退其他项目的数据，避免混用不同版本的城市库。
        const QString candidate = QDir(configured).filePath(relative);
        return QFileInfo(candidate).isDir() ? QFileInfo(candidate).absoluteFilePath() : QString();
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
            const QString candidate = directory.filePath(relative);
            if (QFileInfo(candidate).isDir())
            {
                return QFileInfo(candidate).absoluteFilePath();
            }
            if (!directory.cdUp())
            {
                break;
            }
        }
    }
    return QString();
}
