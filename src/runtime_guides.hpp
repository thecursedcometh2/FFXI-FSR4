#pragma once

#include "runtime_client.hpp"
#include "runtime_gpu_profile.hpp"
#include "trace_motion.hpp"

#include <cstdio>

namespace ffxi::runtime {

inline constexpr char guide_shader[] = R"hlsl(
#ifdef SCENE_ARRAY
Texture2DArray<float4> scene : register(t0);
#else
Texture2D<float4> scene : register(t0);
#endif
Texture2D<float> device_depth : register(t1);
SamplerState scene_sampler : register(s0);
RWTexture2D<float4> color_out : register(u0);
RWTexture2D<float> depth_out : register(u1);
RWTexture2D<float2> motion_out : register(u2);
cbuffer GuideConstants : register(b0)
{
    float4 projection;
    float4 viewport;
    float4 previous_from_current[3];
    float4 previous_projection;
    float4 previous_viewport;
    uint2 extent;
    float2 jitter;
    uint hardware_srgb;
    uint2 scene_extent;
};
float3 to_linear(float3 c)
{
    return lerp(c / 12.92, pow((c + 0.055) / 1.055, 2.4), step(0.04045, c));
}
[numthreads(8, 8, 1)]
void prepare(uint3 tid : SV_DispatchThreadID)
{
    if (any(tid.xy >= extent)) return;
    float2 uv = (float2(tid.xy) + 0.5) / float2(extent);
#ifdef SCENE_ARRAY
    float4 c = scene.SampleLevel(scene_sampler, float3(uv, 0), 0);
#else
    float4 c = scene.SampleLevel(scene_sampler, uv, 0);
#endif
    color_out[tid.xy] = float4(hardware_srgb ? c.rgb : to_linear(c.rgb), c.a);
    int2 sample_pixel = min(int2(uv * float2(scene_extent)), int2(scene_extent) - 1);
    float d = device_depth.Load(int3(sample_pixel, 0));
    depth_out[tid.xy] = d;
    float2 v = 0;
    float denominator = d + projection.z;
    if (d < 1.0 && denominator < 0.0)
    {
        // Depth belongs to the selected source texel. Reproject that ray,
        // then convert its displacement to Native AA pixels.
        float2 center = float2(sample_pixel) + 0.5 - jitter;
        float2 ndc = (center - viewport.xy) / viewport.zw * float2(2, -2) + float2(-1, 1);
        float z = -projection.w / denominator;
        float4 position = float4(ndc * (-z) / projection.xy, z, 1.0);
        float3 old_view = float3(dot(previous_from_current[0], position),
                                dot(previous_from_current[1], position),
                                dot(previous_from_current[2], position));
        if (old_view.z < 0.0)
        {
            float2 old_ndc = previous_projection.xy * old_view.xy / (-old_view.z);
            float2 old = previous_viewport.xy + (old_ndc * float2(0.5, -0.5) + 0.5) * previous_viewport.zw;
            v = clamp((old - center) * float2(extent) / float2(scene_extent), -65504.0, 65504.0);
        }
    }
    motion_out[tid.xy] = v;
}
Texture2D<float4> linear_result : register(t2);
RWTexture2D<float4> display_result : register(u3);
[numthreads(8, 8, 1)]
void encode(uint3 tid : SV_DispatchThreadID)
{
    uint width, height;
    display_result.GetDimensions(width, height);
    if (tid.x >= width || tid.y >= height) return;
    float4 c = saturate(linear_result.Load(int3(tid.xy, 0)));
    float3 rgb = lerp(12.92 * c.rgb, 1.055 * pow(c.rgb, 1.0 / 2.4) - 0.055, step(0.0031308, c.rgb));
    display_result[tid.xy] = float4(rgb, c.a);
}
)hlsl";

