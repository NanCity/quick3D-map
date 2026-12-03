VARYING vec3 overlayColor;

void MAIN()
{
    // 道路与导航线直接使用网格颜色，不计算立面纹理、光照或阴影。
    overlayColor = COLOR.rgb;
    POSITION = MODELVIEWPROJECTION_MATRIX * vec4(VERTEX, 1.0);
    // 在光栅化前区分道路与导航线的显示深度，保留 MSAA 每个采样点独立的深度插值。
    // 不在片元阶段覆盖 gl_FragDepth，也不改变网格高程与地面拾取结果。
    POSITION.z -= overlayDepthBias * POSITION.w;
}
