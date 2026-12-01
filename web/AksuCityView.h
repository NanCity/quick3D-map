#pragma once

#include "map/ACFLyTerrainView.h"

// 网页入口复用桌面地图核心，城市切换只读取随网页发布的离线矢量数据。
class AksuCityView : public ACFLyTerrainView
{
    Q_OBJECT
    Q_PROPERTY(int cityIndex READ cityIndex NOTIFY cityChanged)
public:
    explicit AksuCityView(QQuickItem *parent = nullptr);
    Q_INVOKABLE void home();
    Q_INVOKABLE void selectCity(int index);
    int cityIndex() const;
signals:
    void cityChanged();
private:
    int _cityIndex = -1;
};
