const uint binCount = 100;
const uint groupWidth = 16;
const uint groupSize = groupWidth * groupWidth;
const float minLuminance = 1e-6;

float Luminance(vec3 linearRgb) {
    return dot(linearRgb, vec3(0.2126, 0.7152, 0.0722));
}

float LogLuminance(float luminance) {
    return log2(clamp(luminance, minLuminance, 65024.0));
}

float BinPosition(float logLuminance, float logMin, float logMax) {
    return float(binCount) * clamp((logLuminance - logMin) / max(logMax - logMin, 1e-6), 0.0, 1.0);
}
