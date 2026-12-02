VARYING vec3 overlayColor;

void MAIN()
{
    // 道路与导航线直接使用网格颜色，不计算立面纹理、光照或阴影。
    overlayColor = COLOR.rgb;
    POSITION = MODELVIEWPROJECTION_MATRIX * vec4(VERTEX, 1.0);
}
