#include "ShadowMap.hpp"
#include "../deferred/StartupCommands.hpp"

#include <algorithm>
#include <array>
#include <limits>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <etna/Etna.hpp>
#include <etna/GlobalContext.hpp>
#include <etna/PipelineManager.hpp>

namespace {

constexpr auto readOnly = vk::ImageLayout::eShaderReadOnlyOptimal;
constexpr auto colorAspect = vk::ImageAspectFlagBits::eColor;
constexpr auto depthAspect = vk::ImageAspectFlagBits::eDepth;

}

void ShadowMap::Load() {
    auto& context = etna::get_context();
    depth = context.createImage({
        .extent = {resolution, resolution, 1},
        .name = "sun shadow depth",
        .format = vk::Format::eD32Sfloat,
        .imageUsage = vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst,
    });
    emptyMoments = context.createImage({
        .extent = {1, 1, 1},
        .name = "unoccluded shadow moments",
        .format = vk::Format::eR32Sfloat,
        .imageUsage = vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled,
        .layers = 2,
    });
    vk::SamplerCreateInfo samplerInfo{
        .magFilter = vk::Filter::eNearest,
        .minFilter = vk::Filter::eNearest,
        .mipmapMode = vk::SamplerMipmapMode::eNearest,
        .addressModeU = vk::SamplerAddressMode::eClampToEdge,
        .addressModeV = vk::SamplerAddressMode::eClampToEdge,
        .addressModeW = vk::SamplerAddressMode::eClampToEdge,
    };
    depthSampler = etna::unwrap_vk_result(context.getDevice().createSamplerUnique(samplerInfo));
    const auto features = context.getPhysicalDevice().getFormatProperties(vk::Format::eR32Sfloat).optimalTilingFeatures;
    if (features & vk::FormatFeatureFlagBits::eSampledImageFilterLinear) {
        samplerInfo.magFilter = vk::Filter::eLinear;
        samplerInfo.minFilter = vk::Filter::eLinear;
    }
    momentsSampler = etna::unwrap_vk_result(context.getDevice().createSamplerUnique(samplerInfo));

    etna::create_program("filter shadow moments", {SHADOWMAP_SHADERS_ROOT "moments.comp.spv"});
    filter = context.getPipelineManager().createComputePipeline("filter shadow moments", {});

    StartupCommands startup{context};
    auto cmd = startup.Begin();
    etna::set_state(
        cmd,
        depth.get(),
        vk::PipelineStageFlagBits2::eClear,
        vk::AccessFlagBits2::eTransferWrite,
        vk::ImageLayout::eTransferDstOptimal,
        depthAspect
    );
    etna::set_state(
        cmd,
        emptyMoments.get(),
        vk::PipelineStageFlagBits2::eClear,
        vk::AccessFlagBits2::eTransferWrite,
        vk::ImageLayout::eTransferDstOptimal,
        colorAspect
    );
    etna::flush_barriers(cmd);
    cmd.clearDepthStencilImage(
        depth.get(),
        vk::ImageLayout::eTransferDstOptimal,
        vk::ClearDepthStencilValue{0.0f, 0},
        vk::ImageSubresourceRange{depthAspect, 0, 1, 0, 1}
    );
    cmd.clearColorImage(
        emptyMoments.get(),
        vk::ImageLayout::eTransferDstOptimal,
        vk::ClearColorValue{std::array<float, 4>{1.0f, 0.0f, 0.0f, 0.0f}},
        vk::ImageSubresourceRange{colorAspect, 0, 1, 0, 2}
    );
    etna::set_state(
        cmd,
        emptyMoments.get(),
        vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderSampledRead,
        readOnly,
        colorAspect
    );
    EndDepth(cmd);
    startup.SubmitAndWait();
}

