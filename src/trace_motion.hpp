#pragma once

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

namespace trace_motion {

using Float4 = std::array<float, 4>;

struct Camera {
    std::array<Float4, 3> view{};
    Float4 projection{}; // x/y scale, z coefficient, z offset
    Float4 viewport{};   // left, top, width, height

    bool valid() const
    {
        for (const auto& row : view)
            for (float value : row)
                if (!std::isfinite(value)) return false;
        for (float value : projection)
            if (!std::isfinite(value)) return false;
        for (float value : viewport)
            if (!std::isfinite(value)) return false;
        return projection[0] > 0.f && projection[1] > 0.f && projection[3] < 0.f &&
               viewport[2] > 0.f && viewport[3] > 0.f;
    }
};

inline constexpr char shader[] = R"hlsl(
Texture2D<float> device_depth : register(t0);
RWTexture2D<float2> vectors : register(u0);
cbuffer Motion : register(b0)
{
    float4 current_projection;
    float4 current_viewport;
    float4 previous_from_current[3];
    float4 previous_projection;
    float4 previous_viewport;
    uint2 extent;
    uint2 grid;
};

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (any(tid.xy >= grid)) return;
    uint2 sample_pixel = tid.xy * extent / grid;
    float2 center = float2(sample_pixel) + 0.5;
    float depth = device_depth.Load(int3(sample_pixel, 0));
    float2 ndc = (center - current_viewport.xy) / current_viewport.zw * float2(2, -2) + float2(-1, 1);
    float denominator = depth + current_projection.z;
    const float invalid = asfloat(0x7fc00000);
    if (depth >= 1.0 || denominator >= 0.0)
    {
        vectors[tid.xy] = float2(invalid, invalid);
        return;
    }

    float z = -current_projection.w / denominator;
    float3 view_pos = float3(ndc * (-z) / current_projection.xy, z);
    float4 homogeneous = float4(view_pos, 1.0);
    float3 previous = float3(dot(previous_from_current[0], homogeneous),
                             dot(previous_from_current[1], homogeneous),
                             dot(previous_from_current[2], homogeneous));
    if (previous.z >= 0.0)
    {
        vectors[tid.xy] = float2(invalid, invalid);
        return;
    }

    float2 old_ndc = previous_projection.xy * previous.xy / (-previous.z);
    float2 old_center = previous_viewport.xy + (old_ndc * float2(0.5, -0.5) + 0.5) * previous_viewport.zw;
    vectors[tid.xy] = old_center - center;
}
)hlsl";

struct Inputs {
    Float4 current_projection;
    Float4 current_viewport;
    std::array<Float4, 3> previous_from_current;
    Float4 previous_projection;
    Float4 previous_viewport;
    UINT width;
    UINT height;
    UINT grid_width;
    UINT grid_height;
};
static_assert(sizeof(Camera) == 80);
static_assert(sizeof(Inputs) == 128);

// Compose the relative view in double precision to avoid subtracting two
// large world-space translations in the shader.
inline bool relative_view(const Camera& current, const Camera& previous, std::array<Float4, 3>& relative)
{
    std::array<std::array<double, 3>, 3> cofactor_columns{};
    for (size_t c = 0; c < 3; ++c) {
        const auto& a = current.view[(c + 1) % 3];
        const auto& b = current.view[(c + 2) % 3];
        for (size_t i = 0; i < 3; ++i) {
            const size_t j = (i + 1) % 3;
            const size_t k = (i + 2) % 3;
            cofactor_columns[c][i] = double(a[j]) * b[k] - double(a[k]) * b[j];
        }
    }
    double determinant = 0.0;
    for (size_t i = 0; i < 3; ++i) determinant += current.view[0][i] * cofactor_columns[0][i];
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-6) return false;

    for (size_t r = 0; r < 3; ++r) {
        double offset = previous.view[r][3];
        for (size_t c = 0; c < 3; ++c) {
            double coefficient = 0.0;
            for (size_t i = 0; i < 3; ++i) coefficient += previous.view[r][i] * cofactor_columns[c][i];
            coefficient /= determinant;
            relative[r][c] = static_cast<float>(coefficient);
            offset -= coefficient * current.view[c][3];
        }
        relative[r][3] = static_cast<float>(offset);
    }
    return true;
}

