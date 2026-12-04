// SPDX-License-Identifier: GPL-3.0-or-later
// Aggregate a trusted, validated, single-entry-point harness corpus. Never print shader IDs or names.
#include <spirv_cross/spirv_cross.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
using namespace spv;
using spirv_cross::Compiler;

using Tags = std::set<std::string>;

static void inspect(const std::vector<uint32_t>& words, Tags& tags) {
    Compiler c(words);
    if (c.get_entry_points_and_stages().size() != 1)
        throw std::runtime_error("expected one entry point");
    const std::string stage = ExecutionModelToString(c.get_execution_model());
    tags.insert("stage/" + stage);
    for (auto cap : c.get_declared_capabilities())
        tags.insert("capability/" + std::string(CapabilityToString(cap)));
    for (const auto& ext : c.get_declared_extensions())
        tags.insert("extension/" + ext);

    bool subgroup = false;
    std::vector<uint32_t> result_type(words.at(3));
    for (size_t i = 5; i < words.size();) {
        const auto n = words[i] >> 16;
        if (!n || n > words.size() - i) throw std::runtime_error("bad instruction length");
        const auto op = static_cast<Op>(words[i] & 0xffff);
        const auto* w = words.data() + i;
        bool result, typed;
        HasResultAndType(op, &result, &typed);
        if (typed) result_type.at(w[2]) = w[1];
        if (op == OpTypeInt || op == OpTypeFloat)
            tags.insert("type/" + std::string(op == OpTypeInt ? "int" : "float") + std::to_string(w[2]));
        if (op == OpExecutionMode || op == OpExecutionModeId) {
            const auto mode = static_cast<ExecutionMode>(w[2]);
            tags.insert("mode/" + std::string(ExecutionModeToString(mode)));
            if (mode == ExecutionModeSubgroupSize)
                tags.insert("explicit_subgroup_size/" + std::to_string(w[3]));
        }
        if (op >= OpGroupNonUniformElect && op <= OpGroupNonUniformQuadSwap) {
            subgroup = true;
            tags.insert("subgroup_op/" + std::string(OpToString(op)));
        }
        if (op == OpImageRead || op == OpImageWrite || op == OpImageSparseRead ||
            op == OpBeginInvocationInterlockEXT || op == OpEndInvocationInterlockEXT)
            tags.insert("op/" + std::string(OpToString(op)));
        if (op == OpImageRead || op == OpImageWrite || op == OpImageSparseRead) {
            const auto& image = c.get_type(result_type.at(w[op == OpImageWrite ? 1 : 3])).image;
            tags.insert("image_access/" + std::string(OpToString(op)) + "/" +
                        ImageFormatToString(image.format) + "/" + DimToString(image.dim));
        }
        if (op == OpDecorate && n >= 4 && w[2] == DecorationBuiltIn) {
            const auto b = static_cast<BuiltIn>(w[3]);
            if (b == BuiltInBaseVertex || b == BuiltInBaseInstance || b == BuiltInDrawIndex)
                tags.insert("declares_draw_builtin");
        }
        if (op == OpImageGather || op == OpImageDrefGather || op == OpImageSparseGather || op == OpImageSparseDrefGather) {
            if (n > 6 && (w[6] & (ImageOperandsOffsetMask | ImageOperandsConstOffsetsMask)))
                tags.insert("extended_gather");
        }
        i += n;
    }

    c.update_active_builtins();
    for (auto b : {BuiltInLayer, BuiltInViewportIndex, BuiltInBaseVertex, BuiltInBaseInstance, BuiltInDrawIndex,
                   BuiltInSubgroupSize, BuiltInSubgroupLocalInvocationId, BuiltInSubgroupId, BuiltInSubgroupEqMask,
                   BuiltInSubgroupGeMask, BuiltInSubgroupGtMask, BuiltInSubgroupLeMask, BuiltInSubgroupLtMask}) {
        for (auto sc : {StorageClassInput, StorageClassOutput}) {
            if (!c.has_active_builtin(b, sc)) continue;
            tags.insert("active_builtin/" + std::string(BuiltInToString(b)) + "/" + StorageClassToString(sc));
            if (std::string_view(BuiltInToString(b)).starts_with("Subgroup")) subgroup = true;
        }
    }
    if (subgroup) tags.insert("subgroup_stage/" + stage);
    const auto res = c.get_shader_resources();
    if (stage == "Fragment") {
        if (!res.storage_images.empty()) tags.insert("fragment/storage_image_or_texel");
        if (!res.storage_buffers.empty()) tags.insert("fragment/storage_buffer");
        if (!res.subpass_inputs.empty()) tags.insert("fragment/input_attachment");
        if (res.subpass_inputs.size() == 1 && res.stage_outputs.size() == 1)
            tags.insert("fragment/one_input_attachment_one_output");
    }
    std::set<std::pair<uint32_t, uint32_t>> bindings;
    size_t descriptors = 0;
    auto count = [&](const auto& resources, const char* kind) {
        size_t total = 0;
        for (const auto& r : resources) {
            auto set = c.get_decoration(r.id, DecorationDescriptorSet);
            auto binding = c.get_decoration(r.id, DecorationBinding);
            if (!bindings.emplace(set, binding).second) tags.insert("binding_collision");
            if (stage == "Fragment" && set == 0 && binding == 0 && std::string_view(kind) != "input_attachment")
                tags.insert("fragment/input_route_binding_occupied");
            tags.insert("descriptor_set/" + std::to_string(set));
            size_t length = 1;
            const auto& t = c.get_type(r.type_id);
            for (size_t i = 0; i < t.array.size(); ++i) {
                if (!t.array_size_literal[i] || !t.array[i]) throw std::runtime_error("unsized descriptor");
                length *= t.array[i];
            }
            total += length;
        }
        if (total) tags.insert("descriptors/" + std::string(kind) + "/" + std::to_string(total));
        descriptors += total;
    };
    count(res.uniform_buffers, "ubo");
    count(res.storage_buffers, "ssbo");
    count(res.sampled_images, "combined_or_texel");
    count(res.storage_images, "storage_image_or_texel");
    count(res.separate_images, "separate_image");
    count(res.separate_samplers, "separate_sampler");
    count(res.subpass_inputs, "input_attachment");
    tags.insert("descriptors/total/" + std::to_string(descriptors));
    for (const auto& r : res.uniform_buffers)
        tags.insert("uniform_bytes/" + std::to_string(c.get_declared_struct_size(c.get_type(r.base_type_id))));
    for (const auto& r : res.push_constant_buffers)
        tags.insert("push_bytes/" + std::to_string(c.get_declared_struct_size(c.get_type(r.base_type_id))));
    for (const auto& r : res.storage_images) {
        const auto& t = c.get_type(r.base_type_id);
        tags.insert("storage_format/" + std::string(ImageFormatToString(t.image.format)) + "/" + DimToString(t.image.dim));
    }
    for (const auto* group : {&res.sampled_images, &res.storage_images, &res.separate_images, &res.subpass_inputs})
        for (const auto& r : *group)
            if (c.get_type(r.base_type_id).image.ms) tags.insert("multisampled_image/" + stage);
    for (const auto& r : res.stage_outputs)
        if (stage == "Fragment" && c.get_decoration(r.id, DecorationIndex) == 1) tags.insert("dual_source_output");
}

