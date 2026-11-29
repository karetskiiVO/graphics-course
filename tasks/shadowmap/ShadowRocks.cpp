#include "ShadowRocks.hpp"
#include "../deferred/StartupCommands.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <set>
#include <span>
#include <stdexcept>
#include <vector>

#include <etna/Etna.hpp>
#include <etna/GlobalContext.hpp>
#include <etna/PipelineManager.hpp>
#include <tiny_gltf.h>


namespace {

struct Mesh {
    std::vector<glm::vec3> positions;
    std::vector<uint32_t> indices;
};

struct AccessorView {
    const unsigned char* first;
    size_t stride;
};

AccessorView View(const tinygltf::Model& model, const tinygltf::Accessor& accessor, size_t elementBytes) {
    const auto& view = model.bufferViews.at(accessor.bufferView);
    const auto& bytes = model.buffers.at(view.buffer).data;
    const int stride = accessor.ByteStride(view);
    if (accessor.sparse.isSparse || stride < static_cast<int>(elementBytes) || !accessor.count ||
        view.byteOffset > bytes.size() || view.byteLength > bytes.size() - view.byteOffset ||
        accessor.byteOffset > view.byteLength || view.byteLength - accessor.byteOffset < elementBytes ||
        accessor.count - 1 > (view.byteLength - accessor.byteOffset - elementBytes) / stride) {
        throw std::runtime_error("Invalid shadow rock accessor");
    }
    return {bytes.data() + view.byteOffset + accessor.byteOffset, static_cast<size_t>(stride)};
}

Mesh LoadMesh(const char* path) {
    tinygltf::TinyGLTF loader;
    loader.SetImageLoader([](auto&&...) { return true; }, nullptr);
    tinygltf::Model model;
    std::string error, warning;
    if (!loader.LoadASCIIFromFile(&model, &error, &warning, path)) {
        throw std::runtime_error(std::string("Could not read shadow rock: ") + error);
    }
    const auto& primitive = model.meshes.at(0).primitives.at(0);
    const auto& positions = model.accessors.at(primitive.attributes.at("POSITION"));
    const auto& indices = model.accessors.at(primitive.indices);
    if (primitive.mode != TINYGLTF_MODE_TRIANGLES || positions.type != TINYGLTF_TYPE_VEC3 ||
        positions.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT || indices.type != TINYGLTF_TYPE_SCALAR ||
        indices.count % 3 != 0) {
        throw std::runtime_error("Invalid shadow rock mesh");
    }

    Mesh mesh;
    mesh.positions.resize(positions.count);
    glm::vec3 minimum{std::numeric_limits<float>::max()};
    glm::vec3 maximum{std::numeric_limits<float>::lowest()};
    const auto vertices = View(model, positions, 3 * sizeof(float));
    for (size_t i = 0; i < positions.count; ++i) {
        auto& p = mesh.positions[i];
        std::memcpy(&p.x, vertices.first + i * vertices.stride, 3 * sizeof(float));
        minimum = glm::min(minimum, p);
        maximum = glm::max(maximum, p);
    }
    const auto extent = maximum - minimum;
    const float normalization = 1.0f / std::max({extent.x, extent.y, extent.z, 0.0001f});
    const glm::vec3 origin{(minimum.x + maximum.x) * 0.5f, minimum.y, (minimum.z + maximum.z) * 0.5f};
    for (auto& p : mesh.positions) p = (p - origin) * normalization;

    size_t indexBytes;
    switch (indices.componentType) {
    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE: indexBytes = 1; break;
    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT: indexBytes = 2; break;
    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT: indexBytes = 4; break;
    default: throw std::runtime_error("Invalid shadow rock index type");
    }
    const auto elements = View(model, indices, indexBytes);
    mesh.indices.resize(indices.count);
    for (size_t i = 0; i < indices.count; ++i) {
        std::memcpy(&mesh.indices[i], elements.first + i * elements.stride, indexBytes);
        if (mesh.indices[i] >= positions.count) throw std::runtime_error("Invalid shadow rock index");
    }
    return mesh;
}

Mesh Simplify(const Mesh& source) {
    constexpr int grid = 32;
    Mesh mesh;
    std::vector<int> cells(grid * grid * grid, -1);
    std::vector<uint32_t> remap, counts;
    remap.reserve(source.positions.size());
    for (const auto& p : source.positions) {
        const auto coord = glm::clamp(
            glm::ivec3((p + glm::vec3{0.5f, 0.0f, 0.5f}) * float(grid)),
            glm::ivec3{0},
            glm::ivec3{grid - 1}
        );
        int& cell = cells[coord.x + grid * (coord.y + grid * coord.z)];
        if (cell < 0) {
            cell = static_cast<int>(mesh.positions.size());
            mesh.positions.emplace_back(0.0f);
            counts.push_back(0);
        }
        mesh.positions[cell] += p;
        ++counts[cell];
        remap.push_back(static_cast<uint32_t>(cell));
    }
    for (size_t i = 0; i < counts.size(); ++i) mesh.positions[i] /= static_cast<float>(counts[i]);

    std::set<std::array<uint32_t, 3>> seen;
    for (size_t i = 0; i < source.indices.size(); i += 3) {
        const auto a = remap[source.indices[i]];
        const auto b = remap[source.indices[i + 1]];
        const auto c = remap[source.indices[i + 2]];
        if (a == b || b == c || c == a) continue;
        std::array key{a, b, c};
        std::sort(key.begin(), key.end());
        if (seen.insert(key).second) mesh.indices.insert(mesh.indices.end(), {a, b, c});
    }
    if (mesh.indices.empty()) throw std::runtime_error("Empty shadow rock mesh");
    return mesh;
}

void Upload(
    vk::CommandBuffer cmd,
    const etna::Buffer& buffer,
    std::span<const std::byte> bytes,
    vk::PipelineStageFlags2 stages,
    vk::AccessFlags2 access
) {
    etna::set_state(cmd, buffer.get(), vk::PipelineStageFlagBits2::eAllTransfer, vk::AccessFlagBits2::eTransferWrite);
    etna::flush_barriers(cmd);
    for (size_t offset = 0; offset < bytes.size(); offset += 65536) {
        const size_t count = std::min<size_t>(65536, bytes.size() - offset);
        cmd.updateBuffer(buffer.get(), offset, count, bytes.data() + offset);
    }
    etna::set_state(cmd, buffer.get(), stages, access);
    etna::flush_barriers(cmd);
}

}

