#include "ToneMapping.hpp"
#include "StartupCommands.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <initializer_list>

#include <imgui.h>

#include <etna/Etna.hpp>
#include <etna/GlobalContext.hpp>
#include <etna/PipelineManager.hpp>
#include <etna/RenderTargetStates.hpp>

namespace {

constexpr uint32_t binCount = 100;
constexpr uint32_t groupWidth = 16;
constexpr uint32_t lutSize = 32;
constexpr auto rangeProgram = "luminance range";
constexpr auto histogramProgram = "luminance histogram";
constexpr auto curveProgram = "tone curve";
constexpr auto compositeProgram = "HDR composite";
constexpr auto compute = vk::PipelineStageFlagBits2::eComputeShader;
constexpr auto fragment = vk::PipelineStageFlagBits2::eFragmentShader;
constexpr auto transfer = vk::PipelineStageFlagBits2::eAllTransfer;
constexpr auto storageRead = vk::AccessFlagBits2::eShaderStorageRead;
constexpr auto storageWrite = vk::AccessFlagBits2::eShaderStorageWrite;
constexpr auto readOnly = vk::ImageLayout::eShaderReadOnlyOptimal;
constexpr auto transferDst = vk::ImageLayout::eTransferDstOptimal;
constexpr auto colorAspect = vk::ImageAspectFlagBits::eColor;

template<typename Settings>
void Dispatch(
    vk::CommandBuffer cmd,
    const etna::ComputePipeline& pipeline,
    const char* program,
    std::initializer_list<etna::Binding> bindings,
    const Settings& settings,
    uint32_t groupsX,
    uint32_t groupsY
) {
    auto layout = pipeline.getVkPipelineLayout();
    auto descriptors = etna::create_descriptor_set(
        etna::get_shader_program(program).getDescriptorLayoutId(0), cmd, bindings, BarrierBehavior::eSuppressBarriers
    );
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline.getVkPipeline());
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, layout, 0, {descriptors.getVkSet()}, {});
    cmd.pushConstants(layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(settings), &settings);
    etna::flush_barriers(cmd);
    cmd.dispatch(groupsX, groupsY, 1);
}

}

void ToneMapping::Load(const etna::Sampler& sampler) {
    hdrSampler = sampler.get();
    auto& context = etna::get_context();
    auto& pipelines = context.getPipelineManager();
    etna::create_program(rangeProgram, {TONEMAPPING_SHADERS_ROOT "luminance_range.comp.spv"});
    etna::create_program(histogramProgram, {TONEMAPPING_SHADERS_ROOT "histogram.comp.spv"});
    etna::create_program(curveProgram, {TONEMAPPING_SHADERS_ROOT "tonemap_curve.comp.spv"});
    etna::create_program(compositeProgram, {
        DEFERRED_SHADERS_ROOT "fullscreen.vert.spv",
        TONEMAPPING_SHADERS_ROOT "postprocess.frag.spv",
    });
    rangePipeline = pipelines.createComputePipeline(rangeProgram, {});
    histogramPipeline = pipelines.createComputePipeline(histogramProgram, {});
    curvePipeline = pipelines.createComputePipeline(curveProgram, {});

    const auto clearedStorage = vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferDst;
    bounds = context.createBuffer({
        .size = 2 * sizeof(uint32_t), .bufferUsage = clearedStorage, .name = "luminance range",
    });
    histogram = context.createBuffer({
        .size = binCount * sizeof(uint32_t), .bufferUsage = clearedStorage, .name = "luminance histogram",
    });
    toneCurve = context.createBuffer({
        .size = (binCount + 1) * sizeof(float), .name = "luminance CDF and log exposure",
    });
    LoadColorLut();

    auto device = context.getPhysicalDevice();
    const uint32_t bits = device.getQueueFamilyProperties()[context.getQueueFamilyIdx()].timestampValidBits;
    if (bits != 0 && device.getProperties().limits.timestampComputeAndGraphics) {
        timestampMask = UINT64_MAX >> (64 - bits);
        timestampToMs = device.getProperties().limits.timestampPeriod / 1e6;
        timestamps = etna::unwrap_vk_result(context.getDevice().createQueryPoolUnique({
            .queryType = vk::QueryType::eTimestamp, .queryCount = 3,
        }));
    }
}

