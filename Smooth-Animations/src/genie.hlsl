cbuffer Parameters : register(b0) {
    float4 window;
    float4 anchor;
    float4 crop;
    float2 outputSize;
    float progress;
    float warp;
};
Texture2D desktop : register(t0);
SamplerState linearClamp : register(s0);

struct Vertex {
    float4 position : SV_Position;
    float2 texturePoint : TEXCOORD0;
};

Vertex shape(uint id : SV_VertexID) {
    float side = float(id % 2);
    float depth = float(id / 2) / 48.0;
    float edge = anchor.w;
    float2 uv = float2(side, 1.0 - depth);
    if (edge == 1.0) uv = float2(side, depth);
    if (edge == 2.0) uv = float2(1.0 - depth, side);
    if (edge == 3.0) uv = float2(depth, side);

    float2 original = window.xy + uv * window.zw;
    float2 position = original;
    if (warp > 0.0) {
        float2 across = edge < 2.0 ? float2(1, 0) : float2(0, 1);
        float2 tail = anchor.xy + across * ((side - 0.5) * anchor.z);
        float travel = smoothstep(0.0, 1.0, progress);
        // The edge farthest from the taskbar opens first.
        float spread = smoothstep(0.0, 1.0, saturate(progress * 1.55 - 0.55 * (1.0 - depth)));
        float rowOffset = dot((uv - 0.5) * window.zw, across);
        position = lerp(tail, original, travel) + across * rowOffset * (spread - travel);
        // The active window is already visible during a switch. Ease the image
        // into place inside its own bounds without covering the old desktop.
        if (warp > 1.0) position = lerp(original, position, 0.14);
    }

    Vertex vertex;
    vertex.position = float4(position / outputSize * float2(2.0, -2.0) + float2(-1.0, 1.0), 0, 1);
    vertex.texturePoint = crop.xy + uv * crop.zw;
    return vertex;
}

float4 color(Vertex vertex) : SV_Target {
    float opacity = warp > 0.0 ? smoothstep(0.0, 0.13, progress) : 1.0;
    if (warp > 1.0) opacity = 0.88 * (1.0 - smoothstep(0.20, 0.95, progress));
    return float4(desktop.Sample(linearClamp, vertex.texturePoint).rgb * opacity, opacity);
}
