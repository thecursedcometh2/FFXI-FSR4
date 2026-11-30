#pragma once

inline constexpr char scene_shader[] = R"(
cbuffer Parameters : register(b0) {
    float2 jitterNdc;
    float2 currentTranslation;
    float2 previousTranslation;
    float2 halfExtent;
    float z;
    float nearPlane;
    float farPlane;
    uint material;
    float2 extent;
    float focal;
};

struct RasterVertex {
    float4 position : SV_Position;
    float2 local : TEXCOORD0;
    float2 motion : TEXCOORD1;
};

RasterVertex vs(uint index : SV_VertexID) {
    const float2 vertices[6] = {
        float2(-1, -1), float2(1, -1), float2(-1, 1),
        float2(-1, 1), float2(1, -1), float2(1, 1)
    };
    float2 local = vertices[index];
    float2 scale = float2(focal * extent.y / extent.x, focal);
    float2 xy = local * halfExtent;
    float2 current = (xy + currentTranslation) * scale;
    float2 previous = (xy + previousTranslation) * scale;
    RasterVertex output;
    output.position = float4(current + jitterNdc * z,
                             farPlane * (z - nearPlane) / (farPlane - nearPlane), z);
    output.local = local;
    output.motion = (previous - current) / z * float2(extent.x, -extent.y) * .5;
    return output;
}

struct Outputs {
    float4 color : SV_Target0;
    float depth : SV_Target1;
    float2 motion : SV_Target2;
};

Outputs ps(RasterVertex input) {
    Outputs output;
    if (material == 0) {
        // High-frequency diagonal bars make subpixel shimmer visible during a pan.
        float stripe = step(.53, frac(dot(input.local, float2(173.1, 101.5))));
        output.color = float4(lerp(float3(.04, .10, .18), float3(.81, .89, .78), stripe), 1);
    } else {
        float stripe = step(.45, frac(dot(input.local, float2(8.5, 6.2))));
        output.color = float4(lerp(float3(.31, .04, .02), float3(.95, .48, .06), stripe), 1);
    }
    output.depth = input.position.z;
    output.motion = input.motion;
    return output;
}
)";
