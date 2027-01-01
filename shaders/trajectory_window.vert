VARYING float raceSeconds;
VARYING vec4 pathColor;
void MAIN()
{
    raceSeconds = UV0.x;
    pathColor = COLOR;
    POSITION = MODELVIEWPROJECTION_MATRIX * vec4(VERTEX, 1.0);
}
