#pragma once

#include <map>
#include <optional>

#include <etna/Buffer.hpp>
#include <etna/GraphicsPipeline.hpp>
#include <etna/Image.hpp>
#include <etna/PerFrameCmdMgr.hpp>
#include <etna/Sampler.hpp>
#include <etna/Window.hpp>

#include "scene/Camera.hpp"
#include "wsi/OsWindowingManager.hpp"
#include "gui/ImGuiRenderer.hpp"
#include "Decals.hpp"
#include "RockModel.hpp"
#include "Skybox.hpp"
#include "ShadowMap.hpp"
#include "ShadowRocks.hpp"
#include "ToneMapping.hpp"


class App {
public:
    App();
    ~App();

    void Run();

private:
    struct PushConstants;
    void GenerateHeightmap();
    void LoadMaterialTextures();
    std::vector<float> ReadHeightmap();
    void CreatePipelines();
    void CreateGBuffer();
    void RecreateSwapchain();
    void Update(float dt);
    void DrawGui();
    void DrawFrame();
    void DrawScene(vk::CommandBuffer cmd, bool depthOnly);
    void DrawTerrain(
        vk::CommandBuffer cmd,
        bool depthOnly,
        const etna::GraphicsPipeline& terrainPipeline,
        const PushConstants& constants
    );
    void UpdateShadows(vk::CommandBuffer cmd, const std::array<RockBounds, 2>& bounds);
    void DrawGeometry(vk::CommandBuffer cmd);
    void DrawLighting(vk::CommandBuffer cmd);
    bool Present(vk::Semaphore renderingDone, vk::ImageView backbufferView);

private:
    static constexpr uint32_t heightmapSize = 4096;
    static constexpr uint32_t chunkCount = 32;
    static constexpr float chunkSize = 32.0f;
    static constexpr float terrainSize = chunkCount * chunkSize;
    static constexpr vk::Format depthFormat = vk::Format::eD32Sfloat;
    static constexpr vk::Format gbufferFormat = vk::Format::eR8G8B8A8Unorm;

    OsWindowingManager windowing;
    std::unique_ptr<OsWindow> osWindow;

    glm::uvec2 resolution;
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
    Decals decals;
    Skybox skybox;
    ShadowMap shadowMap;
    ShadowRocks shadowRocks;
    ToneMapping toneMapping;
    float frameDelta = 0.0f;
    int shadowMode = 2;
    float shadowBias = 0.035f;
    float shadowSlopeBias = 0.12f;
    struct ShadowState {
        glm::vec3 sun;
        glm::vec3 camera;
        float heightScale, lodDistanceScale;
        int tessellationLimit;
        float density, drawDistance, minSize, maxSize;
        bool operator==(const ShadowState&) const = default;
    };
    std::optional<ShadowState> renderedShadows;
    bool momentsReady = false;
    std::unique_ptr<ImGuiRenderer> guiRenderer;

    std::unique_ptr<etna::Window> vkWindow;
    std::unique_ptr<etna::PerFrameCmdMgr> commandManager;
    std::map<vk::ImageView, vk::UniqueSemaphore> presentSemaphores;

    etna::Sampler sampler;
    etna::Sampler gbufferSampler;
    etna::Image heightmap;
    etna::Image materialTextures;
    etna::Sampler materialSampler;
    etna::Image depth;
    etna::Image hdr;
    etna::Buffer indices;
    etna::Buffer lightingBuffer;
    etna::GraphicsPipeline depthPipeline;
    etna::GraphicsPipeline shadowTerrainPipeline;
    etna::GraphicsPipeline wireframeDepthPipeline;
    etna::GraphicsPipeline pipeline;
    etna::GraphicsPipeline wireframePipeline;
    etna::GraphicsPipeline lightingPipeline;

    struct GBuffer {
        etna::Image albedoRoughness;
        etna::Image normalMaterial;
    };

    GBuffer gbuffer;
    GBuffer decalBuffer;

    struct Lighting {
        glm::mat4 inverseViewProjection;
        glm::vec4 cameraPosition;
        glm::vec4 sunDirectionIntensity;
        glm::vec4 sunColor;
        glm::mat4 inverseSkyViewProjection;
        glm::mat4 lightViewProjection{1.0f};
        glm::mat4 normalToLightClip{1.0f};
        int shadowMode = 0;
        float depthBias = 0.0f;
        float slopeBias = 0.0f;
        float minimumVariance = 0.0f;
    };
    static_assert(sizeof(Lighting) == 320);

    Lighting lighting{};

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
