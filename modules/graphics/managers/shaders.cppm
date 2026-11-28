module;
#include <vulkan/vulkan_raii.hpp>
#include <slang.h>
#include <slang-com-ptr.h>
#include <native/macros.h>

// ================================ //
// GRAPHICS - SHADER MANAGER MODULE //
// ================================ //

export module Obsidian.Graphics.ShaderManager;

import std;
//import Obsidian.Core;
import Obsidian.Core.Manager;
import Obsidian.Core.Logger;
import Obsidian.Core.Result;
import Obsidian.Graphics.Shard;
import Obsidian.Graphics.Stratum;

EXPORT(obsidian)

class ShaderManager : public Manager
{
public:
    ShaderManager() = default;

    auto initialize() -> Result<void> override
    {
        log::info("Initializing Slang compiler session...");
        
        SlangGlobalSessionDesc global_desc{};
        global_desc.enableGLSL = true;
        if (SLANG_FAILED(slang::createGlobalSession(&global_desc, m_slang_session.writeRef()))) {
            return std::unexpected<std::string>("Failed to create Slang global session.");
        }

        if (std::filesystem::exists("resources/shaders/active"))
        {
            load_blueprints("resources/shaders/active").expect();
        }
        else
        {
            log::warn("Shader directory 'resources/shaders/active' not found; skipping initial blueprint load.");
        }
        
        return {};
    }

    auto load_blueprints(std::string_view shader_root) -> Result<void>
    {
        namespace fs = std::filesystem;

        if (!fs::exists(shader_root))
        {
            return std::unexpected(std::format("Shader directory does not exist: {}", shader_root));
        }

        struct StageMapping
        {
            ShardType shard_type;
            vk::ShaderStageFlagBits vk_stage;
            SlangStage slang_stage;
            SlangSourceLanguage language;
        };

        auto map_extension = [](std::string_view ext) -> std::optional<StageMapping>
        {
            if (ext == ".vert") return StageMapping{ ShardType::Graphics, vk::ShaderStageFlagBits::eVertex, SLANG_STAGE_VERTEX, SLANG_SOURCE_LANGUAGE_GLSL };
            if (ext == ".frag") return StageMapping{ ShardType::Graphics, vk::ShaderStageFlagBits::eFragment, SLANG_STAGE_FRAGMENT, SLANG_SOURCE_LANGUAGE_GLSL };
            if (ext == ".geom") return StageMapping{ ShardType::Graphics, vk::ShaderStageFlagBits::eGeometry, SLANG_STAGE_GEOMETRY, SLANG_SOURCE_LANGUAGE_GLSL };
            if (ext == ".tesc") return StageMapping{ ShardType::Graphics, vk::ShaderStageFlagBits::eTessellationControl, SLANG_STAGE_HULL, SLANG_SOURCE_LANGUAGE_GLSL };
            if (ext == ".tese") return StageMapping{ ShardType::Graphics, vk::ShaderStageFlagBits::eTessellationEvaluation, SLANG_STAGE_DOMAIN, SLANG_SOURCE_LANGUAGE_GLSL };
            if (ext == ".comp") return StageMapping{ ShardType::Compute, vk::ShaderStageFlagBits::eCompute, SLANG_STAGE_COMPUTE, SLANG_SOURCE_LANGUAGE_GLSL };
            return std::nullopt;
        };

        for (const auto& dir_entry : fs::directory_iterator(shader_root))
        {
            if (!dir_entry.is_directory()) continue;

            ShardBlueprint blueprint;
            blueprint.name = dir_entry.path().filename().string();

            for (const auto& file_entry : fs::directory_iterator(dir_entry.path()))
            {
                if (!file_entry.is_regular_file()) continue;

                const auto& path = file_entry.path();
                const auto ext = path.extension().string();

                if (ext == ".slang")
                {
                    auto try_stage = [&](std::string_view ep, SlangStage slang_st, vk::ShaderStageFlagBits vk_st, ShardType stype) -> bool {
                        CompiledShader compiled;
                        compiled.stage = vk_st;
                        compiled.path = path.string();
                        compiled.entry_point = std::string(ep);

                        if (compile_and_reflect(compiled.path, compiled.entry_point, slang_st, SLANG_SOURCE_LANGUAGE_SLANG, vk_st, blueprint, compiled))
                        {
                            if (blueprint.shaders.empty()) blueprint.type = stype;
                            blueprint.shaders.push_back(std::move(compiled));
                            return true;
                        }
                        return false;
                    };

                    if (!try_stage("computeMain", SLANG_STAGE_COMPUTE, vk::ShaderStageFlagBits::eCompute, ShardType::Compute))
                    {
                        try_stage("vertexMain", SLANG_STAGE_VERTEX, vk::ShaderStageFlagBits::eVertex, ShardType::Graphics);
                        try_stage("fragmentMain", SLANG_STAGE_FRAGMENT, vk::ShaderStageFlagBits::eFragment, ShardType::Graphics);
                    }
                    continue;
                }

                const auto mapped = map_extension(ext);

                if (!mapped)
                {
                    log::debug("Skipping unsupported/deferred shader file '{}' in blueprint '{}'.", path.filename().string(), blueprint.name);
                    continue;
                }

                if (blueprint.shaders.empty())
                {
                    blueprint.type = mapped->shard_type;
                }
                else if (mapped->shard_type != blueprint.type)
                {
                    log::warn("Skipping '{}' in '{}': shard type mismatch.", path.filename().string(), blueprint.name);
                    continue;
                }

                CompiledShader compiled;
                compiled.stage = mapped->vk_stage;
                compiled.path = path.string();
                compiled.entry_point = "main";

                auto compile_res = compile_and_reflect(
                    compiled.path,
                    compiled.entry_point,
                    mapped->slang_stage,
                    mapped->language,
                    mapped->vk_stage,
                    blueprint,
                    compiled
                );

                if (!compile_res)
                {
                    log::error("{}", compile_res.error());
                    continue;
                }

                blueprint.shaders.push_back(std::move(compiled));
            }

            if (!blueprint.shaders.empty())
            {
                log::info("Loaded {} shard blueprint '{}' ({} stage(s), {} binding(s)).",
                    blueprint.type == ShardType::Compute ? "compute" : "graphics",
                    blueprint.name,
                    blueprint.shaders.size(),
                    blueprint.bindings.size());
                m_blueprints[blueprint.name] = std::move(blueprint);
            }
        }

        return {};
    }