void ShadowMap::BeginDepth(vk::CommandBuffer cmd) {
    etna::set_state(
        cmd,
        depth.get(),
        vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
        vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
        vk::ImageLayout::eDepthStencilAttachmentOptimal,
        depthAspect
    );
    etna::flush_barriers(cmd);
}

void ShadowMap::EndDepth(vk::CommandBuffer cmd) {
    etna::set_state(
        cmd,
        depth.get(),
        vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderSampledRead,
        readOnly,
        depthAspect
    );
    etna::flush_barriers(cmd);
}

void ShadowMap::FilterMoments(vk::CommandBuffer cmd) {
    if (!moments.get()) {
        moments = etna::get_context().createImage({
            .extent = {resolution, resolution, 1},
            .name = "filtered sun shadow moments",
            .format = vk::Format::eR32Sfloat,
            .imageUsage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
            .layers = 2,
        });
    }
    etna::set_state(
        cmd,
        moments.get(),
        vk::PipelineStageFlagBits2::eComputeShader,
        vk::AccessFlagBits2::eShaderStorageWrite,
        vk::ImageLayout::eGeneral,
        colorAspect
    );
    etna::flush_barriers(cmd);
    const auto descriptors = etna::create_descriptor_set(
        etna::get_shader_program("filter shadow moments").getDescriptorLayoutId(0), cmd, {
            etna::Binding{0, depth.genBinding(depthSampler.get(), readOnly)},
            etna::Binding{1, moments.genBinding({}, vk::ImageLayout::eGeneral, {.type = vk::ImageViewType::e2DArray})},
        }, BarrierBehavior::eSuppressBarriers
    );
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute, filter.getVkPipeline());
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, filter.getVkPipelineLayout(), 0, {descriptors.getVkSet()}, {});
    cmd.dispatch((resolution + 15) / 16, (resolution + 15) / 16, 1);
    etna::set_state(
        cmd,
        moments.get(),
        vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderSampledRead,
        readOnly,
        colorAspect
    );
    etna::flush_barriers(cmd);
}

etna::Binding ShadowMap::DepthBinding() const {
    return etna::Binding{5, depth.genBinding(depthSampler.get(), readOnly)};
}

etna::Binding ShadowMap::MomentsBinding() const {
    const auto& image = moments.get() ? moments : emptyMoments;
    return etna::Binding{6, image.genBinding(momentsSampler.get(), readOnly, {.type = vk::ImageViewType::e2DArray})};
}

glm::mat4 ShadowMap::LightViewProjection(glm::vec3 direction, float terrainSize, float heightScale, float rockMargin) {
    const glm::vec3 zenith{0, 1, 0};
    direction = glm::dot(direction, direction) > 1e-12f ? glm::normalize(direction) : zenith;
    const float margin = std::max(rockMargin, 0.01f);
    const glm::vec3 lower = glm::vec3{0, std::min(0.0f, heightScale), 0} - margin;
    const glm::vec3 upper = glm::vec3{terrainSize, std::max(0.0f, heightScale), terrainSize} + margin;
    const glm::vec3 center = 0.5f * (lower + upper);
    const glm::vec3 eye = center + direction * (0.5f * glm::length(upper - lower) + 1.0f);
    const glm::vec3 up = glm::quat(zenith, direction) * glm::vec3{0, 0, -1};
    const glm::mat4 view = glm::lookAtRH(eye, center, up);
    glm::vec3 lo{std::numeric_limits<float>::max()};
    glm::vec3 hi{std::numeric_limits<float>::lowest()};
    for (float x : {lower.x, upper.x}) {
        for (float y : {lower.y, upper.y}) {
            for (float z : {lower.z, upper.z}) {
                const glm::vec3 corner = glm::vec3(view * glm::vec4{x, y, z, 1.0f});
                lo = glm::min(lo, corner);
                hi = glm::max(hi, corner);
            }
        }
    }
    return glm::orthoRH_ZO(lo.x, hi.x, lo.y, hi.y, -lo.z, -hi.z) * view;
}
