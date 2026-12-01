struct Projector {
    mat4 localToWorld;
    mat4 worldToLocal;
};

layout(set = 0, binding = 5, std140) uniform Projectors {
    Projector projectors[3];
};

layout(push_constant) uniform PushConstants {
    mat4 inverseViewProjection;
    vec4 controls;
} pc;