    auto has_blueprint(std::string_view name) const -> bool
    {
        return m_blueprints.contains(std::string(name));
    }

    auto compute_shard(const vk::raii::Device& device, const std::string& name) -> Result<Shard*>
    {
        return shard(device, name, {}, StratumAttachment{}, ShardOptions::Type::Default);
    }

    auto shard(const vk::raii::Device& device, const std::string& name, const std::vector<StratumAttachment>& color_attachments, const StratumAttachment& depth_attachment, const ShardOptions::Type options_type = ShardOptions::Type::Default) -> Result<Shard*> 
    {
        std::vector<vk::Format> color_formats;
        for (const auto& attachment : color_attachments)
        {
            color_formats.push_back(attachment.format);
        }

        vk::Format depth_format = depth_attachment.format;
        const ShardKey key{ name, color_formats, depth_format, options_type };

        if (m_shards.contains(key))
        {
            Shard& existing = m_shards[key];
            if (!existing.is_dirty())
            {
                return &existing;
            }

            if (!m_blueprints.contains(name))
            {
                return std::unexpected(std::format("Cannot rebuild dirty shard '{}': blueprint not found.", name));
            }

            const bool was_enabled = existing.is_enabled();
            const auto prev_slots = existing.shaders();

            auto rebuilt = build_from_blueprint(device, m_blueprints.at(name), key, resolve_options(options_type), &prev_slots);
            if (!rebuilt) return std::unexpected(rebuilt.error());

            rebuilt.inner.value().set_enabled(was_enabled);
            existing = std::move(rebuilt.inner.value());
            return &existing;
        }

        if (!m_blueprints.contains(name))
        {
            return std::unexpected(std::format("Shard blueprint '{}' not found.", name));
        }

        const auto& blueprint = m_blueprints.at(name);
        return build_from_blueprint(device, blueprint, key, resolve_options(options_type), nullptr)
            .map([&](Shard& new_shard) {
                m_shards[key] = std::move(new_shard);
                return &m_shards[key];
            });
    }

