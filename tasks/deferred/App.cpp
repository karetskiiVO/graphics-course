#include "App.hpp"
#include "StartupCommands.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <initializer_list>
#include <stdexcept>

#include <imgui.h>
#include <stb_image.h>
#include <spdlog/spdlog.h>

#include <etna/Etna.hpp>
#include <etna/GlobalContext.hpp>
#include <etna/PipelineManager.hpp>
#include <etna/RenderTargetStates.hpp>


namespace {

struct ImageState {
    vk::ImageLayout layout;
    vk::PipelineStageFlags2 stages;
    vk::AccessFlags2 access;
};

constexpr ImageState discarded{vk::ImageLayout::eUndefined, {}, {}};
constexpr ImageState depthWrite{
    vk::ImageLayout::eDepthStencilAttachmentOptimal,
    vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
    vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
};
constexpr ImageState depthLoad{
    depthWrite.layout, depthWrite.stages, depthWrite.access | vk::AccessFlagBits2::eDepthStencilAttachmentRead,
};
constexpr ImageState colorWrite{
    vk::ImageLayout::eColorAttachmentOptimal,
    vk::PipelineStageFlagBits2::eColorAttachmentOutput,
    vk::AccessFlagBits2::eColorAttachmentWrite,
};
constexpr ImageState colorLoad{
    colorWrite.layout, colorWrite.stages, colorWrite.access | vk::AccessFlagBits2::eColorAttachmentRead,
};
constexpr ImageState copySource{
    vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferRead,
};
constexpr ImageState copyDestination{
    vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite,
};
constexpr ImageState decalWrites{
    colorWrite.layout, colorWrite.stages | copyDestination.stages, colorWrite.access | copyDestination.access,
};
constexpr ImageState sampled{
    vk::ImageLayout::eShaderReadOnlyOptimal,
    vk::PipelineStageFlagBits2::eFragmentShader,
    vk::AccessFlagBits2::eShaderSampledRead,
};

vk::ImageMemoryBarrier2 ImageBarrier(const etna::Image& image, ImageState before, ImageState after) {
    return {
        .srcStageMask = before.stages,
        .srcAccessMask = before.access,
        .dstStageMask = after.stages,
        .dstAccessMask = after.access,
        .oldLayout = before.layout,
        .newLayout = after.layout,
        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
        .image = image.get(),
        .subresourceRange = {.aspectMask = image.getAspectMaskByFormat(), .levelCount = 1, .layerCount = 1},
    };
}

void TransitionImages(vk::CommandBuffer cmd, std::initializer_list<vk::ImageMemoryBarrier2> barriers) {
    cmd.pipelineBarrier2({
        .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
        .pImageMemoryBarriers = barriers.begin(),
    });
}

}

