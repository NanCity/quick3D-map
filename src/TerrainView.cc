#include "TerrainView.h"

TerrainView::TerrainView(QQuickItem *parent) : ACFLyTerrainView(parent)
{
    connect(this, &ACFLyTerrainView::cameraChanged, this, &TerrainView::viewDistanceChanged);
    connect(this, &ACFLyTerrainView::statusChanged, this, &TerrainView::originalStatusChanged);
    connect(this, &TerrainView::dataSourceChanged, this, &ACFLyTerrainView::reload);
    configureCityTerrainDirectory();
}
TerrainView::~TerrainView()
{
    if (_surroundingsCancelled)
    {
        _surroundingsCancelled->store(true);
    }
}
QString TerrainView::hgtDirectory() const
{
    return _hgtDirectory;
}
void TerrainView::setHgtDirectory(const QString &directory)
{
    if (_hgtDirectory != directory)
    {
        _hgtDirectory = directory;
        emit dataSourceChanged();
    }
}
QUrl TerrainView::terrainServiceUrl() const
{
    return _terrainServiceUrl;
}
void TerrainView::setTerrainServiceUrl(const QUrl &url)
{
    if (_terrainServiceUrl != url)
    {
        _terrainServiceUrl = url;
        emit dataSourceChanged();
    }
}
QString TerrainView::errorText() const
{
    const QString originalError = ACFLyTerrainView::errorText();
    const QString queryError = property("terrainQueryError").toString();
    if (originalError.isEmpty())
    {
        return queryError;
    }
    return queryError.isEmpty() ? originalError : originalError + QStringLiteral("\n") + queryError;
}
void TerrainView::resetCamera()
{
    // 与原 Terrain3DPane.showBrowseArea 一致，独立窗口默认处于地图浏览模式。
    ACFLyTerrainView::resetCamera();
    setFollowDistance(qMax(300.0, spanMeters() * 0.65));
}


void TerrainView::setEditingStatus(const QString &message)
{
    _editingStatus = message;
    emit editingStatusChanged();
}

QString TerrainView::editingStatus() const
{
    return _editingStatus;
}
