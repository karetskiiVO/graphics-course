#pragma once

#include <glm/glm.hpp>

#include <etna/ComputePipeline.hpp>
#include <etna/DescriptorSet.hpp>
#include <etna/Image.hpp>

class ShadowMap {
public:
    static constexpr uint32_t resolution = 4096;

    void Load();
    void BeginDepth(vk::CommandBuffer cmd);
    void EndDepth(vk::CommandBuffer cmd);
    void FilterMoments(vk::CommandBuffer cmd);

    const etna::Image& GetDepth() const { return depth; }
    etna::Binding DepthBinding() const;
    etna::Binding MomentsBinding() const;

    static glm::mat4 LightViewProjection(glm::vec3 direction, float terrainSize, float heightScale, float rockMargin);

private:
    etna::Image depth;
    etna::Image emptyMoments;
    etna::Image moments;
    vk::UniqueSampler depthSampler;
    vk::UniqueSampler momentsSampler;
    etna::ComputePipeline filter;
};