    auto compile_shader(const vk::raii::Device& device, std::string_view file_path, std::string_view entry_point, SlangStage stage, SlangSourceLanguage language = SLANG_SOURCE_LANGUAGE_SLANG) -> Result<vk::raii::ShaderModule>
    {
        ShardBlueprint dummy_bp;
        CompiledShader dummy_shader;
        auto res = compile_and_reflect(file_path, entry_point, stage, language, vk::ShaderStageFlagBits::eAll, dummy_bp, dummy_shader);
        if (!res) return std::unexpected(res.error());

        try
        {
            vk::ShaderModuleCreateInfo create_info;
            create_info.setCodeSize(dummy_shader.spirv.size() * sizeof(uint32_t));
            create_info.setPCode(dummy_shader.spirv.data());
            return vk::raii::ShaderModule(device, create_info);
        }
        catch (const std::exception& e)
        {
            return std::unexpected(std::format("Failed to create Vulkan Shader Module: {}", e.what()));
        }
    }

    auto set_shard_enabled(std::string_view shard_name, bool enabled) -> void
    {
        for (auto& [key, s] : m_shards)
        {
            if (key.name == shard_name)
            {
                s.set_enabled(enabled);
            }
        }
    }

    auto set_shader_enabled(std::string_view shard_name, vk::ShaderStageFlagBits stage, bool enabled) -> void
    {
        for (auto& [key, s] : m_shards)
        {
            if (key.name == shard_name)
            {
                s.set_shader_enabled(stage, enabled);
            }
        }
    }

private:
    Slang::ComPtr<slang::IGlobalSession> m_slang_session;
    std::unordered_map<std::string, ShardBlueprint> m_blueprints;
    std::unordered_map<ShardKey, Shard, ShardKeyHash> m_shards;

    static auto resolve_options(ShardOptions::Type options_type) -> ShardOptions
    {
        if (options_type == ShardOptions::Type::Transparent) return ShardOptions::create_transparent();
        if (options_type == ShardOptions::Type::Wireframe) return ShardOptions::create_wireframe();
        if (options_type == ShardOptions::Type::Additive) return ShardOptions::create_transparent("additive");
        return ShardOptions::create_default();
    }

    auto compile_and_reflect(
        std::string_view file_path,
        std::string_view entry_point,
        SlangStage slang_stage,
        SlangSourceLanguage language,
        vk::ShaderStageFlagBits vk_stage,
        ShardBlueprint& blueprint,
        CompiledShader& out_shader
    ) -> Result<void>
    {
        Slang::ComPtr<slang::ISession> session;
        slang::SessionDesc session_desc = {};
        slang::TargetDesc target_desc = {};
        target_desc.format = SLANG_SPIRV;
        target_desc.profile = m_slang_session->findProfile("glsl_460");

        session_desc.targets = &target_desc;
        session_desc.targetCount = 1;
        session_desc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
        session_desc.allowGLSLSyntax = (language == SLANG_SOURCE_LANGUAGE_GLSL);

        if (SLANG_FAILED(m_slang_session->createSession(session_desc, session.writeRef())))
        {
            return std::unexpected<std::string>("Failed to create Slang compilation session.");
        }

        Slang::ComPtr<slang::ICompileRequest> request;
        session->createCompileRequest(request.writeRef());

        const std::string path_str(file_path);
        const std::string entry_str(entry_point);

        int translation_unit = request->addTranslationUnit(language, nullptr);
        request->addTranslationUnitSourceFile(translation_unit, path_str.c_str());
        int entry_point_index = request->addEntryPoint(translation_unit, entry_str.c_str(), slang_stage);

        const int any_errors = request->compile();
        if (const char* diagnostics = request->getDiagnosticOutput(); diagnostics && diagnostics[0])
        {
            if (any_errors)
            {
                return std::unexpected(std::format("Slang Compilation Error ({}): {}", file_path, diagnostics));
            }
            log::warn("Slang Compilation Warning ({}): {}", file_path, diagnostics);
        }

        size_t spirv_size = 0;
        const void* spirv_data = request->getEntryPointCode(entry_point_index, &spirv_size);
        if (!spirv_data || spirv_size == 0)
        {
            return std::unexpected(std::format("Slang returned empty SPIR-V binary for '{}'.", file_path));
        }

        out_shader.spirv.resize(spirv_size / sizeof(uint32_t));
        std::memcpy(out_shader.spirv.data(), spirv_data, spirv_size);

        if (auto* layout = slang::ShaderReflection::get(request))
        {
            reflect_layout(layout, vk_stage, blueprint, out_shader);
        }

        return {};
    }

