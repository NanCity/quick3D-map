void MAIN()
{
    POSITION = MODELVIEWPROJECTION_MATRIX * vec4(VERTEX, 1.0);
    // 在投影空间保留几级深度间隙，避免厘米级贴地水域在远景与 DEM 交替闪烁。
    POSITION.z -= 0.000001 * POSITION.w;
}
