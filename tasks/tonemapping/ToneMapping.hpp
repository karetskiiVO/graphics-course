#pragma once

#include <array>

#include <etna/Buffer.hpp>
#include <etna/ComputePipeline.hpp>
#include <etna/GraphicsPipeline.hpp>
#include <etna/Image.hpp>
#include <etna/Sampler.hpp>

class ToneMapping {
public:
    static constexpr vk::Format hdrFormat = vk::Format::eB10G11R11UfloatPack32;

    void Load(const etna::Sampler& hdrSampler);
    void CreatePipeline(vk::Format backbufferFormat);
    void ReadTimings();
    void DrawGui();
    void Draw(
        vk::CommandBuffer cmd, const etna::Image& hdr, vk::Image backbuffer, vk::ImageView backbufferView, float dt
    );

private:
    void LoadColorLut();
    void Analyze(vk::CommandBuffer cmd, const etna::Image& hdr, float dt);

    struct Timings {
        double rangeMs = 0.0;
        double histogramMs = 0.0;
        uint32_t samples = 0;
    };

    int toneMode = 1;
    bool useShared = true;
    bool colorCorrection = false;
    bool srgbBackbuffer = false;
    bool resetExposure = true;
    vk::Sampler hdrSampler;
    etna::Sampler lutSampler;
    etna::Image colorLut;
    etna::Buffer bounds, histogram, toneCurve;
    etna::ComputePipeline rangePipeline, histogramPipeline, curvePipeline;
    etna::GraphicsPipeline composite;
    vk::UniqueQueryPool timestamps;
    uint64_t timestampMask = 0;
    double timestampToMs = 0.0;
    int pendingTiming = -1;
    std::array<Timings, 2> timings;
};