    static auto map_descriptor_type(slang::TypeReflection::Kind kind, slang::BindingType binding_type) -> std::optional<vk::DescriptorType>
    {
        switch (binding_type)
        {
        case slang::BindingType::ConstantBuffer:
            return vk::DescriptorType::eUniformBuffer;
        case slang::BindingType::MutableRawBuffer:
        case slang::BindingType::RawBuffer:
        case slang::BindingType::TypedBuffer:
            return vk::DescriptorType::eStorageBuffer;
        case slang::BindingType::CombinedTextureSampler:
            return vk::DescriptorType::eCombinedImageSampler;
        case slang::BindingType::Texture:
            return vk::DescriptorType::eSampledImage;
        case slang::BindingType::MutableTexture:
            return vk::DescriptorType::eStorageImage;
        case slang::BindingType::Sampler:
            return vk::DescriptorType::eSampler;
        default:
            break;
        }

        if (kind == slang::TypeReflection::Kind::ConstantBuffer) return vk::DescriptorType::eUniformBuffer;
        if (kind == slang::TypeReflection::Kind::ShaderStorageBuffer) return vk::DescriptorType::eStorageBuffer;
        return std::nullopt;
    }

    static auto reflect_layout(
        slang::ProgramLayout* layout,
        vk::ShaderStageFlagBits vk_stage,
        ShardBlueprint& blueprint,
        CompiledShader& out_shader
    ) -> void
    {
        const unsigned param_count = layout->getParameterCount();
        for (unsigned i = 0; i < param_count; ++i)
        {
            auto* param = layout->getParameterByIndex(i);
            if (!param) continue;

            auto* type_layout = param->getTypeLayout();
            if (!type_layout) continue;

            const auto category = param->getCategory();
            if (category == slang::ParameterCategory::VaryingInput && vk_stage == vk::ShaderStageFlagBits::eVertex)
            {
                const char* pname = param->getName();
                if (!pname || !std::string_view(pname).starts_with("gl_"))
                {
                    out_shader.has_vertex_inputs = true;
                }
                continue;
            }
            if (category == slang::ParameterCategory::PushConstantBuffer)
            {
                auto* elem_layout = type_layout->getElementTypeLayout();
                const uint32_t size = elem_layout ? static_cast<uint32_t>(elem_layout->getSize()) : 0u;
                blueprint.push_constant_size = std::max(blueprint.push_constant_size, size);
                blueprint.push_constant_stages |= vk_stage;
                continue;
            }

            if (category != slang::ParameterCategory::DescriptorTableSlot &&
                category != slang::ParameterCategory::Uniform &&
                category != slang::ParameterCategory::ShaderResource &&
                category != slang::ParameterCategory::UnorderedAccess &&
                category != slang::ParameterCategory::SamplerState)
            {
                continue;
            }

            const auto set = static_cast<uint32_t>(param->getBindingSpace());
            const auto binding = static_cast<uint32_t>(param->getBindingIndex());

            const auto range_count = type_layout->getDescriptorSetDescriptorRangeCount(0);
            const auto slang_binding_type = (range_count > 0)
                ? type_layout->getDescriptorSetDescriptorRangeType(0, 0)
                : slang::BindingType::Unknown;

            const auto vk_type = map_descriptor_type(type_layout->getKind(), slang_binding_type);
            if (!vk_type) continue;

            uint32_t count = 1;
            if (type_layout->getKind() == slang::TypeReflection::Kind::Array)
            {
                const auto elem_count = type_layout->getElementCount();
                count = (elem_count > 0) ? static_cast<uint32_t>(elem_count) : 0u; // 0 = unbounded runtime array
            }

            auto it = std::find_if(blueprint.bindings.begin(), blueprint.bindings.end(), [&](const DescriptorBindingInfo& b) {
                return b.set == set && b.binding == binding;
            });

            if (it != blueprint.bindings.end())
            {
                it->stages |= vk_stage;
            }
            else
            {
                DescriptorBindingInfo info;
                info.name = param->getName() ? param->getName() : "";
                info.set = set;
                info.binding = binding;
                info.count = count;
                info.type = *vk_type;
                info.stages = vk_stage;
                blueprint.bindings.push_back(std::move(info));
            }
        }

        if (vk_stage == vk::ShaderStageFlagBits::eVertex && layout->getEntryPointCount() > 0)
        {
            if (auto* ep = layout->getEntryPointByIndex(0))
            {
                const unsigned ep_params = ep->getParameterCount();
                for (unsigned i = 0; i < ep_params; ++i)
                {
                    auto* p = ep->getParameterByIndex(i);
                    if (p && p->getCategory() == slang::ParameterCategory::VaryingInput)
                    {
                        const char* sem = p->getSemanticName();
                        if (sem && std::string_view(sem).starts_with("SV_")) continue;
                        out_shader.has_vertex_inputs = true;
                        break;
                    }
                }
            }
        }
    }