App::App(bool benchmark)
    : resolution{1280, 720}
    , benchmark{benchmark}
    , wideGBuffer{benchmark}
{
    {
        auto glfwInstExts = windowing.getRequiredVulkanInstanceExtensions();
        std::vector<const char*> instanceExtensions{glfwInstExts.begin(), glfwInstExts.end()};
        std::vector<const char*> deviceExtensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};

        etna::initialize(etna::InitParams{
            .applicationName = "Deferred shading",
            .applicationVersion = VK_MAKE_VERSION(0, 1, 0),
            .instanceExtensions = instanceExtensions,
            .deviceExtensions = deviceExtensions,
            .features = vk::PhysicalDeviceFeatures2{.features = {
                .tessellationShader = vk::True,
                .fillModeNonSolid = vk::True,
            }},
            .physicalDeviceIndexOverride = {},
            .numFramesInFlight = 1,
        });
    }

    auto& context = etna::get_context();
    maxTessellationLevel = static_cast<int>(
        context.getPhysicalDevice().getProperties().limits.maxTessellationGenerationLevel);
    tessellationLimit = std::min(tessellationLimit, maxTessellationLevel);

    osWindow = windowing.createWindow(OsWindow::CreateInfo{
        .resolution = resolution,
    });

    {
        auto surface = osWindow->createVkSurface(context.getInstance());
        vkWindow = context.createWindow(etna::Window::CreateInfo{
            .surface = std::move(surface),
        });
    }

    commandManager = context.createPerFrameCmdMgr();

    etna::create_program("terrain heightmap", {TERRAIN_SHADERS_ROOT "heightmap.comp.spv"});
    etna::create_program("terrain depth", {
        TERRAIN_SHADERS_ROOT "terrain.vert.spv",
        TERRAIN_SHADERS_ROOT "terrain.tesc.spv",
        TERRAIN_SHADERS_ROOT "terrain.tese.spv",
    });
    etna::create_program("terrain", {
        TERRAIN_SHADERS_ROOT "terrain.vert.spv",
        TERRAIN_SHADERS_ROOT "terrain.tesc.spv",
        TERRAIN_SHADERS_ROOT "terrain.tese.spv",
        DEFERRED_SHADERS_ROOT "terrain.frag.spv",
    });
    etna::create_program("rocks depth", {DEFERRED_SHADERS_ROOT "rocks-invariant.vert.spv"});
    etna::create_program("instanced rocks", {
        DEFERRED_SHADERS_ROOT "rocks-invariant.vert.spv",
        DEFERRED_SHADERS_ROOT "rocks.frag.spv",
    });
    etna::create_program("deferred lighting", {
        DEFERRED_SHADERS_ROOT "fullscreen.vert.spv",
        DEFERRED_SHADERS_ROOT "lighting.frag.spv",
    });

    sampler = etna::Sampler({
        .filter = vk::Filter::eLinear,
        .addressMode = vk::SamplerAddressMode::eClampToEdge,
        .name = "heightmap sampler",
        .maxLod = 0.0f,
    });
    gbufferSampler = etna::Sampler({
        .filter = vk::Filter::eNearest,
        .addressMode = vk::SamplerAddressMode::eClampToEdge,
        .name = "G-buffer sampler",
        .maxLod = 0.0f,
    });
    lightingBuffer = context.createBuffer({
        .size = sizeof(Lighting),
        .bufferUsage = vk::BufferUsageFlagBits::eUniformBuffer | vk::BufferUsageFlagBits::eTransferDst,
        .name = "deferred lighting uniforms",
    });

    spdlog::info("Generating terrain heightmap");
    GenerateHeightmap();
    LoadMaterialTextures();
    spdlog::info("Reading terrain heightmap for rock placement");
    scatter = std::make_unique<RockScatter>(ReadHeightmap(), heightmapSize, terrainSize);
    rocks[0].Load(GRAPHICS_COURSE_RESOURCES_ROOT "/rocks/boulder_01/boulder_01_1k.gltf");
    rocks[1].Load(GRAPHICS_COURSE_RESOURCES_ROOT "/rocks/rock_09/rock_09_1k.gltf");
    decals.Load();
    RecreateSwapchain();

    camera.zNear = 0.5f;
    camera.zFar = 4000.0f;
    camera.lookAt(
        {640, heightScale * scatter->SampleHeight({640, 800}) + 8.0f, 800},
        {600, heightScale * scatter->SampleHeight({600, 720}) + 2.0f, 720}, {0, 1, 0}
    );

    if (benchmark) {
        const auto physicalDevice = context.getPhysicalDevice();
        const auto properties = physicalDevice.getProperties();
        timestampBits = physicalDevice.getQueueFamilyProperties()[context.getQueueFamilyIdx()].timestampValidBits;
        if (timestampBits == 0) throw std::runtime_error("The graphics queue does not support timestamp queries");
        timestampToMs = properties.limits.timestampPeriod / 1e6;
        timestamps = etna::unwrap_vk_result(context.getDevice().createQueryPoolUnique({
            .queryType = vk::QueryType::eTimestamp,
            .queryCount = 4,
        }));
        spdlog::info("G-buffer benchmark on {} at {}x{}", properties.deviceName.data(), resolution.x, resolution.y);
    }
}

App::~App() {
    ETNA_CHECK_VK_RESULT(etna::get_context().getDevice().waitIdle());
}

void App::GenerateHeightmap() {
    auto& context = etna::get_context();
    heightmap = context.createImage({
        .extent = vk::Extent3D{heightmapSize, heightmapSize, 1},
        .name = "four-octave Perlin heightmap",
        .format = vk::Format::eR32Sfloat,
        .imageUsage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc,
    });

    indices = context.createBuffer({
        .size = 4 * sizeof(uint32_t),
        .bufferUsage = vk::BufferUsageFlagBits::eIndexBuffer | vk::BufferUsageFlagBits::eTransferDst,
        .name = "terrain patch indices",
    });

    StartupCommands startup{context};
    const std::array<uint32_t, 4> corners{0, 1, 2, 3};

    auto heightmapPipeline = context.getPipelineManager().createComputePipeline("terrain heightmap", {});
    auto cmd = startup.Begin();

    etna::set_state(cmd, indices.get(), vk::PipelineStageFlagBits2::eAllTransfer, vk::AccessFlagBits2::eTransferWrite);
    etna::flush_barriers(cmd);
    cmd.updateBuffer<uint32_t>(indices.get(), 0, corners);
    etna::set_state(cmd, indices.get(), vk::PipelineStageFlagBits2::eIndexInput, vk::AccessFlagBits2::eIndexRead);
    etna::flush_barriers(cmd);

    auto programInfo = etna::get_shader_program("terrain heightmap");
    const auto descriptorSet = etna::create_descriptor_set(
        programInfo.getDescriptorLayoutId(0), cmd,
        {etna::Binding{0, heightmap.genBinding({}, vk::ImageLayout::eGeneral)}}
    );
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute, heightmapPipeline.getVkPipeline());
    cmd.bindDescriptorSets(
        vk::PipelineBindPoint::eCompute, heightmapPipeline.getVkPipelineLayout(),
        0, {descriptorSet.getVkSet()}, {}
    );
    etna::flush_barriers(cmd);
    cmd.dispatch((heightmapSize + 15) / 16, (heightmapSize + 15) / 16, 1);

    etna::set_state(
        cmd, heightmap.get(),
        vk::PipelineStageFlagBits2::eTessellationControlShader
        | vk::PipelineStageFlagBits2::eTessellationEvaluationShader
        | vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderSampledRead,
        vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageAspectFlagBits::eColor
    );
    etna::flush_barriers(cmd);
    startup.SubmitAndWait();
}