void ShadowRocks::Load() {
    constexpr std::array paths{
        GRAPHICS_COURSE_RESOURCES_ROOT "/rocks/boulder_01/boulder_01_1k.gltf",
        GRAPHICS_COURSE_RESOURCES_ROOT "/rocks/rock_09/rock_09_1k.gltf",
    };
    auto& context = etna::get_context();
    StartupCommands startup{context};
    auto cmd = startup.Begin();
    for (size_t i = 0; i < models.size(); ++i) {
        const auto mesh = Simplify(LoadMesh(paths[i]));
        const auto& vertices = mesh.positions;
        const auto& indices = mesh.indices;
        auto& model = models[i];
        model.vertices = context.createBuffer({
            .size = vertices.size() * sizeof(glm::vec3),
            .bufferUsage = vk::BufferUsageFlagBits::eVertexBuffer | vk::BufferUsageFlagBits::eTransferDst,
            .name = "shadow rock vertices",
        });
        model.indices = context.createBuffer({
            .size = indices.size() * sizeof(uint32_t),
            .bufferUsage = vk::BufferUsageFlagBits::eIndexBuffer | vk::BufferUsageFlagBits::eTransferDst,
            .name = "shadow rock indices",
        });
        model.indexCount = static_cast<uint32_t>(indices.size());
        Upload(
            cmd,
            model.vertices,
            std::as_bytes(std::span{vertices}),
            vk::PipelineStageFlagBits2::eVertexAttributeInput,
            vk::AccessFlagBits2::eVertexAttributeRead
        );
        Upload(
            cmd,
            model.indices,
            std::as_bytes(std::span{indices}),
            vk::PipelineStageFlagBits2::eIndexInput,
            vk::AccessFlagBits2::eIndexRead
        );
    }
    startup.SubmitAndWait();

    etna::create_program("shadow rocks", {SHADOWMAP_SHADERS_ROOT "shadow_rocks.vert.spv"});
    etna::GraphicsPipeline::CreateInfo info{
        .vertexShaderInput = {.bindings = {etna::VertexShaderInputDescription::Binding{
            .byteStreamDescription = {
                .stride = sizeof(glm::vec3),
                .attributes = {{vk::Format::eR32G32B32Sfloat, 0}},
            },
        }}},
        .fragmentShaderOutput = {.depthAttachmentFormat = vk::Format::eD32Sfloat},
    };
    info.blendingConfig.attachments.clear();
    info.depthConfig.depthCompareOp = vk::CompareOp::eGreater;
    pipeline = context.getPipelineManager().createGraphicsPipeline("shadow rocks", info);
}