    auto build_pipeline_layout(const vk::raii::Device& device, const ShardBlueprint& blueprint) const -> Result<std::pair<std::vector<vk::raii::DescriptorSetLayout>, vk::raii::PipelineLayout>>
    {
        try
        {
            uint32_t max_set = 0;
            bool has_bindings = !blueprint.bindings.empty();
            for (const auto& b : blueprint.bindings)
            {
                max_set = std::max(max_set, b.set);
            }

            std::vector<vk::raii::DescriptorSetLayout> desc_layouts;
            std::vector<vk::DescriptorSetLayout> raw_layouts;

            if (has_bindings)
            {
                desc_layouts.reserve(max_set + 1);
                raw_layouts.reserve(max_set + 1);

                for (uint32_t set_idx = 0; set_idx <= max_set; ++set_idx)
                {
                    std::vector<vk::DescriptorSetLayoutBinding> set_bindings;
                    std::vector<vk::DescriptorBindingFlags> binding_flags;
                    bool has_unbounded = false;

                    for (const auto& b : blueprint.bindings)
                    {
                        if (b.set == set_idx)
                        {
                            const bool unbounded = (b.count == 0);
                            if (unbounded) has_unbounded = true;
                            const uint32_t desc_count = unbounded ? 1024u : b.count;
                            const vk::ShaderStageFlags stages = unbounded ? vk::ShaderStageFlagBits::eAll : b.stages;
                            set_bindings.emplace_back(b.binding, b.type, desc_count, stages, nullptr);
                            binding_flags.push_back(unbounded
                                ? (vk::DescriptorBindingFlagBits::ePartiallyBound | vk::DescriptorBindingFlagBits::eVariableDescriptorCount | vk::DescriptorBindingFlagBits::eUpdateAfterBind)
                                : vk::DescriptorBindingFlags{});
                        }
                    }

                    vk::DescriptorSetLayoutBindingFlagsCreateInfo flags_info{};
                    vk::DescriptorSetLayoutCreateInfo layout_info{};
                    layout_info.setBindings(set_bindings);
                    if (has_unbounded)
                    {
                        flags_info.setBindingFlags(binding_flags);
                        layout_info.setPNext(&flags_info);
                        layout_info.setFlags(vk::DescriptorSetLayoutCreateFlagBits::eUpdateAfterBindPool);
                    }
                    desc_layouts.emplace_back(device, layout_info);
                    raw_layouts.push_back(*desc_layouts.back());
                }
            }

            vk::PushConstantRange pc_range{};
            vk::PipelineLayoutCreateInfo pipeline_layout_info{};
            pipeline_layout_info.setSetLayouts(raw_layouts);
            if (blueprint.push_constant_size > 0)
            {
                pc_range.setStageFlags(blueprint.push_constant_stages);
                pc_range.setOffset(0);
                pc_range.setSize(blueprint.push_constant_size);
                pipeline_layout_info.setPushConstantRanges(pc_range);
            }

            vk::raii::PipelineLayout layout(device, pipeline_layout_info);
            return std::make_pair(std::move(desc_layouts), std::move(layout));
        }
        catch (const std::exception& e)
        {
            return std::unexpected(std::format("Failed to build pipeline layout for '{}': {}", blueprint.name, e.what()));
        }
    }