class Guides {
public:
    Guides(ID3D11Device* device, const Session& session, Extent scene_size, Extent size)
        : scene_extent_(scene_size), extent_(size)
    {
        require(device->CreateDeferredContext(0, &commands_), "Could not create private D3D11 guide context");
        prepare_ = compile(device, "prepare");
        encode_ = compile(device, "encode");
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampler.MaxAnisotropy = 1;
        require(device->CreateSamplerState(&sampler, &scene_sampler_), "Could not create the scene resampling sampler");

        constexpr std::array formats{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT,
                                     DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R8G8B8A8_TYPELESS};
        D3D11_UNORDERED_ACCESS_VIEW_DESC output_uav{};
        output_uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        output_uav.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        for (size_t i = 0; i < local_.size(); ++i) {
            if (i != output && session.use_shared_uavs() &&
                SUCCEEDED(device->CreateUnorderedAccessView(session.texture(static_cast<Texture>(i)), nullptr, &uavs_[i]))) {
                ++direct_inputs_;
                continue;
            }
            local_[i] = texture(device, extent_, formats[i], D3D11_BIND_UNORDERED_ACCESS |
                                 (i == output ? D3D11_BIND_SHADER_RESOURCE : 0));
            require(device->CreateUnorderedAccessView(local_[i].Get(), i == output ? &output_uav : nullptr, &uavs_[i]),
                    "Could not create guide UAV");
        }
        depth_ = texture(device, scene_extent_, DXGI_FORMAT_R24G8_TYPELESS, D3D11_BIND_SHADER_RESOURCE);
        D3D11_SHADER_RESOURCE_VIEW_DESC depth_desc{};
        depth_desc.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        depth_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        depth_desc.Texture2D.MipLevels = 1;
        require(device->CreateShaderResourceView(depth_.Get(), &depth_desc, &depth_view_), "Could not create depth SRV");
        require(device->CreateShaderResourceView(session.texture(output), nullptr, &linear_view_),
                "Could not read shared FSR output");
        create_display_views(device, false);

        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = sizeof(Parameters);
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        desc.Usage = D3D11_USAGE_DEFAULT;
        require(device->CreateBuffer(&desc, nullptr, &constants_), "Could not create guide constants");
    }

    unsigned direct_inputs() const { return direct_inputs_; }

    void prepare(ID3D11DeviceContext* immediate, const Session& session,
                 ID3D11ShaderResourceView* scene, ID3D11Resource* depth, const trace_motion::Camera& camera,
                 const trace_motion::Camera& previous, Vec2 jitter, const GuideProfile& profile)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC scene_desc{};
        scene->GetDesc(&scene_desc);
        const bool srgb = scene_desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        const bool array = scene_desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        const bool plain = scene_desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D;
        const auto mip = array ? scene_desc.Texture2DArray.MostDetailedMip :
                         plain ? scene_desc.Texture2D.MostDetailedMip : 0u;
        const auto slices = array ? scene_desc.Texture2DArray.ArraySize : plain ? 1u : 0u;
        if ((!srgb && scene_desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM) ||
            slices != 1 || mip != 0) {
            char error[160];
            std::snprintf(error, sizeof(error), "Unsupported scene color view (DXGI format=%u dimension=%u mip=%u slices=%u)",
                          static_cast<unsigned>(scene_desc.Format), static_cast<unsigned>(scene_desc.ViewDimension),
                          mip, slices);
            throw std::runtime_error(error);
        }
        ComPtr<ID3D11Texture2D> source_depth;
        if (!depth) throw std::runtime_error("Scene depth binding was not captured");
        if (FAILED(depth->QueryInterface(IID_PPV_ARGS(&source_depth))))
            throw std::runtime_error("Scene depth resource is not a D3D11 texture");
        D3D11_TEXTURE2D_DESC desc{};
        source_depth->GetDesc(&desc);
        if (desc.Width != scene_extent_.width || desc.Height != scene_extent_.height ||
            (desc.Format != DXGI_FORMAT_R24G8_TYPELESS && desc.Format != DXGI_FORMAT_D24_UNORM_S8_UINT) ||
            desc.SampleDesc.Count != 1 || desc.MipLevels != 1 || desc.ArraySize != 1) {
            char error[160];
            std::snprintf(error, sizeof(error),
                          "Unsupported scene depth texture (%ux%u DXGI format=%u samples=%u mips=%u slices=%u)",
                          desc.Width, desc.Height, static_cast<unsigned>(desc.Format), desc.SampleDesc.Count,
                          desc.MipLevels, desc.ArraySize);
            throw std::runtime_error(error);
        }

        if (array && !prepare_array_) {
            ComPtr<ID3D11Device> device;
            immediate->GetDevice(&device);
            const D3D_SHADER_MACRO array_view[]{{"SCENE_ARRAY", "1"}, {nullptr, nullptr}};
            prepare_array_ = compile(device.Get(), "prepare", array_view);
            create_display_views(device.Get(), true);
        }

        Parameters params{camera.projection, camera.viewport, {}, previous.projection,
                          previous.viewport, extent_, jitter, srgb ? 1u : 0u, scene_extent_};
        if (!trace_motion::relative_view(camera, previous, params.previous_from_current))
            throw std::runtime_error("Invalid relative camera transform");

