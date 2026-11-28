#version 450

layout(location = 0) flat out uint chunkIndex;

void main() {
    chunkIndex = uint(gl_InstanceIndex);
    vec2 corner = vec2(gl_VertexIndex & 1, (gl_VertexIndex >> 1) & 1);
    gl_Position = vec4(corner, 0.0, 1.0);
}