void App::LoadMaterialTextures() {
    constexpr std::array paths{
        GRAPHICS_COURSE_RESOURCES_ROOT "/textures/terrain/grass.jpg",
        GRAPHICS_COURSE_RESOURCES_ROOT "/textures/terrain/ground.jpg",
        GRAPHICS_COURSE_RESOURCES_ROOT "/textures/terrain/snow.jpg",
    };
    constexpr uint32_t layers = static_cast<uint32_t>(paths.size());
    int width, height;
    ETNA_VERIFYF(stbi_info(paths[0], &width, &height, nullptr),
                 "Cannot read terrain material {}: {}", paths[0], stbi_failure_reason());
    ETNA_VERIFYF(width > 0 && width == height, "Expected a square terrain material: {}", paths[0]);
    const auto size = static_cast<uint32_t>(width);
    const uint32_t mipLevels = std::bit_width(size);
    const size_t layerBytes = static_cast<size_t>(size) * size * STBI_rgb_alpha;

    auto& context = etna::get_context();
    auto staging = context.createBuffer({
        .size = layerBytes * layers,
        .bufferUsage = vk::BufferUsageFlagBits::eTransferSrc,
        .memoryUsage = VMA_MEMORY_USAGE_CPU_ONLY,
        .name = "terrain material upload",
    });
    auto* dst = staging.map();
    for (uint32_t layer = 0; layer < layers; ++layer) {
        int w, h;
        std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels{
            stbi_load(paths[layer], &w, &h, nullptr, STBI_rgb_alpha), stbi_image_free};
        ETNA_VERIFYF(pixels, "Cannot decode terrain material {}: {}", paths[layer], stbi_failure_reason());
        ETNA_VERIFYF(w == width && h == height, "Expected a {}x{} material: {}", width, height, paths[layer]);
        std::memcpy(dst + layer * layerBytes, pixels.get(), layerBytes);
    }
    staging.unmap();

    materialTextures = context.createImage({
        .extent = vk::Extent3D{size, size, 1},
        .name = "grass, ground and snow albedo",
        .format = vk::Format::eR8G8B8A8Srgb,
        .imageUsage = vk::ImageUsageFlagBits::eSampled
                    | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        .layers = layers,
        .mipLevels = mipLevels,
    });
    materialSampler = etna::Sampler({
        .filter = vk::Filter::eLinear,
        .addressMode = vk::SamplerAddressMode::eRepeat,
        .name = "terrain material sampler",
    });

    StartupCommands startup{context};
    auto cmd = startup.Begin();
    etna::set_state(cmd, materialTextures.get(), vk::PipelineStageFlagBits2::eCopy,
                    vk::AccessFlagBits2::eTransferWrite, vk::ImageLayout::eTransferDstOptimal,
                    vk::ImageAspectFlagBits::eColor);
    etna::flush_barriers(cmd);
    const vk::BufferImageCopy upload{
        .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, layers},
        .imageExtent = {size, size, 1},
    };
    cmd.copyBufferToImage(staging.get(), materialTextures.get(), vk::ImageLayout::eTransferDstOptimal, upload);

    for (uint32_t mip = 1; mip < mipLevels; ++mip) {
        etna::set_state(
            cmd, materialTextures.get(),
            vk::PipelineStageFlagBits2::eBlit,
            vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite,
            vk::ImageLayout::eGeneral, vk::ImageAspectFlagBits::eColor,
            ForceSetState::eTrue
        );
        etna::flush_barriers(cmd);
        int32_t srcSize = size >> (mip - 1);
        int32_t dstSize = size >> mip;
        auto region = vk::ImageBlit{
            .srcSubresource = {vk::ImageAspectFlagBits::eColor, mip - 1, 0, layers},
            .srcOffsets = std::array{vk::Offset3D{}, vk::Offset3D{srcSize, srcSize, 1}},
            .dstSubresource = {vk::ImageAspectFlagBits::eColor, mip, 0, layers},
            .dstOffsets = std::array{vk::Offset3D{}, vk::Offset3D{dstSize, dstSize, 1}},
        };
        cmd.blitImage(
            materialTextures.get(),
            vk::ImageLayout::eGeneral,
            materialTextures.get(),
            vk::ImageLayout::eGeneral, region, vk::Filter::eLinear
        );
    }
    etna::set_state(
        cmd, materialTextures.get(),
        vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderSampledRead,
        vk::ImageLayout::eShaderReadOnlyOptimal,
        vk::ImageAspectFlagBits::eColor
    );
    etna::flush_barriers(cmd);
    startup.SubmitAndWait();
}