void ToneMapping::LoadColorLut() {
    auto& context = etna::get_context();
    constexpr auto path = GRAPHICS_COURSE_ROOT "/tasks/tonemapping/lut/grade.rgba";
    constexpr size_t bytes = lutSize * lutSize * lutSize * 4;
    std::array<char, bytes> pixels;
    std::ifstream input(path, std::ios::binary);
    ETNA_VERIFYF(
        input.read(pixels.data(), pixels.size()) && input.peek() == std::char_traits<char>::eof(),
        "Expected a {} byte RGBA color LUT at {}", bytes, path
    );

    colorLut = context.createImage({
        .extent = {lutSize, lutSize, lutSize},
        .name = "sRGB color correction LUT",
        .format = vk::Format::eR8G8B8A8Unorm,
        .imageUsage = vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled,
        .type = vk::ImageType::e3D,
    });
    lutSampler = etna::Sampler({
        .filter = vk::Filter::eLinear,
        .addressMode = vk::SamplerAddressMode::eClampToEdge,
        .name = "trilinear color LUT sampler",
        .maxLod = 0.0f,
    });
    auto upload = context.createBuffer({
        .size = bytes,
        .bufferUsage = vk::BufferUsageFlagBits::eTransferSrc,
        .memoryUsage = VMA_MEMORY_USAGE_CPU_ONLY,
        .name = "color LUT upload",
    });
    std::memcpy(upload.map(), pixels.data(), pixels.size());
    upload.unmap();

    StartupCommands startup{context};
    auto cmd = startup.Begin();
    etna::set_state(cmd, colorLut.get(), transfer, vk::AccessFlagBits2::eTransferWrite, transferDst, colorAspect);
    etna::flush_barriers(cmd);
    cmd.copyBufferToImage(upload.get(), colorLut.get(), transferDst, {vk::BufferImageCopy{
        .imageSubresource = {.aspectMask = colorAspect, .layerCount = 1},
        .imageExtent = colorLut.getExtent(),
    }});
    etna::set_state(cmd, colorLut.get(), fragment, vk::AccessFlagBits2::eShaderSampledRead, readOnly, colorAspect);
    etna::flush_barriers(cmd);
    startup.SubmitAndWait();
}

void ToneMapping::CreatePipeline(vk::Format backbufferFormat) {
    srgbBackbuffer = backbufferFormat == vk::Format::eB8G8R8A8Srgb
        || backbufferFormat == vk::Format::eR8G8B8A8Srgb;
    composite = etna::get_context().getPipelineManager().createGraphicsPipeline(compositeProgram, {
        .depthConfig = {.depthTestEnable = vk::False, .depthWriteEnable = vk::False},
        .fragmentShaderOutput = {.colorAttachmentFormats = {backbufferFormat}},
    });
}

void ToneMapping::ReadTimings() {
    if (pendingTiming < 0) return;
    std::array<uint64_t, 3> ticks{};
    const auto device = etna::get_context().getDevice();
    ETNA_CHECK_VK_RESULT(device.getQueryPoolResults(
        timestamps.get(), 0, static_cast<uint32_t>(ticks.size()),
        sizeof(ticks), ticks.data(), sizeof(ticks[0]), vk::QueryResultFlagBits::e64
    ));
    auto& stats = timings[pendingTiming];
    stats.samples = std::min(stats.samples + 1, 60u);
    const auto rangeMs = ((ticks[1] - ticks[0]) & timestampMask) * timestampToMs;
    const auto histogramMs = ((ticks[2] - ticks[1]) & timestampMask) * timestampToMs;
    stats.rangeMs += (rangeMs - stats.rangeMs) / stats.samples;
    stats.histogramMs += (histogramMs - stats.histogramMs) / stats.samples;
    pendingTiming = -1;
}

void ToneMapping::DrawGui() {
    ImGui::SetNextWindowPos(ImVec2(12, 405), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Tone mapping", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const char* modes[]{"Off (clamp)", "Auto exposure", "Histogram equalization"};
        ImGui::Combo("Tone mapping", &toneMode, modes, IM_ARRAYSIZE(modes));
        ImGui::Checkbox("Color correction (3D LUT)", &colorCorrection);
        ImGui::Checkbox("Shared memory", &useShared);
        if (timestamps) {
            const char* labels[]{"Global atomics", "Shared memory"};
            for (size_t i = 0; i < timings.size(); ++i) {
                const auto& stats = timings[i];
                if (stats.samples != 0)
                    ImGui::Text("%s: range %.3f ms, histogram %.3f ms", labels[i], stats.rangeMs, stats.histogramMs);
            }
        }
    }
    ImGui::End();
}

