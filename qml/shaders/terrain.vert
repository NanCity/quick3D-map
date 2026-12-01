VARYING vec4 meshColor;
VARYING vec3 localPosition;
VARYING vec3 localNormal;

void MAIN()
{
    meshColor = COLOR;
    localPosition = VERTEX;
    localNormal = NORMAL;
}
