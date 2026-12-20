VARYING float restartY;
VARYING vec4 restartColor;
void MAIN()
{
    if (((restartY - surfaceY) * side >= 0.0) != drawNear)
        discard;
}
void POST_PROCESS()
{
    // Match DefaultMaterial.NoLighting before the scene's native tone mapping.
    COLOR_SUM = vec4(restartColor.rgb * layerColor.rgb, restartColor.a * layerOpacity);
}
