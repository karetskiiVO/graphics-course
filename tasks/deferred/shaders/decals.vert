#version 450
#extension GL_GOOGLE_include_directive : require

#include "decal_projectors.glsl"

layout(location = 0) flat out int projectorIndex;

const int cubeIndices[36] = int[36](
    0, 2, 3, 0, 3, 1,
    4, 5, 7, 4, 7, 6,
    0, 4, 6, 0, 6, 2,
    1, 3, 7, 1, 7, 5,
    0, 1, 5, 0, 5, 4,
    2, 6, 7, 2, 7, 3
);

void main() {
    projectorIndex = gl_InstanceIndex;
    int corner = cubeIndices[gl_VertexIndex];
    vec3 localPosition = 2.0 * vec3(ivec3(corner, corner >> 1, corner >> 2) & ivec3(1)) - 1.0;
    vec4 worldPosition = projectors[projectorIndex].localToWorld * vec4(localPosition, 1.0);
    gl_Position = inverse(pc.inverseViewProjection) * worldPosition;

    gl_Position.z = min(gl_Position.z, gl_Position.w);
}
