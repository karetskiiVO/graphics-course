#pragma once

#include <map>

#include <etna/Buffer.hpp>
#include <etna/GraphicsPipeline.hpp>
#include <etna/Image.hpp>
#include <etna/PerFrameCmdMgr.hpp>
#include <etna/Sampler.hpp>
#include <etna/Window.hpp>

#include "scene/Camera.hpp"
#include "wsi/OsWindowingManager.hpp"
#include "gui/ImGuiRenderer.hpp"
#include "RockModel.hpp"


class App {
public:
    App();
    ~App();

    void Run();

private:
    void GenerateHeightmap();
    void LoadMaterialTextures();
    std::vector<float> ReadHeightmap();
    void CreatePipelines();
    void RecreateSwapchain();
    void Update(float dt);
    void DrawGui();
    void DrawFrame();
    void DrawTerrain(vk::CommandBuffer cmd, vk::Image backbuffer, vk::ImageView backbufferView);
    bool Present(vk::Semaphore renderingDone, vk::ImageView backbufferView);

private:
    static constexpr uint32_t heightmapSize = 4096;
    static constexpr uint32_t chunkCount = 32;
    static constexpr float chunkSize = 32.0f;
    static constexpr float terrainSize = chunkCount * chunkSize;

    OsWindowingManager windowing;
    std::unique_ptr<OsWindow> osWindow;

    glm::uvec2 resolution;
    bool useVsync;
    bool wireframe = false;
    bool showLod = false;
    float heightScale = 180.0f;
    float textureTileSize = 16.0f;
    int maxTessellationLevel = 64;
    int tessellationLimit = 64;
    float lodDistanceScale = 8000.0f;
    Camera camera;
    RockSettings rockSettings;
    std::unique_ptr<RockScatter> scatter;
    std::array<RockModel, 2> rocks;

    std::unique_ptr<etna::Window> vkWindow;
    std::unique_ptr<etna::PerFrameCmdMgr> commandManager;
    std::map<vk::ImageView, vk::UniqueSemaphore> presentSemaphores;
    std::unique_ptr<ImGuiRenderer> guiRenderer;

    etna::Sampler sampler;
    etna::Image heightmap;
    etna::Image materialTextures;
    etna::Sampler materialSampler;
    etna::Image depth;
    etna::Buffer indices;
    etna::GraphicsPipeline pipeline;
    etna::GraphicsPipeline wireframePipeline;

    struct PushConstants {
        glm::mat4 viewProjection;
        glm::vec4 cameraPosition;
        uint32_t gridWidth;
        float chunkSize;
        float terrainSize;
        float heightScale;
        float textureTileSize;
        float tessellationLimit;
        float lodDistanceScale;
        uint32_t showLod;
    };

    PushConstants pushConstants{};
};