void App::CreatePipelines() {
    auto& pipelineManager = etna::get_context().getPipelineManager();
    auto format = wideGBuffer ? vk::Format::eR32G32B32A32Sfloat : vk::Format::eR8G8B8A8Unorm;

    std::array colorFormats{format, format};
    etna::GraphicsPipeline::CreateInfo pipelineInfo{
        .inputAssemblyConfig = {.topology = vk::PrimitiveTopology::ePatchList},
        .tessellationConfig = {.patchControlPoints = 4},
        .fragmentShaderOutput = {
            .depthAttachmentFormat = depthFormat,
        },
    };
    auto blend = pipelineInfo.blendingConfig.attachments.front();
    pipelineInfo.blendingConfig.attachments.clear();
    depthPipeline = pipelineManager.createGraphicsPipeline("terrain depth", pipelineInfo);
    pipelineInfo.rasterizationConfig.polygonMode = vk::PolygonMode::eLine;
    wireframeDepthPipeline = pipelineManager.createGraphicsPipeline("terrain depth", pipelineInfo);

    pipelineInfo.blendingConfig.attachments.assign(colorFormats.size(), blend);
    pipelineInfo.depthConfig.depthCompareOp = vk::CompareOp::eEqual;
    pipelineInfo.depthConfig.depthWriteEnable = vk::False;
    pipelineInfo.fragmentShaderOutput.colorAttachmentFormats.assign(colorFormats.begin(), colorFormats.end());
    pipelineInfo.rasterizationConfig.polygonMode = vk::PolygonMode::eFill;
    pipeline = pipelineManager.createGraphicsPipeline("terrain", pipelineInfo);
    pipelineInfo.rasterizationConfig.polygonMode = vk::PolygonMode::eLine;
    wireframePipeline = pipelineManager.createGraphicsPipeline("terrain", pipelineInfo);
    for (auto& rock : rocks) rock.CreatePipelines(colorFormats, depthFormat);
    decals.CreatePipeline(colorFormats);
    lightingPipeline = pipelineManager.createGraphicsPipeline("deferred lighting", {
        .depthConfig = {.depthTestEnable = vk::False, .depthWriteEnable = vk::False},
        .fragmentShaderOutput = {.colorAttachmentFormats = {vkWindow->getCurrentFormat()}},
    });
}

std::vector<float> App::ReadHeightmap() {
    auto& context = etna::get_context();
    auto device = context.getDevice();
    vk::DeviceSize byteSize = static_cast<vk::DeviceSize>(heightmapSize) * heightmapSize * sizeof(float);

    vk::UniqueDeviceMemory memory;
    auto buffer = etna::unwrap_vk_result(device.createBufferUnique({
        .size = byteSize,
        .usage = vk::BufferUsageFlagBits::eTransferDst,
    }));
    auto requirements = device.getBufferMemoryRequirements(buffer.get());
    auto properties = context.getPhysicalDevice().getMemoryProperties();
    uint32_t memoryType = properties.memoryTypeCount;
    for (uint32_t i = 0; i < properties.memoryTypeCount; i++) {
        if (
            (requirements.memoryTypeBits & (1u << i)) &&
            (properties.memoryTypes[i].propertyFlags & vk::MemoryPropertyFlagBits::eHostVisible)
        ) {
            memoryType = i;
            break;
        }
    }
    if (memoryType == properties.memoryTypeCount) throw std::runtime_error("No host-visible heightmap readback memory");
    memory = etna::unwrap_vk_result(device.allocateMemoryUnique({
        .allocationSize = requirements.size,
        .memoryTypeIndex = memoryType,
    }));
    ETNA_CHECK_VK_RESULT(device.bindBufferMemory(buffer.get(), memory.get(), 0));

    StartupCommands startup{context};
    auto cmd = startup.Begin();
    etna::set_state(
        cmd,
        heightmap.get(),
        vk::PipelineStageFlagBits2::eCopy,
        vk::AccessFlagBits2::eTransferRead,
        vk::ImageLayout::eTransferSrcOptimal,
        vk::ImageAspectFlagBits::eColor
    );

    etna::flush_barriers(cmd);
    cmd.copyImageToBuffer(heightmap.get(),
    vk::ImageLayout::eTransferSrcOptimal,
    buffer.get(),
    {
        vk::BufferImageCopy{
            .imageSubresource = {.aspectMask = vk::ImageAspectFlagBits::eColor, .layerCount = 1},
            .imageExtent = heightmap.getExtent(),
        },
    });

    vk::BufferMemoryBarrier2 barrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eHost,
        .dstAccessMask = vk::AccessFlagBits2::eHostRead,
        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
        .buffer = buffer.get(),
        .size = vk::WholeSize,
    };

    cmd.pipelineBarrier2({.bufferMemoryBarrierCount = 1, .pBufferMemoryBarriers = &barrier});
    etna::set_state(
        cmd, heightmap.get(),
        vk::PipelineStageFlagBits2::eTessellationControlShader
        | vk::PipelineStageFlagBits2::eTessellationEvaluationShader
        | vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderSampledRead, vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageAspectFlagBits::eColor
    );
    etna::flush_barriers(cmd);
    startup.SubmitAndWait();

    auto mapped = etna::unwrap_vk_result(device.mapMemory(memory.get(), 0, vk::WholeSize));
    ETNA_CHECK_VK_RESULT(device.invalidateMappedMemoryRanges({vk::MappedMemoryRange{.memory = memory.get(), .size = vk::WholeSize}}));
    auto values = std::vector<float>(static_cast<std::size_t>(heightmapSize) * heightmapSize);
    std::memcpy(values.data(), mapped, static_cast<std::size_t>(byteSize));
    device.unmapMemory(memory.get());
    return values;
}