int main(int argc, char** argv) {
    if (argc != 2) { std::cerr << "usage: audit_spirv <directory of validated .spv files | ->\n"; return 2; }
    size_t modules = 0;
    std::map<std::string, size_t> counts;
    try {
        auto read = [&](const fs::path& path) {
            auto size = fs::file_size(path);
            if (size < 20 || size % 4) throw std::runtime_error("invalid SPIR-V size");
            std::vector<uint32_t> w(size / 4);
            std::ifstream in(path, std::ios::binary);
            if (!in.read(reinterpret_cast<char*>(w.data()), size)) throw std::runtime_error("read failed");
            Tags tags;
            inspect(w, tags);
            for (const auto& tag : tags) ++counts[tag];
            ++modules;
        };
        if (std::string_view(argv[1]) == "-") {
            std::string path;
            while (std::getline(std::cin, path)) read(path);
            if (!std::cin.eof()) throw std::runtime_error("list read failed");
        } else {
            for (const auto& entry : fs::directory_iterator(argv[1]))
                if (entry.path().extension() == ".spv") read(entry.path());
        }
    } catch (const std::exception&) {
        // Parser exceptions may contain a private path or symbol.
        std::cerr << "Audit failed reading or reflecting a module; no aggregate emitted\n";
        return 1;
    }
    if (!modules) { std::cerr << "No SPIR-V modules found\n"; return 1; }
    std::cout << "modules\t" << modules << '\n';
    for (const auto& [key, count] : counts) std::cout << key << '\t' << count << '\n';
}
