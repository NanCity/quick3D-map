#include "AksuCityView.h"
#include "map/CityVectorData.h"

AksuCityView::AksuCityView(QQuickItem *parent) : ACFLyTerrainView(parent)
{
    setProcessingEnabled(false);
    setImageryEnabled(false);
    setRenderQuality(1);
    selectCity(0);
}

int AksuCityView::cityIndex() const
{
    return _cityIndex;
}

void AksuCityView::selectCity(int index)
{
    if ((index != 0 && index != 1) || index == _cityIndex)
    {
        return;
    }
    const bool active = processingEnabled();
    setProcessingEnabled(false);
    _cityIndex = index;
    setCityDatabase(CityVectorData::indexPath(index == 0 ? QStringLiteral("/cities/aksu") : QStringLiteral("/cities/nanjing")));
    home();
    setProcessingEnabled(active);
    emit cityChanged();
}

void AksuCityView::home()
{
    // 每次回到相同的城市中心，不继承桌面程序保存过的范围和相机位置。
    setCenter(_cityIndex == 0 ? QGeoCoordinate(41.1686701, 80.2581875) : QGeoCoordinate(32.0417, 118.7841));
    setSpanMeters(8000);
    resetCamera();
    setFollowDistance(4300);
}