void App::DrawGui() {
    if (ImGui::Begin("Terrain settings", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        constexpr auto flags = ImGuiSliderFlags_AlwaysClamp;
        ImGui::SliderFloat("Height scale", &heightScale, 0.0f, 360.0f, "%.0f", flags);
        ImGui::SliderFloat("Texture tile size", &textureTileSize, 2.0f, 64.0f, "%.1f", flags);
        ImGui::SliderInt("Max tessellation", &tessellationLimit, 2, maxTessellationLevel, "%d", flags);
        ImGui::SliderFloat("LOD distance scale", &lodDistanceScale, 256.0f, 16000.0f, "%.0f", flags);
        ImGui::Checkbox("Wireframe (F)", &wireframe);
        ImGui::Checkbox("Show LOD (C)", &showLod);
    }
    ImGui::End();

    ImGui::SetNextWindowPos(ImVec2(445, 60), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Rock instancing###TerrainRockSettings", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::SliderFloat("Density", &rockSettings.density, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("Draw distance", &rockSettings.drawDistance, 20.0f, 600.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::DragFloatRange2("Size range", &rockSettings.minSize, &rockSettings.maxSize, 0.05f, 0.2f, 8.0f,
                              "%.2f", nullptr, ImGuiSliderFlags_AlwaysClamp);
        rockSettings.maxSize = std::max(rockSettings.minSize, rockSettings.maxSize);
        ImGui::Text("Boulder 01: %u", rocks[0].GetInstanceCount());
        ImGui::Text("Rock 09: %u", rocks[1].GetInstanceCount());
        ImGui::Text("Rock draw calls per pass: %u", (rocks[0].GetInstanceCount() > 0 ? 1u : 0u)
                                         + (rocks[1].GetInstanceCount() > 0 ? 1u : 0u));
        ImGui::Text("%.1f FPS", ImGui::GetIO().Framerate);
        ImGui::TextUnformatted("WASD / Q / E: move; RMB: mouse look; Shift: speed");
    }
    ImGui::End();

    ImGui::SetNextWindowPos(ImVec2(445, 275), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Deferred lighting", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        decals.DrawGui();
        ImGui::SliderFloat("Sun intensity", &lighting.sunColorIntensity.w, 0.0f, 2.0f, "%.2fx");
    }
    ImGui::End();
}

void App::CreateGBuffer() {
    auto& context = etna::get_context();
    auto format = wideGBuffer ? vk::Format::eR32G32B32A32Sfloat : vk::Format::eR8G8B8A8Unorm;
    auto createImage = [&](const char* name, vk::ImageUsageFlagBits copyUsage) {
        return context.createImage({
            .extent = vk::Extent3D{resolution.x, resolution.y, 1},
            .name = name,
            .format = format,
            .imageUsage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled | copyUsage,
        });
    };
    constexpr auto src = vk::ImageUsageFlagBits::eTransferSrc;
    constexpr auto dst = vk::ImageUsageFlagBits::eTransferDst;
    gbuffer = {createImage("G-buffer albedo and roughness", src), createImage("G-buffer normal and material", src)};
    decalBuffer = {createImage("Decal albedo and roughness", dst), createImage("Decal normal and material", dst)};
    CreatePipelines();
}

void App::RecreateSwapchain() {
    auto& context = etna::get_context();
    ETNA_CHECK_VK_RESULT(context.getDevice().waitIdle());

    auto requested = osWindow->getResolution();
    if (requested.x == 0 || requested.y == 0) return;

    const auto oldFormat = guiRenderer ? vkWindow->getCurrentFormat() : vk::Format::eUndefined;
    auto [w, h] = vkWindow->recreateSwapchain(etna::Window::DesiredProperties{
        .resolution = {requested.x, requested.y},
        .vsync = !benchmark,
        .autoGamma = false,
    });
    resolution = {w, h};
    presentSemaphores.clear();

    depth = context.createImage({
        .extent = vk::Extent3D{w, h, 1},
        .name = "scene depth",
        .format = depthFormat,
        .imageUsage = vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eSampled,
    });
    CreateGBuffer();
    if (oldFormat != vkWindow->getCurrentFormat()) {
        guiRenderer.reset();
        guiRenderer = std::make_unique<ImGuiRenderer>(vkWindow->getCurrentFormat());
        ImGuiRenderer::enableImGuiForWindow(osWindow->native());
    }
}