    auto build_from_blueprint(
        const vk::raii::Device& device,
        const ShardBlueprint& blueprint,
        const ShardKey& key,
        const ShardOptions& options,
        const std::vector<ShaderSlot>* existing_slots
    ) -> Result<Shard>
    {
        if (blueprint.type == ShardType::Compute)
        {
            return build_compute_shard(device, blueprint, existing_slots);
        }

        return build_graphics_shard(device, blueprint, key, options, existing_slots);
    }

    static auto is_stage_enabled(vk::ShaderStageFlagBits stage, const std::vector<ShaderSlot>* existing_slots) -> bool
    {
        if (!existing_slots) return true;
        for (const auto& slot : *existing_slots)
        {
            if (slot.stage == stage) return slot.enabled;
        }
        return true;
    }

    auto build_graphics_shard(
        const vk::raii::Device& device,
        const ShardBlueprint& blueprint,
        const ShardKey& key,
        const ShardOptions& options,
        const std::vector<ShaderSlot>* existing_slots
    ) -> Result<Shard>
    {
        if (key.colors.empty() && key.depth == vk::Format::eUndefined)
        {
            return std::unexpected(std::format("Cannot build graphics shard '{}': no color or depth attachment formats provided.", blueprint.name));
        }

        try
        {
            auto layout_res = build_pipeline_layout(device, blueprint);
            if (!layout_res) return std::unexpected(layout_res.error());
            auto [desc_layouts, pipeline_layout] = std::move(layout_res.inner.value());

            std::vector<vk::raii::ShaderModule> modules;
            std::vector<vk::PipelineShaderStageCreateInfo> stages;
            std::vector<ShaderSlot> slots;
            bool needs_vertex_input = false;

            for (const auto& compiled : blueprint.shaders)
            {
                const bool enabled = is_stage_enabled(compiled.stage, existing_slots);
                slots.push_back(ShaderSlot{ compiled.stage, compiled.path, compiled.entry_point, enabled });

                if (!enabled) continue;

                vk::ShaderModuleCreateInfo mod_info{};
                mod_info.setCodeSize(compiled.spirv.size() * sizeof(uint32_t));
                mod_info.setPCode(compiled.spirv.data());
                modules.emplace_back(device, mod_info);

                vk::PipelineShaderStageCreateInfo stage_info{};
                stage_info.setStage(compiled.stage);
                stage_info.setModule(*modules.back());
                stage_info.setPName("main");
                stages.push_back(stage_info);

                if (compiled.stage == vk::ShaderStageFlagBits::eVertex && compiled.has_vertex_inputs)
                {
                    needs_vertex_input = true;
                }
            }

            if (stages.empty())
            {
                return Shard(nullptr, std::move(pipeline_layout), std::move(desc_layouts), vk::PipelineBindPoint::eGraphics, ShardType::Graphics, std::move(slots));
            }

            // Standard Vertex layout: pos (vec3), normal (vec3), uv (vec2), tangent (vec4)
            vk::VertexInputBindingDescription binding_desc{ 0, sizeof(float) * 12, vk::VertexInputRate::eVertex };
            std::array<vk::VertexInputAttributeDescription, 4> attr_descs{ {
                { 0, 0, vk::Format::eR32G32B32Sfloat, 0 },
                { 1, 0, vk::Format::eR32G32B32Sfloat, sizeof(float) * 3 },
                { 2, 0, vk::Format::eR32G32Sfloat, sizeof(float) * 6 },
                { 3, 0, vk::Format::eR32G32B32A32Sfloat, sizeof(float) * 8 }
            } };

            vk::PipelineVertexInputStateCreateInfo vertex_input{};
            if (needs_vertex_input)
            {
                vertex_input.setVertexBindingDescriptions(binding_desc);
                vertex_input.setVertexAttributeDescriptions(attr_descs);
            }

            vk::PipelineInputAssemblyStateCreateInfo input_assembly{};
            input_assembly.setTopology(options.topology);

            vk::PipelineViewportStateCreateInfo viewport_state{};
            viewport_state.setViewportCount(1);
            viewport_state.setScissorCount(1);

            vk::PipelineRasterizationStateCreateInfo rasterizer{};
            rasterizer.setPolygonMode(options.polygon_mode);
            rasterizer.setCullMode(options.cull_mode);
            rasterizer.setFrontFace(options.front_face);
            rasterizer.setLineWidth(1.0f);

            vk::PipelineMultisampleStateCreateInfo multisampling{};
            multisampling.setRasterizationSamples(vk::SampleCountFlagBits::e1);

            vk::PipelineDepthStencilStateCreateInfo depth_stencil{};
            depth_stencil.setDepthTestEnable(options.depth_test ? VK_TRUE : VK_FALSE);
            depth_stencil.setDepthWriteEnable(options.depth_write ? VK_TRUE : VK_FALSE);
            depth_stencil.setDepthCompareOp(options.compare_operation);

            std::vector<vk::PipelineColorBlendAttachmentState> blend_attachments;
            blend_attachments.reserve(key.colors.size());
            for (std::size_t i = 0; i < key.colors.size(); ++i)
            {
                vk::PipelineColorBlendAttachmentState att{};
                att.setColorWriteMask(
                    vk::ColorComponentFlagBits::eR |
                    vk::ColorComponentFlagBits::eG |
                    vk::ColorComponentFlagBits::eB |
                    vk::ColorComponentFlagBits::eA
                );

                if (options.blending == "alpha")
                {
                    att.setBlendEnable(VK_TRUE);
                    att.setSrcColorBlendFactor(vk::BlendFactor::eSrcAlpha);
                    att.setDstColorBlendFactor(vk::BlendFactor::eOneMinusSrcAlpha);
                    att.setColorBlendOp(vk::BlendOp::eAdd);
                    att.setSrcAlphaBlendFactor(vk::BlendFactor::eOne);
                    att.setDstAlphaBlendFactor(vk::BlendFactor::eZero);
                    att.setAlphaBlendOp(vk::BlendOp::eAdd);
                }
                else if (options.blending == "additive")
                {
                    att.setBlendEnable(VK_TRUE);
                    att.setSrcColorBlendFactor(vk::BlendFactor::eOne);
                    att.setDstColorBlendFactor(vk::BlendFactor::eOne);
                    att.setColorBlendOp(vk::BlendOp::eAdd);
                    att.setSrcAlphaBlendFactor(vk::BlendFactor::eOne);
                    att.setDstAlphaBlendFactor(vk::BlendFactor::eOne);
                    att.setAlphaBlendOp(vk::BlendOp::eAdd);
                }
                else
                {
                    att.setBlendEnable(VK_FALSE);
                }

                blend_attachments.push_back(att);
            }

            vk::PipelineColorBlendStateCreateInfo color_blending{};
            color_blending.setAttachments(blend_attachments);

            const std::array<vk::DynamicState, 2> dynamic_states{ vk::DynamicState::eViewport, vk::DynamicState::eScissor };
            vk::PipelineDynamicStateCreateInfo dynamic_state{};
            dynamic_state.setDynamicStates(dynamic_states);

            vk::PipelineRenderingCreateInfo rendering_info{};
            rendering_info.setColorAttachmentFormats(key.colors);
            if (key.depth != vk::Format::eUndefined)
            {
                rendering_info.setDepthAttachmentFormat(key.depth);
            }

            vk::GraphicsPipelineCreateInfo pipeline_info{};
            pipeline_info.setPNext(&rendering_info);
            pipeline_info.setStages(stages);
            pipeline_info.setPVertexInputState(&vertex_input);
            pipeline_info.setPInputAssemblyState(&input_assembly);
            pipeline_info.setPViewportState(&viewport_state);
            pipeline_info.setPRasterizationState(&rasterizer);
            pipeline_info.setPMultisampleState(&multisampling);
            pipeline_info.setPDepthStencilState(&depth_stencil);
            pipeline_info.setPColorBlendState(&color_blending);
            pipeline_info.setPDynamicState(&dynamic_state);
            pipeline_info.setLayout(*pipeline_layout);

            vk::raii::Pipeline vk_pipeline(device, nullptr, pipeline_info);
            log::info("Built graphics shard '{}'.", blueprint.name);

            const bool uses_bindless = std::any_of(blueprint.bindings.begin(), blueprint.bindings.end(), [](const DescriptorBindingInfo& b) {
                return b.count == 0;
            });

            uint32_t set0_bindings = 0;
            for (const auto& b : blueprint.bindings)
            {
                if (b.set == 0) ++set0_bindings;
            }

            return Shard(
                std::move(vk_pipeline),
                std::move(pipeline_layout),
                std::move(desc_layouts),
                vk::PipelineBindPoint::eGraphics,
                ShardType::Graphics,
                std::move(slots),
                uses_bindless,
                needs_vertex_input,
                set0_bindings,
                blueprint.push_constant_size,
                blueprint.push_constant_stages
            );
        }
        catch (const std::exception& e)
        {
            return std::unexpected(std::format("Failed to build graphics shard '{}': {}", blueprint.name, e.what()));
        }
    }

