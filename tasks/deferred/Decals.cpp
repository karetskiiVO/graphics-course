#include "Decals.hpp"
#include "../instancing/RockScatter.hpp"
#include "StartupCommands.hpp"

#include <cstring>
#include <memory>

#include <glm/ext.hpp>
#include <imgui.h>
#include <stb_image.h>

#include <etna/Etna.hpp>
#include <etna/GlobalContext.hpp>
#include <etna/PipelineManager.hpp>


namespace {

struct Placement {
    glm::vec2 position;
    glm::vec3 halfSize;
    float rotation;
};
struct Projector {
    glm::mat4 localToWorld;
    glm::mat4 worldToLocal;
};
constexpr std::array placements{
    Placement{{632, 776}, {1.9f, 4, 1.9f}, 0.36f},
    Placement{{612, 767}, {2.3f, 5, 2.3f}, -0.75f},
    Placement{{606, 720}, {1.5f, 5, 1.5f}, 0.6f},
};

}

void Decals::Load() {
    etna::create_program("projective decals", {
        DEFERRED_SHADERS_ROOT "decals.vert.spv",
        DEFERRED_SHADERS_ROOT "decals.frag.spv",
    });

    auto load = [](const char* path, int& w, int& h, int requiredChannels) {
        int channels;
        std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels{
            stbi_load(path, &w, &h, &channels, STBI_rgb_alpha), stbi_image_free};
        ETNA_VERIFYF(pixels, "Cannot decode decal texture {}: {}", path, stbi_failure_reason());
        ETNA_VERIFYF(w > 0 && h > 0 && channels >= requiredChannels,
                     "Invalid decal texture {} ({}x{}, {} channels)", path, w, h, channels);
        return pixels;
    };
    int width, height, normalWidth, normalHeight;
    const auto colorPixels = load(GRAPHICS_COURSE_RESOURCES_ROOT "/textures/decals/ground_decal_color.png",
                                  width, height, STBI_rgb_alpha);
    const auto normalPixels = load(GRAPHICS_COURSE_RESOURCES_ROOT "/textures/decals/ground_decal_normal_roughness.png",
                                   normalWidth, normalHeight, STBI_rgb);
    ETNA_VERIFYF(width == normalWidth && height == normalHeight,
                 "Decal texture dimensions differ: color {}x{}, normal/roughness {}x{}",
                 width, height, normalWidth, normalHeight);

    auto& context = etna::get_context();
    auto createTexture = [&](const char* name, vk::Format format) {
        return context.createImage({
            .extent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1},
            .name = name,
            .format = format,
            .imageUsage = vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled,
        });
    };
    albedo = createTexture("decal albedo and opacity", vk::Format::eR8G8B8A8Srgb);
    normalRoughness = createTexture("decal normal and roughness", vk::Format::eR8G8B8A8Unorm);
    sampler = etna::Sampler({
        .filter = vk::Filter::eLinear,
        .addressMode = vk::SamplerAddressMode::eClampToEdge,
        .name = "decal material sampler",
        .maxLod = 0.0f,
    });
    projectors = context.createBuffer({
        .size = sizeof(Projector) * placements.size(),
        .bufferUsage = vk::BufferUsageFlagBits::eUniformBuffer | vk::BufferUsageFlagBits::eTransferDst,
        .name = "decal projectors",
    });
    const auto imageBytes = static_cast<std::size_t>(width) * height * STBI_rgb_alpha;
    auto upload = context.createBuffer({
        .size = imageBytes * 2,
        .bufferUsage = vk::BufferUsageFlagBits::eTransferSrc,
        .memoryUsage = VMA_MEMORY_USAGE_CPU_ONLY,
        .name = "decal texture upload",
    });
    auto* mapped = upload.map();
    std::memcpy(mapped, colorPixels.get(), imageBytes);
    std::memcpy(mapped + imageBytes, normalPixels.get(), imageBytes);
    upload.unmap();

    StartupCommands startup{context};
    auto cmd = startup.Begin();
    const std::array images{&albedo, &normalRoughness};
    for (std::size_t i = 0; i < images.size(); ++i) {
        const auto& image = *images[i];
        etna::set_state(
            cmd, image.get(), vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite,
            vk::ImageLayout::eTransferDstOptimal, vk::ImageAspectFlagBits::eColor
        );
        etna::flush_barriers(cmd);
        cmd.copyBufferToImage(upload.get(), image.get(), vk::ImageLayout::eTransferDstOptimal, {
            vk::BufferImageCopy{
                .bufferOffset = i * imageBytes,
                .imageSubresource = {.aspectMask = vk::ImageAspectFlagBits::eColor, .layerCount = 1},
                .imageExtent = image.getExtent(),
            },
        });
        etna::set_state(
            cmd, image.get(), vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderSampledRead,
            vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageAspectFlagBits::eColor
        );
    }
    etna::flush_barriers(cmd);
    startup.SubmitAndWait();
}

