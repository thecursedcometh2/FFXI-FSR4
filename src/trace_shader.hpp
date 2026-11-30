#pragma once

#include <reshade.hpp>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <vector>

namespace trace_shader {

inline constexpr GUID bytecode_key{0xe80b7c9b, 0xa446, 0x4fdd, {0x90, 0xf7, 0xce, 0x4d, 0xc5, 0xe4, 0x12, 0x36}};
inline constexpr UINT max_bytecode = 256 * 1024;

inline void remember(reshade::api::device* device, reshade::api::pipeline_layout, uint32_t count,
                     const reshade::api::pipeline_subobject* subobjects, reshade::api::pipeline pipeline)
{
    using namespace reshade::api;
    if (device->get_api() != device_api::d3d11 || !pipeline.handle || count != 1 || !subobjects ||
        subobjects[0].type != pipeline_subobject_type::vertex_shader || subobjects[0].count != 1 || !subobjects[0].data)
        return;
    const auto& shader = *static_cast<const shader_desc*>(subobjects[0].data);
    if (shader.code && shader.code_size && shader.code_size <= max_bytecode) {
        auto* native = reinterpret_cast<ID3D11VertexShader*>(static_cast<uintptr_t>(pipeline.handle));
        // D3D11 copies this data and releases it with the shader object.
        native->SetPrivateData(bytecode_key, static_cast<UINT>(shader.code_size), shader.code);
    }
}

inline Microsoft::WRL::ComPtr<ID3DBlob> disassemble(ID3D11DeviceContext* context, uint64_t shader)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11VertexShader> current;
    context->VSGetShader(&current, nullptr, nullptr);
    if (!current || reinterpret_cast<uintptr_t>(current.Get()) != shader) return {};

    UINT size = 0;
    const auto query = current->GetPrivateData(bytecode_key, &size, nullptr);
    if ((FAILED(query) && query != DXGI_ERROR_MORE_DATA) || !size || size > max_bytecode) return {};

    std::vector<unsigned char> code(size);
    if (FAILED(current->GetPrivateData(bytecode_key, &size, code.data()))) return {};
    ComPtr<ID3DBlob> disassembly;
    if (FAILED(D3DDisassemble(code.data(), size,
                              D3D_DISASM_DISABLE_DEBUG_INFO | D3D_DISASM_ENABLE_INSTRUCTION_NUMBERING,
                              nullptr, &disassembly))) return {};
    return disassembly;
}

inline void log_disassembly(ID3D11DeviceContext* context, uint64_t shader) noexcept
{
    using reshade::log::level;
    try {
        const auto disassembly = disassemble(context, shader);
        if (!disassembly) {
            reshade::log::message(level::warning, "FFXI vertex shader disassembly unavailable");
            return;
        }
        char line[540];
        std::snprintf(line, sizeof(line), "FFXI VS assembly begin [shader=%llx]", static_cast<unsigned long long>(shader));
        reshade::log::message(level::info, line);
        std::string_view text(static_cast<const char*>(disassembly->GetBufferPointer()), disassembly->GetBufferSize());
        for (unsigned lines = 0; !text.empty() && lines < 2048; ++lines) {
            auto offset = text.find_first_of("\n\0", 0, 2);
            const auto part = text.substr(0, offset);
            if (!part.empty()) {
                std::snprintf(line, sizeof(line), "VS asm %.*s",
                              static_cast<int>(std::min<size_t>(part.size(), 500)), part.data());
                reshade::log::message(level::info, line);
            }
            if (offset == std::string_view::npos || text[offset] == '\0') {
                text = {};
                break;
            }
            text.remove_prefix(offset + 1);
        }
        std::snprintf(line, sizeof(line), "FFXI VS assembly end [shader=%llx truncated=%u]",
                      static_cast<unsigned long long>(shader), static_cast<unsigned>(!text.empty()));
        reshade::log::message(level::info, line);
    } catch (...) {
        reshade::log::message(level::warning, "FFXI vertex shader capture failed");
    }
}

} // namespace trace_shader
