#version 450
#extension GL_GOOGLE_include_directive : require

#include "../../terrain/shaders/terrain.glsl"
#include "gbuffer.glsl"

layout(early_fragment_tests) in;

layout(set = 0, binding = 1) uniform sampler2DArray materialTextures;

layout(location = 0) in vec3 worldPosition;
layout(location = 1) in float lod;
layout(location = 0) out vec4 outAlbedoRoughness;
layout(location = 1) out vec4 outNormalMetallicAo;

void main() {
    float stepSize = pc.terrainSize / float(textureSize(heightmap, 0).x - 1);
    vec2 position = worldPosition.xz;
    float left = SampleHeight(position - vec2(stepSize, 0.0));
    float right = SampleHeight(position + vec2(stepSize, 0.0));
    float down = SampleHeight(position - vec2(0.0, stepSize));
    float up = SampleHeight(position + vec2(0.0, stepSize));
    vec3 normal = normalize(vec3(left - right, 2.0 * stepSize, down - up));

    vec2 materialUV = worldPosition.xz / pc.textureTileSize;
    vec3 grass = texture(materialTextures, vec3(materialUV, 0)).rgb;
    vec3 ground = texture(materialTextures, vec3(materialUV, 1)).rgb;
    vec3 snow = texture(materialTextures, vec3(materialUV, 2)).rgb;
    float grassCover = smoothstep(40.0, 65.0, worldPosition.y) * smoothstep(0.92, 0.98, normal.y);
    float snowCover = smoothstep(90.0, 110.0, worldPosition.y) * smoothstep(0.88, 0.97, normal.y);
    vec3 albedo = mix(mix(ground, grass, grassCover), snow, snowCover);

    if (pc.showLod != 0u) {
        float level = clamp(log2(lod) / log2(pc.tessellationLimit), 0.0, 1.0);
        albedo = mix(vec3(0.04, 0.2, 0.8), vec3(0.95, 0.15, 0.03), level);
    }

    float roughness = mix(mix(0.82, 0.94, grassCover), 0.65, snowCover);
    outAlbedoRoughness = vec4(albedo, roughness);
    outNormalMetallicAo = vec4(EncodeNormal(normal), 0.0, 1.0);
}
