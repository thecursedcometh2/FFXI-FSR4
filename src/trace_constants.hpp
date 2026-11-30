#pragma once

#include <d3d11_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace trace_constants {

inline unsigned log_vertex(ID3D11DeviceContext* context, uint64_t shader, unsigned draw)
{
    using Microsoft::WRL::ComPtr;
    constexpr UINT slots = 4;
    constexpr UINT primary_rows = 128;
    constexpr UINT other_rows = 32;
    std::array<ID3D11Buffer*, slots> bound{};
    std::array<UINT, slots> offsets{}, counts{};
    ComPtr<ID3D11DeviceContext1> context1;
    if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
        context1->VSGetConstantBuffers1(0, slots, bound.data(), offsets.data(), counts.data());
    } else {
        context->VSGetConstantBuffers(0, slots, bound.data());
        counts.fill(D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT);
    }

    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    char line[256];
    unsigned read_slots = 0;
    for (UINT slot = 0; slot < slots; ++slot) {
        ComPtr<ID3D11Buffer> source;
        source.Attach(bound[slot]);
        if (!source) continue;

        D3D11_BUFFER_DESC desc{};
        source->GetDesc(&desc);
        const UINT total = desc.ByteWidth / 16u;
        if (offsets[slot] >= total || desc.ByteWidth > 1024u * 1024u) continue;
        const UINT available = std::min(total - offsets[slot], counts[slot]);
        const UINT row_count = std::min(slot == 0 ? primary_rows : other_rows, available);
        if (row_count == 0) continue;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Buffer> staging;
        if (FAILED(device->CreateBuffer(&desc, nullptr, &staging))) continue;
        context->CopyResource(staging.Get(), source.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) continue;

        const auto* data = static_cast<const unsigned char*>(mapped.pData) + offsets[slot] * 16u;
        std::array<std::array<float, 4>, primary_rows> values{};
        std::memcpy(values.data(), data, static_cast<size_t>(row_count) * 16u);
        context->Unmap(staging.Get(), 0);
        ++read_slots;

        std::snprintf(line, sizeof(line), "VS constants [draw=%u shader=%llx slot=%u first=%u rows=%u available=%u]",
                      draw, static_cast<unsigned long long>(shader), slot, offsets[slot], row_count, available);
        reshade::log::message(reshade::log::level::info, line);
        for (UINT row = 0; row < row_count; ++row) {
            const auto& v = values[row];
            std::snprintf(line, sizeof(line), "VS c%u = %.9g %.9g %.9g %.9g",
                          row, double(v[0]), double(v[1]), double(v[2]), double(v[3]));
            reshade::log::message(reshade::log::level::info, line);
        }
    }
    return read_slots;
}

} // namespace trace_constants