        commands_->CopyResource(depth_.Get(), source_depth.Get());
        commands_->UpdateSubresource(constants_.Get(), 0, nullptr, &params, 0, 0);
        auto* bound_cb = constants_.Get();
        const std::array<ID3D11ShaderResourceView*, 2> inputs{scene, depth_view_.Get()};
        const std::array outputs{uavs_[0].Get(), uavs_[1].Get(), uavs_[2].Get()};
        auto* sampler = scene_sampler_.Get();
        commands_->CSSetShader(array ? prepare_array_.Get() : prepare_.Get(), nullptr, 0);
        commands_->CSSetConstantBuffers(0, 1, &bound_cb);
        commands_->CSSetShaderResources(0, 2, inputs.data());
        commands_->CSSetSamplers(0, 1, &sampler);
        commands_->CSSetUnorderedAccessViews(0, 3, outputs.data(), nullptr);
        dispatch();
        std::array<ID3D11UnorderedAccessView*, 3> unbound{};
        commands_->CSSetUnorderedAccessViews(0, 3, unbound.data(), nullptr);
        profile.mark(commands_.Get(), GuideProfile::copies_start);
        for (size_t i = color; i <= motion; ++i)
            if (local_[i]) commands_->CopyResource(session.texture(static_cast<Texture>(i)), local_[i].Get());
        execute(immediate);
        encoded_view_ = display_views_[array][srgb].Get();
    }

    ID3D11ShaderResourceView* encode(ID3D11DeviceContext* immediate)
    {
        auto* input = linear_view_.Get();
        auto* output_view = uavs_[output].Get();
        commands_->CSSetShader(encode_.Get(), nullptr, 0);
        commands_->CSSetShaderResources(2, 1, &input);
        commands_->CSSetUnorderedAccessViews(3, 1, &output_view, nullptr);
        dispatch();
        execute(immediate);
        return encoded_view_;
    }

private:
    template<class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    using Float4 = trace_motion::Float4;

    struct alignas(16) Parameters {
        Float4 projection, viewport;
        std::array<Float4, 3> previous_from_current;
        Float4 previous_projection, previous_viewport;
        Extent extent;
        Vec2 jitter;
        uint32_t hardware_srgb;
        Extent scene_extent;
        uint32_t padding{};
    };
    static_assert(offsetof(Parameters, hardware_srgb) == 128);
    static_assert(offsetof(Parameters, scene_extent) == 132);
    static_assert(sizeof(Parameters) == 144);

    static void require(HRESULT result, const char* message)
    {
        if (FAILED(result)) throw std::runtime_error(message);
    }

    void create_display_views(ID3D11Device* device, bool array)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
        if (array) {
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray = {0, 1, 0, 1};
        } else {
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            desc.Texture2D = {0, 1};
        }
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        require(device->CreateShaderResourceView(local_[output].Get(), &desc, &display_views_[array][0]),
                "Could not create UNORM output scene SRV");
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        require(device->CreateShaderResourceView(local_[output].Get(), &desc, &display_views_[array][1]),
                "Could not create sRGB output scene SRV");
    }

    static ComPtr<ID3D11ComputeShader> compile(ID3D11Device* device, const char* entry,
                                              const D3D_SHADER_MACRO* defines = nullptr)
    {
        ComPtr<ID3DBlob> bytecode, errors;
        if (FAILED(D3DCompile(guide_shader, sizeof(guide_shader) - 1, "FFXI temporal guides", defines, nullptr,
                              entry, "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &bytecode, &errors)))
            throw std::runtime_error(errors ? static_cast<const char*>(errors->GetBufferPointer())
                                            : "Could not compile guide compute shader");
        ComPtr<ID3D11ComputeShader> shader;
        require(device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader),
                "Could not create guide compute shader");
        return shader;
    }

    static ComPtr<ID3D11Texture2D> texture(ID3D11Device* device, Extent size, DXGI_FORMAT format, UINT flags)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = size.width;
        desc.Height = size.height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = format;
        desc.BindFlags = flags;
        ComPtr<ID3D11Texture2D> texture;
        require(device->CreateTexture2D(&desc, nullptr, &texture), "Could not allocate a private guide texture");
        return texture;
    }

    void dispatch() const { commands_->Dispatch((extent_.width + 7) / 8, (extent_.height + 7) / 8, 1); }

    void execute(ID3D11DeviceContext* immediate)
    {
        ComPtr<ID3D11CommandList> commands;
        require(commands_->FinishCommandList(FALSE, &commands), "Could not record guide work");
        immediate->ExecuteCommandList(commands.Get(), TRUE);
    }

    Extent scene_extent_, extent_;
    unsigned direct_inputs_{};
    ComPtr<ID3D11DeviceContext> commands_;
    ComPtr<ID3D11SamplerState> scene_sampler_;
    ComPtr<ID3D11ComputeShader> prepare_, prepare_array_, encode_;
    std::array<ComPtr<ID3D11Texture2D>, texture_count> local_;
    std::array<ComPtr<ID3D11UnorderedAccessView>, texture_count> uavs_;
    ComPtr<ID3D11Texture2D> depth_;
    ComPtr<ID3D11ShaderResourceView> depth_view_, linear_view_;
    std::array<std::array<ComPtr<ID3D11ShaderResourceView>, 2>, 2> display_views_;
    ID3D11ShaderResourceView* encoded_view_{};
    ComPtr<ID3D11Buffer> constants_;
};

} // namespace ffxi::runtime
