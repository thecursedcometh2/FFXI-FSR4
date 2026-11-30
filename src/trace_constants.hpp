#pragma once

#include "trace_motion.hpp"

#include <d3d11_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace trace_constants {

inline unsigned log_vertex(ID3D11DeviceContext* context, uint64_t shader, unsigned draw, trace_motion::Camera* camera = nullptr)
{
    using Microsoft::WRL::ComPtr;
    const bool camera_only = camera != nullptr;
    constexpr UINT slots = 4;
    constexpr UINT primary_rows = 128;
    constexpr UINT other_rows = 32;
    std::array<ID3D11Buffer*, slots> bound{};
    std::array<UINT, slots> offsets{}, counts{};
    const UINT slot_count = camera_only ? 1u : slots;
    ComPtr<ID3D11DeviceContext1> context1;
    if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
        context1->VSGetConstantBuffers1(0, slot_count, bound.data(), offsets.data(), counts.data());
    } else {
        context->VSGetConstantBuffers(0, slot_count, bound.data());
        counts.fill(D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT);
    }

    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    char line[256];
    unsigned read_slots = 0;
    for (UINT slot = 0; slot < slot_count; ++slot) {
        ComPtr<ID3D11Buffer> source;
        source.Attach(bound[slot]);
        if (!source) continue;

        D3D11_BUFFER_DESC desc{};
        source->GetDesc(&desc);
        const UINT total = desc.ByteWidth / 16u;
        if (offsets[slot] >= total || desc.ByteWidth > 1024u * 1024u) continue;
        const UINT available = std::min(total - offsets[slot], counts[slot]);
        const UINT first_row = camera_only ? 23u : 0u;
        if (available <= first_row || (camera_only && available < 39)) continue;
        const UINT row_count = std::min(camera_only ? 16u : (slot == 0 ? primary_rows : other_rows),
                                        available - first_row);
        const auto usage = static_cast<unsigned>(desc.Usage);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Buffer> staging;
        if (FAILED(device->CreateBuffer(&desc, nullptr, &staging))) continue;
        context->CopyResource(staging.Get(), source.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) continue;

        const auto* data = static_cast<const unsigned char*>(mapped.pData) + (offsets[slot] + first_row) * 16u;
        std::array<std::array<float, 4>, primary_rows> values{};
        std::memcpy(values.data(), data, static_cast<size_t>(row_count) * 16u);
        context->Unmap(staging.Get(), 0);
        if (camera_only) {
            // Skip rotation-only sky draws and layouts that do not match the
            // perspective transform observed in the world capture.
            const auto& translation = values[7];
            const auto& projection_w = values[15];
            if ((translation[0] == 0.f && translation[1] == 0.f && translation[2] == 0.f) ||
                projection_w != std::array<float, 4>{0.f, 0.f, -1.f, 0.f}) continue;
            std::copy_n(values.begin(), 3, camera->view.begin());
            camera->projection = {values[12][0], values[13][1], values[14][2], values[14][3]};
        }
        ++read_slots;

        std::snprintf(line, sizeof(line), "VS constants [draw=%u shader=%llx slot=%u first=%u rows=%u available=%u usage=%u]",
                      draw, static_cast<unsigned long long>(shader), slot, offsets[slot] + first_row, row_count, available, usage);
        reshade::log::message(reshade::log::level::info, line);
        for (UINT row = 0; row < row_count; ++row) {
            const auto& v = values[row];
            std::snprintf(line, sizeof(line), "VS c%u = %.9g %.9g %.9g %.9g",
                          row + first_row, double(v[0]), double(v[1]), double(v[2]), double(v[3]));
            reshade::log::message(reshade::log::level::info, line);
        }
    }
    return read_slots;
}

} // namespace trace_constants
