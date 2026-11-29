#version 450

layout(location = 0) in vec3 position;
layout(set = 0, binding = 0, std430) readonly buffer Transforms {
    mat4 model[];
};
layout(push_constant) uniform ShadowView {
    mat4 lightVP;
} pc;

void main() {
    gl_Position = pc.lightVP * (model[gl_InstanceIndex] * vec4(position, 1.0));
}