void ToneMapping::Analyze(vk::CommandBuffer cmd, const etna::Image& hdr, float dt) {
    auto extent = hdr.getExtent();
    const uint32_t groupsX = (extent.width + groupWidth - 1) / groupWidth;
    const uint32_t groupsY = (extent.height + groupWidth - 1) / groupWidth;
    const auto hdrBinding = etna::Binding{0, hdr.genBinding(hdrSampler, readOnly)};
    const uint32_t shared = useShared;

    etna::set_state(cmd, bounds.get(), transfer, vk::AccessFlagBits2::eTransferWrite);
    etna::set_state(cmd, histogram.get(), transfer, vk::AccessFlagBits2::eTransferWrite);
    etna::flush_barriers(cmd);
    const std::array<uint32_t, 2> initialBounds{UINT32_MAX, 0};
    cmd.updateBuffer<uint32_t>(bounds.get(), 0, initialBounds);
    cmd.fillBuffer(histogram.get(), 0, vk::WholeSize, 0);

    if (timestamps) {
        cmd.resetQueryPool(timestamps.get(), 0, 3);
        cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, timestamps.get(), 0);
    }
    etna::set_state(cmd, bounds.get(), compute, storageRead | storageWrite);
    Dispatch(cmd, rangePipeline, rangeProgram, {hdrBinding, {1, bounds.genBinding()}}, shared, groupsX, groupsY);
    if (timestamps) cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, timestamps.get(), 1);

    etna::set_state(cmd, bounds.get(), compute | fragment, storageRead);
    etna::set_state(cmd, histogram.get(), compute, storageRead | storageWrite);
    Dispatch(cmd, histogramPipeline, histogramProgram, {hdrBinding, {1, bounds.genBinding()}, {2, histogram.genBinding()}},
             shared, groupsX, groupsY);
    if (timestamps) {
        cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, timestamps.get(), 2);
        pendingTiming = useShared ? 1 : 0;
    }

    // Exponential adaptation in log exposure with a frame-rate independent half-life.
    constexpr float halfLife = 0.35f;
    struct CurveSettings {
        float blend;
        uint32_t resetExposure;
    };
    const CurveSettings settings{1.0f - std::exp2(-dt / halfLife), resetExposure};
    etna::set_state(cmd, histogram.get(), compute, storageRead);
    etna::set_state(cmd, toneCurve.get(), compute, storageRead | storageWrite);
    Dispatch(cmd, curvePipeline, curveProgram, {{0, bounds.genBinding()}, {1, histogram.genBinding()}, {2, toneCurve.genBinding()}},
             settings, 1, 1);
    etna::set_state(cmd, toneCurve.get(), compute | fragment, storageRead);
    etna::flush_barriers(cmd);
    resetExposure = false;
}

void ToneMapping::Draw(
    vk::CommandBuffer cmd, const etna::Image& hdr, vk::Image backbuffer, vk::ImageView backbufferView, float dt
) {
    if (toneMode != 0) Analyze(cmd, hdr, dt);
    else resetExposure = true;

    auto descriptors = etna::create_descriptor_set(
        etna::get_shader_program(compositeProgram).getDescriptorLayoutId(0), cmd,
        {
            {0, hdr.genBinding(hdrSampler, readOnly)}, {1, bounds.genBinding()}, {2, toneCurve.genBinding()},
            {3, colorLut.genBinding(lutSampler.get(), readOnly)},
        },
        BarrierBehavior::eSuppressBarriers
    );
    const auto extent = hdr.getExtent();
    etna::RenderTargetState targets(cmd, {{0, 0}, {extent.width, extent.height}}, {{
        .image = backbuffer, .view = backbufferView, .loadOp = vk::AttachmentLoadOp::eDontCare,
    }}, {});
    const auto layout = composite.getVkPipelineLayout();
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, composite.getVkPipeline());
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, layout, 0, {descriptors.getVkSet()}, {});
    const std::array<uint32_t, 3> settings{static_cast<uint32_t>(toneMode), colorCorrection, srgbBackbuffer};
    cmd.pushConstants(layout, vk::ShaderStageFlagBits::eFragment, 0, sizeof(settings), settings.data());
    cmd.draw(3, 1, 0, 0);
}
