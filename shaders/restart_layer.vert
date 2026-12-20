VARYING float restartY;
VARYING vec4 restartColor;
void MAIN()
{
    restartY = (INSTANCE_MODEL_MATRIX * vec4(VERTEX, 1.0)).y;
    restartColor = COLOR;
    POSITION = INSTANCE_MODELVIEWPROJECTION_MATRIX * vec4(VERTEX, 1.0);
}
