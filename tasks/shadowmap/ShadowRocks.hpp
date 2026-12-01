#pragma once

#include <array>
#include <optional>

#include <etna/Buffer.hpp>
#include <etna/GraphicsPipeline.hpp>

#include "../instancing/RockScatter.hpp"


class ShadowRocks {
public:
    void Load();
    void Update(
        vk::CommandBuffer cmd,
        const RockScatter& scatter,
        const RockSettings& settings,
        const std::array<RockBounds, 2>& bounds,
        float heightScale,
        float terrainSize,
        const glm::mat4& lightVP,
        glm::vec3 camera
    );
    void Draw(vk::CommandBuffer cmd, const glm::mat4& lightVP);

private:
    struct Model {
        etna::Buffer vertices;
        etna::Buffer indices;
        etna::Buffer transforms;
        uint32_t indexCount = 0;
        uint32_t instanceCount = 0;
        std::size_t capacity = 0;
    };

    struct Placement {
        const RockScatter* scatter;
        glm::vec4 settings;
        std::array<glm::vec4, 2> bounds;
        glm::vec3 camera;
        float heightScale;
        float terrainSize;

        bool operator==(const Placement&) const = default;
    };

    std::array<Model, 2> models;
    etna::GraphicsPipeline pipeline;
    std::optional<Placement> placement;
};
