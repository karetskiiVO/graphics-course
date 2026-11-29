#include "App.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <stdexcept>

#include <imgui.h>
#include <stb_image.h>

#include <etna/Etna.hpp>
#include <etna/GlobalContext.hpp>
#include <etna/OneShotCmdMgr.hpp>
#include <etna/PipelineManager.hpp>
#include <etna/RenderTargetStates.hpp>


App::App()
    : resolution{1280, 720}
    , useVsync{true}
{
    {
        auto glfwInstExts = windowing.getRequiredVulkanInstanceExtensions();
        std::vector<const char*> instanceExtensions{glfwInstExts.begin(), glfwInstExts.end()};
        std::vector<const char*> deviceExtensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};

        etna::initialize(etna::InitParams{
            .applicationName = "Instancing",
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
    etna::create_program("terrain", {
        TERRAIN_SHADERS_ROOT "terrain.vert.spv",
        TERRAIN_SHADERS_ROOT "terrain.tesc.spv",
        TERRAIN_SHADERS_ROOT "terrain.tese.spv",
        TERRAIN_SHADERS_ROOT "terrain.frag.spv",
    });
    etna::create_program("instanced rocks", {
        INSTANCING_SHADERS_ROOT "rocks.vert.spv",
        INSTANCING_SHADERS_ROOT "rocks.frag.spv",
    });

    sampler = etna::Sampler({
        .filter = vk::Filter::eLinear,
        .addressMode = vk::SamplerAddressMode::eClampToEdge,
        .name = "heightmap sampler",
        .maxLod = 0.0f,
    });

    GenerateHeightmap();
    LoadMaterialTextures();
    scatter = std::make_unique<RockScatter>(ReadHeightmap(), heightmapSize, terrainSize);
    rocks[0].Load(GRAPHICS_COURSE_RESOURCES_ROOT "/rocks/boulder_01/boulder_01_1k.gltf");
    rocks[1].Load(GRAPHICS_COURSE_RESOURCES_ROOT "/rocks/rock_09/rock_09_1k.gltf");
    RecreateSwapchain();

    camera.zNear = 0.5f;
    camera.zFar = 4000.0f;
    camera.lookAt(
        {640, heightScale * scatter->SampleHeight({640, 800}) + 8.0f, 800},
        {600, heightScale * scatter->SampleHeight({600, 720}) + 2.0f, 720}, {0, 1, 0}
    );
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

    auto oneShot = context.createOneShotCmdMgr();
    const std::array<uint32_t, 4> corners{0, 1, 2, 3};

    auto heightmapPipeline = context.getPipelineManager().createComputePipeline("terrain heightmap", {});
    auto cmd = oneShot->start();
    ETNA_CHECK_VK_RESULT(cmd.begin(vk::CommandBufferBeginInfo{}));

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
    ETNA_CHECK_VK_RESULT(cmd.end());
    oneShot->submitAndWait(std::move(cmd));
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

    auto oneShot = context.createOneShotCmdMgr();
    auto cmd = oneShot->start();
    ETNA_CHECK_VK_RESULT(cmd.begin(vk::CommandBufferBeginInfo{}));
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
    ETNA_CHECK_VK_RESULT(cmd.end());
    oneShot->submitAndWait(std::move(cmd));
}

void App::CreatePipelines() {
    auto& pipelineManager = etna::get_context().getPipelineManager();
    etna::GraphicsPipeline::CreateInfo pipelineInfo{
        .inputAssemblyConfig = {.topology = vk::PrimitiveTopology::ePatchList},
        .tessellationConfig = {.patchControlPoints = 4},
        .fragmentShaderOutput = {
            .colorAttachmentFormats = {vkWindow->getCurrentFormat()},
            .depthAttachmentFormat = vk::Format::eD32Sfloat,
        },
    };
    pipeline = pipelineManager.createGraphicsPipeline("terrain", pipelineInfo);
    pipelineInfo.rasterizationConfig.polygonMode = vk::PolygonMode::eLine;
    wireframePipeline = pipelineManager.createGraphicsPipeline("terrain", pipelineInfo);
    for (auto& rock : rocks) rock.CreatePipeline(vkWindow->getCurrentFormat());
}

std::vector<float> App::ReadHeightmap() {
    auto& context = etna::get_context();
    const auto device = context.getDevice();
    const vk::DeviceSize byteSize = static_cast<vk::DeviceSize>(heightmapSize) * heightmapSize * sizeof(float);
    vk::UniqueDeviceMemory memory;
    auto buffer = etna::unwrap_vk_result(device.createBufferUnique({
        .size = byteSize,
        .usage = vk::BufferUsageFlagBits::eTransferDst,
    }));
    const auto requirements = device.getBufferMemoryRequirements(buffer.get());
    const auto properties = context.getPhysicalDevice().getMemoryProperties();
    uint32_t memoryType = properties.memoryTypeCount;
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        if ((requirements.memoryTypeBits & (1u << i)) &&
            (properties.memoryTypes[i].propertyFlags & vk::MemoryPropertyFlagBits::eHostVisible)) {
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

    auto oneShot = context.createOneShotCmdMgr();
    auto cmd = oneShot->start();
    ETNA_CHECK_VK_RESULT(cmd.begin(vk::CommandBufferBeginInfo{}));
    etna::set_state(cmd, heightmap.get(), vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferRead,
                    vk::ImageLayout::eTransferSrcOptimal, vk::ImageAspectFlagBits::eColor);
    etna::flush_barriers(cmd);
    cmd.copyImageToBuffer(heightmap.get(), vk::ImageLayout::eTransferSrcOptimal, buffer.get(), {
        vk::BufferImageCopy{
            .imageSubresource = {.aspectMask = vk::ImageAspectFlagBits::eColor, .layerCount = 1},
            .imageExtent = heightmap.getExtent(),
        },
    });
    const vk::BufferMemoryBarrier2 barrier{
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
        vk::PipelineStageFlagBits2::eTessellationControlShader |
            vk::PipelineStageFlagBits2::eTessellationEvaluationShader | vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderSampledRead, vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageAspectFlagBits::eColor
    );
    etna::flush_barriers(cmd);
    ETNA_CHECK_VK_RESULT(cmd.end());
    oneShot->submitAndWait(std::move(cmd));

    auto* mapped = etna::unwrap_vk_result(device.mapMemory(memory.get(), 0, vk::WholeSize));
    ETNA_CHECK_VK_RESULT(device.invalidateMappedMemoryRanges({vk::MappedMemoryRange{.memory = memory.get(), .size = vk::WholeSize}}));
    std::vector<float> values(static_cast<std::size_t>(heightmapSize) * heightmapSize);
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
        ImGui::Text("Rock draw calls: %u", (rocks[0].GetInstanceCount() > 0 ? 1u : 0u)
                                         + (rocks[1].GetInstanceCount() > 0 ? 1u : 0u));
        ImGui::Text("%.1f FPS", ImGui::GetIO().Framerate);
        ImGui::TextUnformatted("WASD / Q / E: move; RMB: mouse look; Shift: speed");
    }
    ImGui::End();
}

void App::RecreateSwapchain() {
    auto& context = etna::get_context();
    ETNA_CHECK_VK_RESULT(context.getDevice().waitIdle());

    auto requested = osWindow->getResolution();
    if (requested.x == 0 || requested.y == 0) return;

    const auto oldFormat = guiRenderer ? vkWindow->getCurrentFormat() : vk::Format::eUndefined;
    auto [w, h] = vkWindow->recreateSwapchain(etna::Window::DesiredProperties{
        .resolution = {requested.x, requested.y},
        .vsync = useVsync,
        .autoGamma = false,
    });
    resolution = {w, h};
    presentSemaphores.clear();

    depth = context.createImage({
        .extent = vk::Extent3D{w, h, 1},
        .name = "terrain depth",
        .format = vk::Format::eD32Sfloat,
        .imageUsage = vk::ImageUsageFlagBits::eDepthStencilAttachment,
    });
    CreatePipelines();
    if (oldFormat != vkWindow->getCurrentFormat()) {
        guiRenderer.reset();
        guiRenderer = std::make_unique<ImGuiRenderer>(vkWindow->getCurrentFormat());
        ImGuiRenderer::enableImGuiForWindow(osWindow->native());
    }
}

void App::Update(float dt) {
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
        const float dt = std::min(std::chrono::duration<float>(now - previous).count(), 0.1f);
        previous = now;

        auto windowResolution = osWindow->getResolution();
        if (windowResolution.x == 0 || windowResolution.y == 0) continue;
        if (!guiRenderer || windowResolution != resolution) RecreateSwapchain();

        guiRenderer->nextFrame();
        ImGui::NewFrame();
        DrawGui();
        Update(dt);
        ImGui::Render();
        DrawFrame();
    }

    ETNA_CHECK_VK_RESULT(etna::get_context().getDevice().waitIdle());
}

void App::DrawTerrain(vk::CommandBuffer cmd, vk::Image backbuffer, vk::ImageView backbufferView) {
    auto programInfo = etna::get_shader_program("terrain");
    const auto descriptorSet = etna::create_descriptor_set(
        programInfo.getDescriptorLayoutId(0), cmd,
        {
            etna::Binding{0, heightmap.genBinding(sampler.get(), vk::ImageLayout::eShaderReadOnlyOptimal)},
            etna::Binding{1, materialTextures.genBinding(materialSampler.get(), vk::ImageLayout::eShaderReadOnlyOptimal,
                                                         {.type = vk::ImageViewType::e2DArray})},
        }
    );
    etna::set_state(cmd, indices.get(), vk::PipelineStageFlagBits2::eIndexInput, vk::AccessFlagBits2::eIndexRead);
    etna::flush_barriers(cmd);

    etna::RenderTargetState renderTargets(
        cmd,
        {{0, 0}, {resolution.x, resolution.y}},
        {{
            .image = backbuffer,
            .view = backbufferView,
            .clearColorValue = std::array<float, 4>{0.72f, 0.83f, 0.93f, 1.0f},
        }},
        {.image = depth.get(), .view = depth.getView({})}
    );

    const auto& terrainPipeline = wireframe ? wireframePipeline : pipeline;
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, terrainPipeline.getVkPipeline());
    cmd.bindDescriptorSets(
        vk::PipelineBindPoint::eGraphics, terrainPipeline.getVkPipelineLayout(),
        0, {descriptorSet.getVkSet()}, {}
    );
    cmd.bindIndexBuffer(indices.get(), 0, vk::IndexType::eUint32);

    cmd.pushConstants(
        terrainPipeline.getVkPipelineLayout(),
        vk::ShaderStageFlagBits::eTessellationControl
        | vk::ShaderStageFlagBits::eTessellationEvaluation
        | vk::ShaderStageFlagBits::eFragment,
        0, sizeof(pushConstants), &pushConstants
    );
    cmd.drawIndexed(4, chunkCount * chunkCount, 0, 0, 0);
    for (auto& rock : rocks) rock.Draw(cmd, pushConstants.viewProjection, camera.position);
}

void App::DrawFrame() {
    auto currentCmdBuf = commandManager->acquireNext();
    etna::begin_frame();
    auto nextSwapchainImage = vkWindow->acquireNext();

    if (nextSwapchainImage) {
        auto [backbuffer, backbufferView, backbufferAvailableSem] = *nextSwapchainImage;

        ETNA_CHECK_VK_RESULT(currentCmdBuf.begin(vk::CommandBufferBeginInfo{}));
        {
            const std::array bounds{rocks[0].GetBounds(), rocks[1].GetBounds()};
            const auto visible = scatter->Generate(camera.position, pushConstants.viewProjection, rockSettings, bounds, heightScale);
            for (std::size_t model = 0; model < rocks.size(); ++model) rocks[model].UploadInstances(currentCmdBuf, visible[model]);
            DrawTerrain(currentCmdBuf, backbuffer, backbufferView);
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
