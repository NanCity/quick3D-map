VARYING vec4 meshColor;
VARYING vec3 localPosition;
VARYING vec3 localNormal;

void MAIN()
{
    vec3 surfaceColor = meshColor.rgb;
    vec3 faceNormal = normalize(localNormal);
    if (buildingFacades && abs(faceNormal.y) < 0.45)
    {
        // 楼层与窗格是米制尺度的示意材质，不修改建筑高度，也不冒充实测立面。
        float alongWall = abs(faceNormal.x) > abs(faceNormal.z) ? localPosition.z : localPosition.x;
        vec2 facadeUv = vec2(alongWall / 2.8, localPosition.y / 3.2);
        vec2 cell = fract(facadeUv);
        vec2 edge = min(cell, 1.0 - cell);
        vec2 aa = max(fwidth(facadeUv), vec2(0.002));
        float windowMask = smoothstep(0.13 - aa.x, 0.13 + aa.x, edge.x)
            * smoothstep(0.18 - aa.y, 0.18 + aa.y, edge.y);
        // 远处淡出窗格，防止亚像素重复纹理在移动时闪烁。
        float detail = 1.0 - smoothstep(0.18, 0.6, max(aa.x, aa.y));
        float floorLine = 1.0 - smoothstep(0.02, 0.05 + aa.y, edge.y);
        surfaceColor *= 1.0 - 0.12 * floorLine * detail;
        surfaceColor = mix(surfaceColor, vec3(0.24, 0.34, 0.41), windowMask * detail * 0.62);
    }
    BASE_COLOR = vec4(surfaceColor, 1.0);
    ROUGHNESS = buildingFacades ? 0.82 : 0.95;
    METALNESS = 0.0;
    FRESNEL_POWER = 1.0;
}