// Run on a deferred context and restore the game's immediate-context state.
// The capture is a one-shot readback for comparison with the offline result.
inline const char* save(ID3D11DeviceContext* context, ID3D11Resource* depth,
                        const Camera& current, const Camera& previous, uint64_t stamp) noexcept
{
    using Microsoft::WRL::ComPtr;
    if (!depth || !current.valid() || !previous.valid()) return "missing supported depth or camera";
    try {
        ComPtr<ID3D11Texture2D> scene_depth;
        if (FAILED(depth->QueryInterface(IID_PPV_ARGS(&scene_depth)))) return "scene depth is not a texture";
        D3D11_TEXTURE2D_DESC desc{};
        scene_depth->GetDesc(&desc);
        if ((desc.Format != DXGI_FORMAT_R24G8_TYPELESS && desc.Format != DXGI_FORMAT_D24_UNORM_S8_UINT) ||
            desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.MipLevels != 1) return "unsupported depth format";

        const UINT divisor = std::max(768u, std::max(desc.Width, desc.Height));
        Inputs inputs{current.projection, current.viewport, {}, previous.projection, previous.viewport,
                      desc.Width, desc.Height, std::max(1u, desc.Width * 768u / divisor),
                      std::max(1u, desc.Height * 768u / divisor)};
        if (!relative_view(current, previous, inputs.previous_from_current)) return "invalid relative camera transform";

        ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        ComPtr<ID3D11DeviceContext> deferred;
        if (FAILED(device->CreateDeferredContext(0, &deferred))) return "could not create deferred context";
        ComPtr<ID3DBlob> bytecode, errors;
        if (FAILED(D3DCompile(shader, sizeof(shader) - 1, "camera reprojection", nullptr, nullptr,
                              "main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &bytecode, &errors))) {
            if (errors) reshade::log::message(reshade::log::level::warning, static_cast<const char*>(errors->GetBufferPointer()));
            return "motion shader compilation failed";
        }
        ComPtr<ID3D11ComputeShader> compute;
        if (FAILED(device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(),
                                               nullptr, &compute))) return "could not create compute shader";

        desc.Format = DXGI_FORMAT_R24G8_TYPELESS;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = desc.CPUAccessFlags = 0;
        ComPtr<ID3D11Texture2D> readable_depth;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &readable_depth))) return "could not allocate readable depth";
        D3D11_SHADER_RESOURCE_VIEW_DESC view_desc{};
        view_desc.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        view_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        view_desc.Texture2D.MipLevels = 1;
        ComPtr<ID3D11ShaderResourceView> srv;
        if (FAILED(device->CreateShaderResourceView(readable_depth.Get(), &view_desc, &srv))) return "could not open depth SRV";

        desc.Width = inputs.grid_width;
        desc.Height = inputs.grid_height;
        desc.Format = DXGI_FORMAT_R32G32_FLOAT;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        ComPtr<ID3D11Texture2D> result;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &result))) return "could not allocate vector texture";
        ComPtr<ID3D11UnorderedAccessView> uav;
        if (FAILED(device->CreateUnorderedAccessView(result.Get(), nullptr, &uav))) return "could not open vector UAV";
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return "could not allocate vector readback";

        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(Inputs);
        buffer.Usage = D3D11_USAGE_IMMUTABLE;
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        const D3D11_SUBRESOURCE_DATA initial{&inputs, 0, 0};
        ComPtr<ID3D11Buffer> constants;
        if (FAILED(device->CreateBuffer(&buffer, &initial, &constants))) return "could not allocate motion constants";

        deferred->CopyResource(readable_depth.Get(), scene_depth.Get());
        auto* bound_srv = srv.Get();
        auto* bound_uav = uav.Get();
        auto* bound_cb = constants.Get();
        deferred->CSSetShader(compute.Get(), nullptr, 0);
        deferred->CSSetShaderResources(0, 1, &bound_srv);
        deferred->CSSetUnorderedAccessViews(0, 1, &bound_uav, nullptr);
        deferred->CSSetConstantBuffers(0, 1, &bound_cb);
        deferred->Dispatch((inputs.grid_width + 7) / 8, (inputs.grid_height + 7) / 8, 1);
        bound_uav = nullptr;
        deferred->CSSetUnorderedAccessViews(0, 1, &bound_uav, nullptr);
        deferred->CopyResource(staging.Get(), result.Get());
        ComPtr<ID3D11CommandList> commands;
        if (FAILED(deferred->FinishCommandList(FALSE, &commands))) return "could not record vector dispatch";

        wchar_t temp[MAX_PATH]{};
        const auto len = GetTempPathW(MAX_PATH, temp);
        if (!len || len >= MAX_PATH) return "could not find temporary directory";
        const auto path = std::wstring(temp) + L"ffxi-trace-" + std::to_wstring(GetCurrentProcessId()) +
                          L"-" + std::to_wstring(stamp) + L"-camera-motion.bin";
        context->ExecuteCommandList(commands.Get(), TRUE);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return "could not read vector output";

        const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
        bool ok = file != INVALID_HANDLE_VALUE;
        if (ok) {
            const auto write = [file](const void* data, DWORD length) {
                DWORD written{};
                return WriteFile(file, data, length, &written, nullptr) && written == length;
            };
            const std::array<uint32_t, 5> header{0x314d5846u, inputs.width, inputs.height,
                                                 inputs.grid_width, inputs.grid_height};
            ok = write(header.data(), static_cast<DWORD>(sizeof(header)));
            for (UINT y = 0; y < inputs.grid_height && ok; ++y) {
                const auto* row = static_cast<const uint8_t*>(mapped.pData) +
                                  static_cast<size_t>(y) * mapped.RowPitch;
                ok = write(row, inputs.grid_width * 8u);
            }
            CloseHandle(file);
            if (!ok) DeleteFileW(path.c_str());
        }
        context->Unmap(staging.Get(), 0);
        return ok ? nullptr : "could not write vector file";
    } catch (...) {
        return "unexpected motion capture error";
    }
}

} // namespace trace_motion