void App::Update(float dt) {
    if (!benchmark) {
        auto& keyboard = osWindow->keyboard;
        auto& mouse = osWindow->mouse;

        const auto& io = ImGui::GetIO();
        if (mouse[MouseButton::mbRight] == ButtonState::Rising && (osWindow->captureMouse || !io.WantCaptureMouse))
            osWindow->captureMouse = !osWindow->captureMouse;

        if (osWindow->captureMouse) {
            camera.rotate(mouse.capturedPosDelta.y * 0.12f, mouse.capturedPosDelta.x * 0.12f);
        }

        if (!io.WantCaptureKeyboard) {
            if (keyboard[KeyboardKey::kEscape] == ButtonState::Rising) osWindow->askToClose();
            if (keyboard[KeyboardKey::kF] == ButtonState::Rising) wireframe = !wireframe;
            if (keyboard[KeyboardKey::kC] == ButtonState::Rising) showLod = !showLod;

            glm::vec3 direction{0};
            if (is_held_down(keyboard[KeyboardKey::kW])) direction += camera.forward();
            if (is_held_down(keyboard[KeyboardKey::kS])) direction -= camera.forward();
            if (is_held_down(keyboard[KeyboardKey::kD])) direction += camera.right();
            if (is_held_down(keyboard[KeyboardKey::kA])) direction -= camera.right();
            if (is_held_down(keyboard[KeyboardKey::kE])) direction.y += 1.0f;
            if (is_held_down(keyboard[KeyboardKey::kQ])) direction.y -= 1.0f;

            const float speed = is_held_down(keyboard[KeyboardKey::kLeftShift]) ? 240.0f : 60.0f;
            if (glm::length(direction) > 0.0f) camera.move(glm::normalize(direction) * speed * dt);
        }
    }

    pushConstants = {
        .viewProjection = camera.projTm(static_cast<float>(resolution.x) / resolution.y) * camera.viewTm(),
        .cameraPosition = glm::vec4(camera.position, 1.0f),
        .gridWidth = chunkCount,
        .chunkSize = chunkSize,
        .terrainSize = terrainSize,
        .heightScale = heightScale,
        .textureTileSize = textureTileSize,
        .tessellationLimit = static_cast<float>(tessellationLimit),
        .lodDistanceScale = lodDistanceScale,
        .showLod = static_cast<uint32_t>(showLod),
    };
}

void App::Run() {
    auto previous = std::chrono::steady_clock::now();

    while (!osWindow->isBeingClosed()) {
        windowing.poll();

        auto now = std::chrono::steady_clock::now();
        auto dt = std::min(std::chrono::duration<float>(now - previous).count(), 0.1f);
        previous = now;

        auto windowResolution = osWindow->getResolution();
        if (windowResolution.x == 0 || windowResolution.y == 0) continue;
        if (!guiRenderer || windowResolution != resolution) RecreateSwapchain();

        guiRenderer->nextFrame();
        ImGui::NewFrame();
        if (!benchmark) DrawGui();
        Update(dt);
        ImGui::Render();
        DrawFrame();
    }

    ETNA_CHECK_VK_RESULT(etna::get_context().getDevice().waitIdle());
}

void App::DrawScene(vk::CommandBuffer cmd, bool depthOnly) {
    auto programInfo = etna::get_shader_program(depthOnly ? "terrain depth" : "terrain");
    constexpr auto readOnly = vk::ImageLayout::eShaderReadOnlyOptimal;
    std::vector bindings{etna::Binding{0, heightmap.genBinding(sampler.get(), readOnly)}};
    if (!depthOnly) {
        bindings.emplace_back(1, materialTextures.genBinding(materialSampler.get(), readOnly,
                              {.type = vk::ImageViewType::e2DArray}));
    }
    auto descriptorSet = etna::create_descriptor_set(
        programInfo.getDescriptorLayoutId(0), cmd, std::move(bindings), BarrierBehavior::eSuppressBarriers
    );

    const auto& terrainPipeline = depthOnly
        ? (wireframe ? wireframeDepthPipeline : depthPipeline)
        : (wireframe ? wireframePipeline : pipeline);
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, terrainPipeline.getVkPipeline());
    cmd.bindDescriptorSets(
        vk::PipelineBindPoint::eGraphics,
        terrainPipeline.getVkPipelineLayout(),
        0,
        { descriptorSet.getVkSet() },
        {}
    );
    cmd.bindIndexBuffer(indices.get(), 0, vk::IndexType::eUint32);
    auto stages = vk::ShaderStageFlagBits::eTessellationControl | vk::ShaderStageFlagBits::eTessellationEvaluation;
    if (!depthOnly) stages |= vk::ShaderStageFlagBits::eFragment;

    cmd.pushConstants(terrainPipeline.getVkPipelineLayout(), stages, 0, sizeof(pushConstants), &pushConstants);
    cmd.drawIndexed(4, chunkCount * chunkCount, 0, 0, 0);
    for (auto& rock : rocks) rock.Draw(cmd, pushConstants.viewProjection, camera.position, depthOnly);
}

void App::DrawGeometry(vk::CommandBuffer cmd) {
    const vk::Rect2D rect{{0, 0}, {resolution.x, resolution.y}};

    TransitionImages(cmd, {ImageBarrier(depth, discarded, depthWrite)});
    {
        etna::RenderTargetState renderTargets(
            cmd, rect, {}, {.image = depth.get(), .view = depth.getView({})}, BarrierBehavior::eSuppressBarriers
        );
        DrawScene(cmd, true);
    }
    if (timestamps) cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, timestamps.get(), 1);

    TransitionImages(cmd, {
        ImageBarrier(depth, depthWrite, depthLoad),
        ImageBarrier(gbuffer.albedoRoughness, discarded, colorWrite),
        ImageBarrier(gbuffer.normalMaterial, discarded, colorWrite),
    });
    etna::RenderTargetState renderTargets(
        cmd, rect,
        {
            {.image = gbuffer.albedoRoughness.get(), .view = gbuffer.albedoRoughness.getView({})},
            {.image = gbuffer.normalMaterial.get(), .view = gbuffer.normalMaterial.getView({})},
        },
        {.image = depth.get(), .view = depth.getView({}), .loadOp = vk::AttachmentLoadOp::eLoad},
        BarrierBehavior::eSuppressBarriers
    );
    DrawScene(cmd, false);
}