void ShadowRocks::Update(
    vk::CommandBuffer cmd,
    const RockScatter& scatter,
    const RockSettings& settings,
    const std::array<RockBounds, 2>& bounds,
    float heightScale,
    float terrainSize,
    const glm::mat4& lightVP,
    glm::vec3 camera
) {
    const Placement current{
        &scatter, {settings.density, settings.drawDistance, settings.minSize, settings.maxSize},
        {glm::vec4{bounds[0].center, bounds[0].radius}, glm::vec4{bounds[1].center, bounds[1].radius}},
        camera, heightScale, terrainSize,
    };
    if (placement && *placement == current) return;
    const auto groups = scatter.Generate(camera, lightVP, settings, bounds, heightScale);
    for (size_t i = 0; i < models.size(); ++i) {
        auto& model = models[i];
        model.instanceCount = static_cast<uint32_t>(groups[i].size());
        if (!model.instanceCount) continue;
        if (model.capacity < model.instanceCount) {
            const size_t newCapacity = std::max<size_t>(model.instanceCount, 2 * model.capacity);
            model.transforms = etna::get_context().createBuffer({
                .size = newCapacity * sizeof(glm::mat4),
                .bufferUsage = vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferDst,
                .name = "shadow rock transforms",
            });
            model.capacity = newCapacity;
        }
        std::vector<glm::mat4> matrices;
        matrices.reserve(model.instanceCount);
        for (const auto& instance : groups[i]) matrices.push_back(instance.model);
        Upload(
            cmd,
            model.transforms,
            std::as_bytes(std::span{matrices}),
            vk::PipelineStageFlagBits2::eVertexShader,
            vk::AccessFlagBits2::eShaderStorageRead
        );
    }
    placement = current;
}

void ShadowRocks::Draw(vk::CommandBuffer cmd, const glm::mat4& lightVP) {
    const auto program = etna::get_shader_program("shadow rocks");
    const auto layout = pipeline.getVkPipelineLayout();
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline.getVkPipeline());
    cmd.pushConstants(layout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(lightVP), &lightVP);
    for (const auto& model : models) {
        if (!model.instanceCount) continue;
        const auto descriptors = etna::create_descriptor_set(
            program.getDescriptorLayoutId(0), cmd,
            {etna::Binding{0, model.transforms.genBinding(0, model.instanceCount * sizeof(glm::mat4))}},
            BarrierBehavior::eSuppressBarriers
        );
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, layout, 0, descriptors.getVkSet(), {});
        cmd.bindVertexBuffers(0, {model.vertices.get()}, {0});
        cmd.bindIndexBuffer(model.indices.get(), 0, vk::IndexType::eUint32);
        cmd.drawIndexed(model.indexCount, model.instanceCount, 0, 0, 0);
    }
}
