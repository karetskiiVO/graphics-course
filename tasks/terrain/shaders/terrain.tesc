#version 450
#extension GL_GOOGLE_include_directive : require

#include "terrain.glsl"

layout(vertices = 4) out;
layout(location = 0) flat in uint chunkIndex[];
layout(location = 0) patch out float tessellation;
layout(location = 1) patch out vec2 chunkOrigin;

float EdgeLevel(vec2 worldXZ) {
    vec3 position = vec3(worldXZ.x, SampleHeight(worldXZ), worldXZ.y);
    float level = pc.lodDistanceScale / max(distance(pc.cameraPosition.xyz, position), 1.0);

    return clamp(exp2(ceil(log2(max(level, 2.0)))), 2.0, pc.tessellationLimit);
}

void main() {
    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;

    if (gl_InvocationID == 0) {
        uint index = chunkIndex[0];
        chunkOrigin = vec2(index % pc.gridWidth, index / pc.gridWidth) * pc.chunkSize;
        gl_TessLevelOuter[0] = EdgeLevel(chunkOrigin + vec2(0.0, 0.5) * pc.chunkSize);
        gl_TessLevelOuter[1] = EdgeLevel(chunkOrigin + vec2(0.5, 0.0) * pc.chunkSize);
        gl_TessLevelOuter[2] = EdgeLevel(chunkOrigin + vec2(1.0, 0.5) * pc.chunkSize);
        gl_TessLevelOuter[3] = EdgeLevel(chunkOrigin + vec2(0.5, 1.0) * pc.chunkSize);
        gl_TessLevelInner[0] = max(gl_TessLevelOuter[1], gl_TessLevelOuter[3]);
        gl_TessLevelInner[1] = max(gl_TessLevelOuter[0], gl_TessLevelOuter[2]);
        tessellation = max(gl_TessLevelInner[0], gl_TessLevelInner[1]);
    }
}
