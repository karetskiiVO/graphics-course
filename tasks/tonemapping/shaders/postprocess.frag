#version 450
#extension GL_GOOGLE_include_directive : require
#include "tonemapping.glsl"

layout(set = 0, binding = 0) uniform sampler2D hdr;
layout(std430, set = 0, binding = 1) readonly buffer LuminanceRange {
    uint minimum;
    uint maximum;
} bounds;
layout(std430, set = 0, binding = 2) readonly buffer ToneCurve {
    float cdf[binCount];
    float logExposure;
} curve;
layout(set = 0, binding = 3) uniform sampler3D colorLut;
layout(location = 0) out vec4 outColor;
layout(push_constant) uniform Settings {
    uint toneMode;
    uint colorCorrection;
    uint srgbBackbuffer;
} settings;

vec3 EncodeSrgb(vec3 color) {
    return mix(1.055 * pow(color, vec3(1.0 / 2.4)) - 0.055, 12.92 * color, lessThanEqual(color, vec3(0.0031308)));
}

vec3 DecodeSrgb(vec3 color) {
    return mix(pow((color + 0.055) / 1.055, vec3(2.4)), color / 12.92, lessThanEqual(color, vec3(0.04045)));
}

float Equalize(float luminance) {
    float logMin = LogLuminance(uintBitsToFloat(bounds.minimum));
    float logMax = LogLuminance(uintBitsToFloat(bounds.maximum));
    if (logMax - logMin < 1e-6) return luminance;

    float position = BinPosition(LogLuminance(luminance), logMin, logMax);
    uint bin = min(uint(position), binCount - 1u);
    float lower = bin == 0u ? 0.0 : curve.cdf[bin - 1u];
    float probability = mix(lower, curve.cdf[bin], position - float(bin));

    const float displayBlack = 0.01;
    float displayLuminance = exp2(mix(log2(displayBlack), 0.0, probability));
    return (displayLuminance - displayBlack) / (1.0 - displayBlack);
}

void main() {
    vec3 color = max(texelFetch(hdr, ivec2(gl_FragCoord.xy), 0).rgb, vec3(0.0));
    float luminance = Luminance(color);
    if (settings.toneMode == 1u) {
        float exposure = exp2(curve.logExposure);
        color *= exposure / (1.0 + luminance * exposure);
    } else if (settings.toneMode == 2u && luminance > minLuminance) {
        color *= Equalize(luminance) / luminance;
    }

    color = EncodeSrgb(color);
    if (settings.colorCorrection != 0u) color = texture(colorLut, color).rgb;
    if (settings.srgbBackbuffer != 0u) color = DecodeSrgb(color);
    outColor = vec4(color, 1.0);
}
