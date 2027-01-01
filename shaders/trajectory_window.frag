VARYING float raceSeconds;
VARYING vec4 pathColor;
void MAIN()
{
    if (raceSeconds < clipStart || raceSeconds > clipEnd)
        discard;
}
void POST_PROCESS()
{
    // Match the flat trajectory material's color before tone mapping.
    vec4 vertexTint = useVertexColor ? pathColor : vec4(1.0);
    COLOR_SUM = vec4(vertexTint.rgb * layerColor.rgb, vertexTint.a * layerOpacity);
}