void App::DrawLighting(vk::CommandBuffer cmd, vk::Image backbuffer, vk::ImageView backbufferView) {
    const vk::Rect2D rect{{0, 0}, {resolution.x, resolution.y}};
    const bool renderDecals = decals.IsEnabled();
    const auto geometryRead = renderDecals ? copySource : sampled;
    TransitionImages(cmd, {
        ImageBarrier(depth, depthLoad, sampled),
        ImageBarrier(gbuffer.albedoRoughness, colorWrite, geometryRead),
        ImageBarrier(gbuffer.normalMaterial, colorWrite, geometryRead),
    });

    const GBuffer* surface = &gbuffer;
    if (renderDecals) {
        TransitionImages(cmd, {
            ImageBarrier(decalBuffer.albedoRoughness, discarded, copyDestination),
            ImageBarrier(decalBuffer.normalMaterial, discarded, copyDestination),
        });
        const vk::ImageSubresourceLayers layer{vk::ImageAspectFlagBits::eColor, 0, 0, 1};
        const vk::ImageCopy region{.srcSubresource = layer, .dstSubresource = layer, .extent = {resolution.x, resolution.y, 1}};
        cmd.copyImage(
            gbuffer.albedoRoughness.get(), copySource.layout, decalBuffer.albedoRoughness.get(), copyDestination.layout, {region}
        );
        cmd.copyImage(
            gbuffer.normalMaterial.get(), copySource.layout, decalBuffer.normalMaterial.get(), copyDestination.layout, {region}
        );
        TransitionImages(cmd, {
            ImageBarrier(gbuffer.albedoRoughness, copySource, sampled),
            ImageBarrier(gbuffer.normalMaterial, copySource, sampled),
            ImageBarrier(decalBuffer.albedoRoughness, copyDestination, colorLoad),
            ImageBarrier(decalBuffer.normalMaterial, copyDestination, colorLoad),
        });
        {
            auto renderTargets = etna::RenderTargetState(
                cmd,
                rect,
                {
                    {
                        .image = decalBuffer.albedoRoughness.get(),
                        .view = decalBuffer.albedoRoughness.getView({}),
                        .loadOp = vk::AttachmentLoadOp::eLoad,
                    },
                    {
                        .image = decalBuffer.normalMaterial.get(),
                        .view = decalBuffer.normalMaterial.getView({}),
                        .loadOp = vk::AttachmentLoadOp::eLoad,
                    },
                },
                {},
                BarrierBehavior::eSuppressBarriers
            );
            decals.Draw(
                cmd,
                lighting.inverseViewProjection,
                gbuffer.albedoRoughness,
                gbuffer.normalMaterial,
                depth,
                gbufferSampler
            );
        }
        TransitionImages(cmd, {
            ImageBarrier(decalBuffer.albedoRoughness, decalWrites, sampled),
            ImageBarrier(decalBuffer.normalMaterial, decalWrites, sampled),
        });
        surface = &decalBuffer;
    }

    auto programInfo = etna::get_shader_program("deferred lighting");
    auto descriptorSet = etna::create_descriptor_set(
        programInfo.getDescriptorLayoutId(0),
        cmd,
        {
            etna::Binding{0, surface->albedoRoughness.genBinding(gbufferSampler.get(), vk::ImageLayout::eShaderReadOnlyOptimal)},
            etna::Binding{1, surface->normalMaterial.genBinding(gbufferSampler.get(), vk::ImageLayout::eShaderReadOnlyOptimal)},
            etna::Binding{2, depth.genBinding(gbufferSampler.get(), vk::ImageLayout::eShaderReadOnlyOptimal)},
            etna::Binding{3, lightingBuffer.genBinding()},
        },
        BarrierBehavior::eSuppressBarriers
    );
    etna::RenderTargetState renderTargets(
        cmd,
        rect, {{
            .image = backbuffer,
            .view = backbufferView,
            .loadOp = vk::AttachmentLoadOp::eDontCare,
        }},
        {}
    );
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, lightingPipeline.getVkPipeline());
    cmd.bindDescriptorSets(
        vk::PipelineBindPoint::eGraphics,
        lightingPipeline.getVkPipelineLayout(),
        0,
        {descriptorSet.getVkSet()},
        {}
    );
    cmd.draw(3, 1, 0, 0);
}

