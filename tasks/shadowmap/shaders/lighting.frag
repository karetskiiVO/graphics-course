#version 450
#extension GL_GOOGLE_include_directive : require

#include "../../deferred/shaders/gbuffer.glsl"

layout(set = 0, binding = 0) uniform sampler2D albedoRoughness;
layout(set = 0, binding = 1) uniform sampler2D normalMetallicAo;
layout(set = 0, binding = 2) uniform sampler2D depthBuffer;

layout(set = 0, binding = 3, std140) uniform Lighting {
    mat4 inverseViewProjection;
    vec4 cameraPosition;
    vec4 sunDirectionIntensity;
    vec4 sunColor;
    mat4 inverseSkyViewProjection;
    mat4 lightViewProjection;
    mat4 normalToLightClip;
    int shadowMode;
    float depthBias;
    float slopeBias;
    float minimumVariance;
} lighting;

layout(set = 0, binding = 4) uniform samplerCube skyCubemap;
layout(set = 0, binding = 5) uniform sampler2D shadowDepth;
layout(set = 0, binding = 6) uniform sampler2DArray shadowMoments;

layout(location = 0) out vec4 outColor;

const float PI = 3.14159265359;

float SunVisibility(vec3 position, vec3 normal) {
    if (lighting.shadowMode == 0) return 1.0;
    vec4 clip = lighting.lightViewProjection * vec4(position, 1.0);
    vec3 ndc = clip.xyz / clip.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))) ||
        ndc.z < 0.0 || ndc.z > 1.0) return 1.0;

    float cosine = clamp(dot(normal, lighting.sunDirectionIntensity.xyz), 0.0, 1.0);
    float receiver = ndc.z + lighting.depthBias + lighting.slopeBias * (1.0 - cosine);
    if (lighting.shadowMode == 3) {
        float depth = 0.5 - receiver;
        float mean = textureLod(shadowMoments, vec3(uv, 0.0), 0.0).r;
        if (depth <= mean) return 1.0;
        float second = textureLod(shadowMoments, vec3(uv, 1.0), 0.0).r;
        float variance = max(second - mean * mean, lighting.minimumVariance);
        float delta = depth - mean;
        float probability = variance / (variance + delta * delta);
        return clamp((probability - 0.55) / 0.45, 0.0, 1.0);
    }

    ivec2 size = textureSize(shadowDepth, 0);
    ivec2 center = ivec2(uv * vec2(size));
    vec3 plane = mat3(lighting.normalToLightClip) * normal;
    vec2 gradient = abs(plane.z) > 0.00001 ? clamp(-2.0 * plane.xy / plane.z, -16.0, 16.0) : vec2(0.0);
    vec2 centerOffset = (vec2(center) + 0.5) / vec2(size) - uv;
    float centerDepth = receiver + dot(gradient, centerOffset);
    if (lighting.shadowMode == 1)
        return step(texelFetch(shadowDepth, center, 0).r, centerDepth);

    float visibility = 0.0;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            ivec2 texel = center + ivec2(x, y);
            if (any(lessThan(texel, ivec2(0))) || any(greaterThanEqual(texel, size))) {
                visibility += 1.0;
                continue;
            }
            vec2 offset = vec2(x, y) / vec2(size);
            visibility += step(texelFetch(shadowDepth, texel, 0).r, centerDepth + dot(gradient, offset));
        }
    }
    return visibility / 25.0;
}

float Geometry(float cosine, float roughness) {
    float k = (roughness + 1.0) * (roughness + 1.0) / 8.0;
    return cosine / max(cosine * (1.0 - k) + k, 0.0001);
}

vec3 EvaluateLight(vec3 n, vec3 v, vec3 l, vec3 albedo, float roughness, float metallic) {
    float nl = max(dot(n, l), 0.0);
    if (nl == 0.0) return vec3(0.0);

    vec3 halfVector = v + l;
    vec3 h = halfVector * inversesqrt(max(dot(halfVector, halfVector), 0.0001));
    float nv = max(dot(n, v), 0.0001);
    float nh = max(dot(n, h), 0.0);
    float a = roughness * roughness;
    float denominator = nh * nh * (a * a - 1.0) + 1.0;
    float distribution = a * a / max(PI * denominator * denominator, 0.0001);

    vec3 f0 = mix(vec3(0.04), albedo, metallic);
    vec3 fresnel = f0 + (1.0 - f0) * pow(1.0 - clamp(dot(h, v), 0.0, 1.0), 5.0);
    vec3 specular = distribution * Geometry(nv, roughness) * Geometry(nl, roughness) * fresnel / max(4.0 * nv * nl, 0.0001);
    vec3 diffuse = (1.0 - fresnel) * (1.0 - metallic) * albedo / PI;
    return (diffuse + specular) * nl;
}

void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    float depth = texelFetch(depthBuffer, pixel, 0).r;
    vec2 uv = gl_FragCoord.xy / vec2(textureSize(depthBuffer, 0));
    vec3 position = ReconstructPosition(uv, depth, lighting.inverseViewProjection);
    vec3 faceNormal = cross(dFdx(position), dFdy(position));
    if (depth == 1.0) {
        vec3 rayDir = normalize(ReconstructPosition(uv, 1.0, lighting.inverseSkyViewProjection));
        vec3 sky = textureLod(skyCubemap, rayDir, 0.0).rgb;
        outColor = vec4(pow(max(sky, vec3(0.0)), vec3(1.0 / 2.2)), 1.0);
        return;
    }

    vec4 albedoData = texelFetch(albedoRoughness, pixel, 0);
    vec4 normalData = texelFetch(normalMetallicAo, pixel, 0);
    vec3 albedo = albedoData.rgb;
    float roughness = clamp(albedoData.a, 0.08, 1.0);
    float metallic = normalData.b;
    vec3 n = DecodeNormal(normalData.rg);
    float faceLength = length(faceNormal);
    vec3 receiverNormal = faceLength > 1e-8 ? faceNormal / faceLength : n;
    float alignment = dot(receiverNormal, n);
    receiverNormal = abs(alignment) < 0.3 ? n : receiverNormal * sign(alignment);
    vec3 toCamera = lighting.cameraPosition.xyz - position;
    float cameraDistance = length(toCamera);
    vec3 v = toCamera / max(cameraDistance, 0.0001);

    vec3 color = albedo * vec3(0.16, 0.2, 0.25) * normalData.a;
    vec3 sunDirection = lighting.sunDirectionIntensity.xyz;
    vec3 sunRadiance = lighting.sunColor.rgb * lighting.sunDirectionIntensity.w;
    color += EvaluateLight(n, v, sunDirection, albedo, roughness, metallic) * sunRadiance * SunVisibility(position, receiverNormal);

    float fog = 1.0 - exp(-cameraDistance * 0.00065);
    color = mix(color, vec3(0.48, 0.67, 0.85), fog);
    outColor = vec4(pow(max(color, vec3(0.0)), vec3(1.0 / 2.2)), 1.0);
}