void Decals::UpdateProjectors(vk::CommandBuffer cmd, const RockScatter& scatter, float heightScale) {
    if (heightScale == projectorHeightScale && sizeScale == projectorSizeScale) return;

    std::array<Projector, placements.size()> transforms;
    for (std::size_t i = 0; i < placements.size(); ++i) {
        const auto& [position, halfSize, rotation] = placements[i];
        const glm::vec3 center{position.x, heightScale * scatter.SampleHeight(position), position.y};
        const glm::vec3 scaledHalfSize{halfSize.x * sizeScale, halfSize.y, halfSize.z * sizeScale};
        const auto localToWorld = glm::translate(glm::mat4{1}, center)
            * glm::rotate(glm::mat4{1}, rotation, glm::vec3{0, 1, 0})
            * glm::scale(glm::mat4{1}, scaledHalfSize);
        transforms[i] = {localToWorld, glm::inverse(localToWorld)};
    }

    etna::set_state(cmd, projectors.get(), vk::PipelineStageFlagBits2::eAllTransfer, vk::AccessFlagBits2::eTransferWrite);
    etna::flush_barriers(cmd);
    cmd.updateBuffer(projectors.get(), 0, sizeof(transforms), transforms.data());
    etna::set_state(
        cmd, projectors.get(),
        vk::PipelineStageFlagBits2::eVertexShader | vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eUniformRead
    );
    etna::flush_barriers(cmd);
    projectorHeightScale = heightScale;
    projectorSizeScale = sizeScale;
}

void Decals::CreatePipeline(const std::array<vk::Format, 2>& formats) {
    constexpr vk::PipelineColorBlendAttachmentState attachment{
        .colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG
            | vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA,
    };
    pipeline = etna::get_context().getPipelineManager().createGraphicsPipeline("projective decals", {
        .rasterizationConfig = {
            .cullMode = vk::CullModeFlagBits::eFront,
            .frontFace = vk::FrontFace::eCounterClockwise,
        },
        .blendingConfig = {.attachments = {attachment, attachment}},
        .depthConfig = {.depthTestEnable = vk::False, .depthWriteEnable = vk::False},
        .fragmentShaderOutput = {.colorAttachmentFormats = {formats[0], formats[1]}},
    });
}

void Decals::DrawGui() {
    ImGui::SliderFloat("Decal size", &sizeScale, 0.25f, 4.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SliderFloat("Decal opacity", &opacity, 0.0f, 1.0f);
    ImGui::SliderFloat("Decal normal / roughness strength", &strength, 0.0f, 1.0f);
}

void Decals::Draw(
    vk::CommandBuffer cmd, const glm::mat4& inverseViewProjection,
    const etna::Image& albedoRoughness, const etna::Image& normalMaterial,
    const etna::Image& depth, const etna::Sampler& gbufferSampler
) {
    constexpr auto readOnly = vk::ImageLayout::eShaderReadOnlyOptimal;
    const auto programInfo = etna::get_shader_program("projective decals");
    const auto descriptorSet = etna::create_descriptor_set(
        programInfo.getDescriptorLayoutId(0), cmd, {
            etna::Binding{0, albedoRoughness.genBinding(gbufferSampler.get(), readOnly)},
            etna::Binding{1, normalMaterial.genBinding(gbufferSampler.get(), readOnly)},
            etna::Binding{2, depth.genBinding(gbufferSampler.get(), readOnly)},
            etna::Binding{3, albedo.genBinding(sampler.get(), readOnly)},
            etna::Binding{4, normalRoughness.genBinding(sampler.get(), readOnly)},
            etna::Binding{5, projectors.genBinding()},
        }, BarrierBehavior::eSuppressBarriers
    );
    const struct PushConstants {
        glm::mat4 inverseViewProjection;
        glm::vec4 controls;
    } constants{inverseViewProjection, {opacity, strength, 0, 0}};

    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline.getVkPipeline());
    cmd.bindDescriptorSets(
        vk::PipelineBindPoint::eGraphics, pipeline.getVkPipelineLayout(),
        0, {descriptorSet.getVkSet()}, {}
    );
    cmd.pushConstants(
        pipeline.getVkPipelineLayout(), vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment,
        0, sizeof(constants), &constants
    );
    cmd.draw(36, static_cast<uint32_t>(placements.size()), 0, 0);
}