    auto build_compute_shard(
        const vk::raii::Device& device,
        const ShardBlueprint& blueprint,
        const std::vector<ShaderSlot>* existing_slots
    ) -> Result<Shard>
    {
        try
        {
            auto layout_res = build_pipeline_layout(device, blueprint);
            if (!layout_res) return std::unexpected(layout_res.error());
            auto [desc_layouts, pipeline_layout] = std::move(layout_res.inner.value());

            std::vector<ShaderSlot> slots;
            const CompiledShader* active_compute = nullptr;

            for (const auto& compiled : blueprint.shaders)
            {
                const bool enabled = is_stage_enabled(compiled.stage, existing_slots);
                slots.push_back(ShaderSlot{ compiled.stage, compiled.path, compiled.entry_point, enabled });
                if (compiled.stage == vk::ShaderStageFlagBits::eCompute && enabled)
                {
                    active_compute = &compiled;
                }
            }

            if (!active_compute)
            {
                return Shard(nullptr, std::move(pipeline_layout), std::move(desc_layouts), vk::PipelineBindPoint::eCompute, ShardType::Compute, std::move(slots));
            }

            vk::ShaderModuleCreateInfo mod_info{};
            mod_info.setCodeSize(active_compute->spirv.size() * sizeof(uint32_t));
            mod_info.setPCode(active_compute->spirv.data());
            vk::raii::ShaderModule module(device, mod_info);

            vk::PipelineShaderStageCreateInfo stage_info{};
            stage_info.setStage(vk::ShaderStageFlagBits::eCompute);
            stage_info.setModule(*module);
            stage_info.setPName("main");

            vk::ComputePipelineCreateInfo compute_info{};
            compute_info.setStage(stage_info);
            compute_info.setLayout(*pipeline_layout);

            vk::raii::Pipeline vk_pipeline(device, nullptr, compute_info);
            log::info("Built compute shard '{}'.", blueprint.name);

            const bool uses_bindless = std::any_of(blueprint.bindings.begin(), blueprint.bindings.end(), [](const DescriptorBindingInfo& b) {
                return b.count == 0;
            });

            uint32_t set0_bindings = 0;
            for (const auto& b : blueprint.bindings)
            {
                if (b.set == 0) ++set0_bindings;
            }

            return Shard(
                std::move(vk_pipeline),
                std::move(pipeline_layout),
                std::move(desc_layouts),
                vk::PipelineBindPoint::eCompute,
                ShardType::Compute,
                std::move(slots),
                uses_bindless,
                false,
                set0_bindings,
                blueprint.push_constant_size,
                blueprint.push_constant_stages
            );
        }
        catch (const std::exception& e)
        {
            return std::unexpected(std::format("Failed to build compute shard '{}': {}", blueprint.name, e.what()));
        }
    }
};

EXPORT_END