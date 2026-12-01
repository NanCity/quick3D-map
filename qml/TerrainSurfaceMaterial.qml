import QtQuick
import QtQuick3D

CustomMaterial
{
    property bool buildingFacades: false
    shadingMode: CustomMaterial.Shaded
    cullMode: Material.NoCulling
    vertexShader: "shaders/terrain.vert"
    fragmentShader: "shaders/terrain.frag"
}
