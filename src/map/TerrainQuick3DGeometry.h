#pragma once

#include "TerrainScene.h"
#include <QImage>
#include <QAbstractListModel>
#include <QVariantMap>
#include <QQuick3DGeometry>
#include <QQuick3DTextureData>
#include <QVector3D>

// 可跨线程传递的纯数据；QQuick3DGeometry 对象始终在界面线程创建和更新。
struct TerrainRenderData
{
    QByteArray fingerprint;
    QByteArray vertices;
    QByteArray indices;
    QVector3D lower;
    QVector3D upper;
    bool lines = false;
    bool shortIndices = false;
};

// 将现有米制网格交给 Quick 3D；几何、地理采样和仿真状态仍各自独立。
class TerrainQuick3DGeometry : public QQuick3DGeometry
{
public:
    explicit TerrainQuick3DGeometry(QObject *owner);
    void setVertices(const QVector<TerrainScene::Vertex> &vertices, bool lines = false);
    static TerrainRenderData prepareVertices(const QVector<TerrainScene::Vertex> &vertices,
                                             bool lines = false, qsizetype first = 0, qsizetype count = -1);
    void setPreparedVertices(const TerrainRenderData &data);
private:
    static TerrainRenderData convertVertices(const QVector<TerrainScene::Vertex> &vertices,
                                             bool lines, qsizetype first, qsizetype count, QByteArray fingerprint);
    QByteArray _fingerprint;
};

class TerrainQuick3DTexture : public QQuick3DTextureData
{
public:
    explicit TerrainQuick3DTexture(QObject *owner);
    void setImage(const QImage &image);
};

// 按稳定分块编号逐行增删，避免 QVariantList 更换时销毁所有 Repeater3D 委托。
class TerrainSceneChunkModel : public QAbstractListModel
{
    Q_OBJECT
public:
    explicit TerrainSceneChunkModel(QObject *parent);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    void synchronize(const QVariantList &chunks);
private:
    enum Role
    {
        GeometryRole = Qt::UserRole + 1,
        LayerRole,
        PositionRole,
        ScaleRole,
        CenterRole,
        RadiusRole
    };
    QVector<QVariantMap> _chunks;
};