bool App::ReadBenchmark() {
    if (!queriesPending) return false;
    queriesPending = false;

    std::array<uint64_t, 4> ticks{};
    const auto device = etna::get_context().getDevice();
    ETNA_CHECK_VK_RESULT(device.getQueryPoolResults(
        timestamps.get(), 0, static_cast<uint32_t>(ticks.size()),
        sizeof(ticks), ticks.data(), sizeof(ticks[0]), vk::QueryResultFlagBits::e64
    ));
    if (++benchmarkFrames <= benchmarkWarmup) return false;

    const uint64_t timestampMask = UINT64_MAX >> (64 - timestampBits);
    gbufferTime += ((ticks[2] - ticks[1]) & timestampMask) * timestampToMs;
    frameTime += ((ticks[3] - ticks[0]) & timestampMask) * timestampToMs;
    if (benchmarkFrames < benchmarkWarmup + benchmarkSamples) return false;

    spdlog::info(
        "{} G-buffer ({} B/pixel with depth): fill {:.3f} ms, deferred passes {:.3f} ms ({} frames)",
        wideGBuffer ? "Wide" : "Compact", wideGBuffer ? 36 : 12,
        gbufferTime / benchmarkSamples, frameTime / benchmarkSamples, benchmarkSamples
    );
    if (!wideGBuffer) return true;

    wideGBuffer = false;
    benchmarkFrames = 0;
    gbufferTime = 0.0;
    frameTime = 0.0;
    CreateGBuffer();
    return false;
}

void App::DrawFrame() {
    auto currentCmdBuf = commandManager->acquireNext();
    if (ReadBenchmark()) {
        osWindow->askToClose();
        return;
    }
    etna::begin_frame();
    auto nextSwapchainImage = vkWindow->acquireNext();

    if (nextSwapchainImage) {
        auto [backbuffer, backbufferView, backbufferAvailableSem] = *nextSwapchainImage;

        ETNA_CHECK_VK_RESULT(currentCmdBuf.begin(vk::CommandBufferBeginInfo{}));
        {
            const std::array bounds{rocks[0].GetBounds(), rocks[1].GetBounds()};
            const auto visible = scatter->Generate(camera.position, pushConstants.viewProjection, rockSettings, bounds, heightScale);
            for (std::size_t model = 0; model < rocks.size(); ++model) rocks[model].UploadInstances(currentCmdBuf, visible[model]);
            decals.UpdateProjectors(currentCmdBuf, *scatter, heightScale);
            lighting.inverseViewProjection = glm::inverse(pushConstants.viewProjection);
            lighting.cameraPosition = pushConstants.cameraPosition;
            etna::set_state(
                currentCmdBuf, lightingBuffer.get(), vk::PipelineStageFlagBits2::eAllTransfer, vk::AccessFlagBits2::eTransferWrite
            );
            etna::flush_barriers(currentCmdBuf);
            currentCmdBuf.updateBuffer<Lighting>(lightingBuffer.get(), 0, {lighting});
            etna::set_state(
                currentCmdBuf, lightingBuffer.get(), vk::PipelineStageFlagBits2::eFragmentShader,
                vk::AccessFlagBits2::eUniformRead
            );
            etna::flush_barriers(currentCmdBuf);

            if (timestamps) {
                currentCmdBuf.resetQueryPool(timestamps.get(), 0, 4);
                currentCmdBuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, timestamps.get(), 0);
            }
            DrawGeometry(currentCmdBuf);
            if (timestamps) currentCmdBuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, timestamps.get(), 2);
            DrawLighting(currentCmdBuf, backbuffer, backbufferView);
            if (timestamps) {
                currentCmdBuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, timestamps.get(), 3);
                queriesPending = true;
            }

            etna::set_state(
                currentCmdBuf, backbuffer, vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite,
                vk::ImageLayout::eColorAttachmentOptimal, vk::ImageAspectFlagBits::eColor
            );
            etna::flush_barriers(currentCmdBuf);
            guiRenderer->render(
                currentCmdBuf, {{0, 0}, {resolution.x, resolution.y}}, backbuffer, backbufferView, ImGui::GetDrawData()
            );

            etna::set_state(
                currentCmdBuf, backbuffer,
                vk::PipelineStageFlagBits2::eColorAttachmentOutput, {},
                vk::ImageLayout::ePresentSrcKHR, vk::ImageAspectFlagBits::eColor
            );
            etna::flush_barriers(currentCmdBuf);
        }
        ETNA_CHECK_VK_RESULT(currentCmdBuf.end());

        auto renderingDone = commandManager->submit(
            std::move(currentCmdBuf), std::move(backbufferAvailableSem)
        );
        if (!Present(renderingDone, backbufferView)) nextSwapchainImage = std::nullopt;
    }

    etna::end_frame();

    if (!nextSwapchainImage) RecreateSwapchain();
}

bool App::Present(vk::Semaphore renderingDone, vk::ImageView backbufferView) {
    auto& context = etna::get_context();
    auto& presentReady = presentSemaphores[backbufferView];
    if (!presentReady) presentReady = etna::unwrap_vk_result(context.getDevice().createSemaphoreUnique({}));

    const vk::SemaphoreSubmitInfo wait{
        .semaphore = renderingDone,
        .stageMask = vk::PipelineStageFlagBits2::eAllCommands,
    };
    const vk::SemaphoreSubmitInfo signal{
        .semaphore = presentReady.get(),
        .stageMask = vk::PipelineStageFlagBits2::eAllCommands,
    };
    const vk::SubmitInfo2 submitInfo{
        .waitSemaphoreInfoCount = 1,
        .pWaitSemaphoreInfos = &wait,
        .signalSemaphoreInfoCount = 1,
        .pSignalSemaphoreInfos = &signal,
    };
    ETNA_CHECK_VK_RESULT(context.getQueue().submit2({submitInfo}, {}));

    return vkWindow->present(presentReady.get(), backbufferView);
}
