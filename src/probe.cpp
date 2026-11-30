#include "d3d.hpp"
#include "fsr.hpp"
#include "scene_shader.hpp"

#include <d3dcompiler.h>

#include <array>
#include <algorithm>
#include <charconv>
#include <cstring>
#include <memory>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <string_view>

namespace {

using namespace ffxi;
namespace fs = std::filesystem;

constexpr Extent size{960, 540};
constexpr float near_plane = .1f;
constexpr float far_plane = 100.f;
constexpr float fov = std::numbers::pi_v<float> / 3.f;
constexpr std::array formats{DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16G16_FLOAT};

struct Settings {
    Backend backend;
    Fallback fallback;
    float sharpness;
    bool debug;
};

std::string ascii(std::wstring_view wide)
{
    for (auto c : wide) if (c > 127) throw std::runtime_error("INI values must use ASCII");
    return {wide.begin(), wide.end()};
}

std::string setting(const fs::path& file, const wchar_t* section, const wchar_t* key, const wchar_t* fallback)
{
    wchar_t buffer[128]{};
    const auto length = GetPrivateProfileStringW(section, key, fallback, buffer,
                                                  static_cast<DWORD>(std::size(buffer)), file.c_str());
    if (length >= std::size(buffer) - 1) throw std::runtime_error("INI value is too long");
    return ascii({buffer, length});
}

Settings settings(const fs::path& file)
{
    if (!fs::is_regular_file(file)) throw std::runtime_error("probe.ini is missing");
    const auto backend = parse_backend(setting(file, L"General", L"Backend", L"Auto"));
    const auto mode = setting(file, L"General", L"Mode", L"NativeAA");
    const auto fallback = setting(file, L"General", L"Fallback", L"Original");
    const auto sharpness = setting(file, L"General", L"Sharpening", L"0.0");
    const auto debug = setting(file, L"Diagnostics", L"DebugView", L"Off");
    float amount{};
    const char* end = sharpness.data() + sharpness.size();
    const auto parsed = std::from_chars(sharpness.data(), end, amount);
    if (!backend || mode != "NativeAA" || (fallback != "Original" && fallback != "Error") ||
        parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(amount) ||
        amount < 0.f || amount > 1.f || (debug != "Off" && debug != "Fsr"))
        throw std::runtime_error("Invalid probe.ini value. See BUILDING.md.");
    return {*backend, fallback == "Error" ? Fallback::error : Fallback::original, amount, debug == "Fsr"};
}

ComPtr<ID3DBlob> shader(const char* entry, const char* profile)
{
    ComPtr<ID3DBlob> code, errors;
    const auto hr = D3DCompile(scene_shader, sizeof(scene_shader) - 1, "probe scene", nullptr, nullptr,
                               entry, profile, D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
    if (errors) std::cerr << static_cast<const char*>(errors->GetBufferPointer());
    check_hr(hr, "Compile scene shader");
    return code;
}

struct DrawConstants {
    Vec2 jitter;
    Vec2 current;
    Vec2 previous;
    Vec2 half_extent;
    float z;
    float near_clip;
    float far_clip;
    uint32_t material;
    Vec2 extent;
    float focal;
    float padding;
};

static_assert(sizeof(DrawConstants) == 16 * sizeof(uint32_t));

class Scene {
public:
    explicit Scene(ID3D12Device* device)
    {
        D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
        heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heap_desc.NumDescriptors = static_cast<UINT>(formats.size() + 1);
        check_hr(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap_)), "Create RTV heap");
        auto target = heap_->GetCPUDescriptorHandleForHeapStart();
        const auto stride = device->GetDescriptorHandleIncrementSize(heap_desc.Type);
        for (size_t i = 0; i < formats.size(); ++i) {
            inputs_[i] = texture(device, size, formats[i], D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                 D3D12_RESOURCE_STATE_RENDER_TARGET);
            device->CreateRenderTargetView(inputs_[i].Get(), nullptr, target);
            target.ptr += stride;
        }
        output = texture(device, size, formats[0],
                         D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                         D3D12_RESOURCE_STATE_RENDER_TARGET);
        output_rtv_ = target;
        device->CreateRenderTargetView(output.Get(), nullptr, output_rtv_);

        D3D12_ROOT_PARAMETER constants{};
        constants.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        constants.Constants.Num32BitValues = sizeof(DrawConstants) / sizeof(uint32_t);
        D3D12_ROOT_SIGNATURE_DESC root_desc{};
        root_desc.NumParameters = 1;
        root_desc.pParameters = &constants;
        ComPtr<ID3DBlob> serialized;
        check_hr(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr),
                 "Serialize scene root signature");
        check_hr(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                              IID_PPV_ARGS(&root_)), "Create scene root signature");
        const auto vs = shader("vs", "vs_5_0");
        const auto ps = shader("ps", "ps_5_0");
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
        pipeline.pRootSignature = root_.Get();
        pipeline.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        pipeline.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pipeline.RasterizerState.DepthClipEnable = TRUE;
        for (auto& blend : pipeline.BlendState.RenderTarget) {
            blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
            blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
            blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
            blend.LogicOp = D3D12_LOGIC_OP_NOOP;
            blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        }
        pipeline.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        pipeline.DepthStencilState.FrontFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                                                D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS};
        pipeline.DepthStencilState.BackFace = pipeline.DepthStencilState.FrontFace;
        pipeline.SampleMask = UINT_MAX;
        pipeline.SampleDesc.Count = 1;
        pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pipeline.NumRenderTargets = static_cast<UINT>(formats.size());
        std::copy(formats.begin(), formats.end(), pipeline.RTVFormats);
        check_hr(device->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(&pipeline_)), "Create scene pipeline");
    }

    std::array<DrawConstants, 2> draw(ID3D12GraphicsCommandList* list, Vec2 jitter, unsigned frame,
                                      unsigned total, bool cut)
    {
        const D3D12_VIEWPORT viewport{0, 0, float(size.width), float(size.height), 0, 1};
        const D3D12_RECT rect{0, 0, LONG(size.width), LONG(size.height)};
        const auto first_rtv = heap_->GetCPUDescriptorHandleForHeapStart();
        list->SetPipelineState(pipeline_.Get());
        list->SetGraphicsRootSignature(root_.Get());
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &rect);
        list->OMSetRenderTargets(static_cast<UINT>(formats.size()), &first_rtv, TRUE, nullptr);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        const auto motion_phase = [total](unsigned index) {
            const auto still_frames = std::min(total / 4, 8u);
            return index > still_frames ? index - still_frames : 0u;
        };
        const auto pan = [total, motion_phase](unsigned index) -> Vec2 {
            const float travel = .52f * std::sin(float(motion_phase(index)) * .11f);
            return {travel + (index >= total / 2 ? .72f : 0.f), travel * -.4f};
        };
        const unsigned previous = cut || frame == 0 ? frame : frame - 1;
        const Vec2 current_camera = pan(frame);
        const Vec2 previous_camera = pan(previous);
        DrawConstants draw{projection_offset(jitter, size), current_camera, previous_camera, {8.f, 6.f},
                           4.f, near_plane, far_plane, 0, {float(size.width), float(size.height)},
                           1.f / std::tan(fov * .5f), 0.f};
        list->SetGraphicsRoot32BitConstants(0, sizeof(draw) / 4, &draw, 0);
        list->DrawInstanced(6, 1, 0, 0);

        const auto background = draw;
        // A foreground plane with independent movement and depth, drawn in painter order.
        draw.z = 2.1f;
        draw.half_extent = {.36f, .24f};
        draw.material = 1;
        draw.current.x += .52f * std::sin(float(motion_phase(frame)) * .19f);
        draw.previous.x += .52f * std::sin(float(motion_phase(previous)) * .19f);
        list->SetGraphicsRoot32BitConstants(0, sizeof(draw) / 4, &draw, 0);
        list->DrawInstanced(6, 1, 0, 0);
        list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
        return {background, draw};
    }

    void clear_output(ID3D12GraphicsCommandList* list)
    {
        constexpr float sentinel[]{253.f / 255.f, 0.f, 251.f / 255.f, 1.f};
        list->ClearRenderTargetView(output_rtv_, sentinel, 0, nullptr);
    }

    ID3D12Resource* color() const { return inputs_[0].Get(); }
    ID3D12Resource* depth() const { return inputs_[1].Get(); }
    ID3D12Resource* motion() const { return inputs_[2].Get(); }

    ComPtr<ID3D12Resource> output;

private:
    std::array<ComPtr<ID3D12Resource>, formats.size()> inputs_;
    ComPtr<ID3D12DescriptorHeap> heap_;
    ComPtr<ID3D12RootSignature> root_;
    ComPtr<ID3D12PipelineState> pipeline_;
    D3D12_CPU_DESCRIPTOR_HANDLE output_rtv_{};
};

struct Inspection {
    uint64_t hash = 14695981039346656037ull;
    uint64_t untouched{};
    bool varied{};
};

std::ofstream open_ppm(const fs::path& filename)
{
    if (fs::exists(filename)) throw std::runtime_error("Capture would overwrite an existing file");
    std::ofstream file(filename, std::ios::binary);
    if (!file) throw std::runtime_error("Cannot open capture output");
    file << "P6\n" << size.width << ' ' << size.height << "\n255\n";
    return file;
}

Inspection inspect(Readback& readback, const fs::path& filename)
{
    Inspection result;
    std::ofstream file;
    if (!filename.empty()) file = open_ppm(filename);
    readback.read([&](const uint8_t* data, UINT stride) {
        for (unsigned y = 0; y < size.height; ++y) {
            for (unsigned x = 0; x < size.width; ++x) {
                const uint8_t* rgba = data + size_t(y) * stride + 4 * x;
                if (rgba[0] == 253 && rgba[1] == 0 && rgba[2] == 251) ++result.untouched;
                for (unsigned c = 0; c < 3; ++c) {
                    result.varied |= rgba[c] != data[c];
                    result.hash = (result.hash ^ rgba[c]) * 1099511628211ull;
                }
                if (file.is_open()) file.write(reinterpret_cast<const char*>(rgba), 3);
            }
        }
    });
    if (file.is_open()) {
        file.close();
        if (!file) throw std::runtime_error("Cannot write capture output");
    }
    return result;
}

float half_float(uint16_t value)
{
    const int exponent = (value >> 10) & 31;
    const int fraction = value & 1023;
    if (exponent == 31) throw std::runtime_error("Non-finite motion guide pixel");
    const float magnitude = exponent == 0 ? std::ldexp(float(fraction), -24)
                                         : std::ldexp(float(fraction + 1024), exponent - 25);
    return value & 0x8000 ? -magnitude : magnitude;
}

uint8_t intensity(float value)
{
    return static_cast<uint8_t>(std::clamp(value, 0.f, 1.f) * 255.f + .5f);
}

void inspect_guides(Readback& depth, Readback& motion, const fs::path& directory,
                    const std::string& frame, const std::array<DrawConstants, 2>& draws)
{
    auto depth_file = open_ppm(directory / ("depth-" + frame + ".ppm"));
    auto motion_file = open_ppm(directory / ("motion-" + frame + ".ppm"));
    const auto& foreground = draws[1];
    const float center_x = (foreground.current.x * foreground.focal / foreground.z *
                            float(size.height) / float(size.width) + foreground.jitter.x + 1.f) * .5f;
    const float center_y = (1.f - foreground.current.y * foreground.focal / foreground.z -
                            foreground.jitter.y) * .5f;
    const auto x_center = static_cast<unsigned>(center_x * float(size.width));
    const auto y_center = static_cast<unsigned>(center_y * float(size.height));
    if (x_center >= size.width || y_center >= size.height)
        throw std::runtime_error("Expected foreground center outside guide extent");

    depth.read([&](const uint8_t* data, UINT stride) {
        for (unsigned y = 0; y < size.height; ++y) {
            for (unsigned x = 0; x < size.width; ++x) {
                float z_buffer;
                std::memcpy(&z_buffer, data + size_t(y) * stride + 4 * x, sizeof(z_buffer));
                const float z = near_plane * far_plane / (far_plane - z_buffer * (far_plane - near_plane));
                if (!std::isfinite(z) || z_buffer < 0.f || z_buffer > 1.f)
                    throw std::runtime_error("Invalid scene depth guide pixel");
                if ((x == 0 && y == 0 && std::abs(z - draws[0].z) > .005f) ||
                    (x == x_center && y == y_center && std::abs(z - foreground.z) > .005f))
                    throw std::runtime_error("Guide depth differs from the known scene geometry");
                const auto shade = intensity((z - 1.f) / 5.f);
                const uint8_t rgb[]{shade, shade, shade};
                depth_file.write(reinterpret_cast<const char*>(rgb), sizeof(rgb));
            }
        }
    });
    motion.read([&](const uint8_t* data, UINT stride) {
        for (unsigned y = 0; y < size.height; ++y) {
            for (unsigned x = 0; x < size.width; ++x) {
                uint16_t pixel[2];
                std::memcpy(pixel, data + size_t(y) * stride + 4 * x, sizeof(pixel));
                const Vec2 actual{half_float(pixel[0]), half_float(pixel[1])};
                const bool corner = x == 0 && y == 0;
                if (corner || (x == x_center && y == y_center)) {
                    const auto& draw = draws[corner ? 0 : 1];
                    const float scale = draw.focal / draw.z;
                    const float aspect_scale = float(size.height) / float(size.width);
                    const auto expected = motion_pixels(
                        {draw.current.x * scale * aspect_scale, draw.current.y * scale},
                        {draw.previous.x * scale * aspect_scale, draw.previous.y * scale}, size);
                    if (std::abs(actual.x - expected.x) > .03f || std::abs(actual.y - expected.y) > .03f)
                        throw std::runtime_error("Motion guide does not point from current to previous pixels");
                }
                const uint8_t rgb[]{intensity(.5f + actual.x / 64.f), intensity(.5f + actual.y / 64.f), 128};
                motion_file.write(reinterpret_cast<const char*>(rgb), sizeof(rgb));
            }
        }
    });
    depth_file.close();
    motion_file.close();
    if (!depth_file || !motion_file) throw std::runtime_error("Cannot write guide images");
}

void copy_guide(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, Readback& readback)
{
    transition(list, resource, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    readback.copy(list, resource);
    transition(list, resource, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
}

void run(ID3D12Device* device, const Settings& config, const fs::path& runtime,
         const fs::path& captures, unsigned frames, bool guides, Backend& effective)
{
    Scene scene(device);
    Readback readback(device, scene.output.Get());
    Commands commands(device);
    std::optional<Readback> depth_guide, motion_guide;
    if (guides) {
        depth_guide.emplace(device, scene.depth());
        motion_guide.emplace(device, scene.motion());
    }
    std::unique_ptr<Fsr> fsr;
    effective = Backend::off;
    if (config.backend != Backend::off) {
        fsr = std::make_unique<Fsr>(runtime, device, size, config.backend, config.debug);
        effective = fsr->effective();
    }

    if (!captures.empty()) fs::create_directories(captures);
    std::cout << (fsr ? "Running AMD Native AA" : "Running original rasterized scene") << '\n';
    uint64_t prior_hash{};
    bool changed{};
    for (unsigned i = 0; i < frames; ++i) {
        const bool cut = i == frames / 2;
        const auto sample = static_cast<int32_t>(i >= frames / 2 ? i - frames / 2 : i);
        Frame frame{i, 1, size, size, fsr ? fsr->jitter(sample) : Vec2{}, 1000.f / 60.f, cut};
        commands.begin();
        auto* list = commands.list.Get();
        const auto draws = scene.draw(list, frame.jitter, i, frames, cut);
        ID3D12Resource* result = scene.color();
        if (fsr) {
            for (auto* resource : {scene.color(), scene.depth(), scene.motion()})
                transition(list, resource, D3D12_RESOURCE_STATE_RENDER_TARGET,
                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            scene.clear_output(list);
            transition(list, scene.output.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            fsr->record(list, {scene.color(), scene.depth(), scene.motion(), scene.output.Get()}, frame,
                        near_plane, far_plane, fov, config.sharpness);
            result = scene.output.Get();
            transition(list, result, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            for (auto* resource : {scene.color(), scene.depth(), scene.motion()})
                transition(list, resource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                           D3D12_RESOURCE_STATE_RENDER_TARGET);
        } else {
            transition(list, result, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        }
        readback.copy(list, result);
        transition(list, result, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (guides) {
            copy_guide(list, scene.depth(), *depth_guide);
            copy_guide(list, scene.motion(), *motion_guide);
        }
        commands.execute();
        commands.drain();

        const auto serial = std::to_string(10000 + i).substr(1);
        const auto filename = captures.empty() ? fs::path{} : captures / ("frame-" + serial + ".ppm");
        if (guides) inspect_guides(*depth_guide, *motion_guide, captures, serial, draws);
        const auto output = inspect(readback, filename);
        if (!output.varied || output.untouched != 0) {
            const auto error = "Output pixel verification failed on frame " + std::to_string(i);
            if (fsr) throw FsrFailure(error);
            throw std::runtime_error(error);
        }
        if (i > 0) changed |= output.hash != prior_hash;
        prior_hash = output.hash;
        if (fsr) fsr->completed(frame);
        if (i == 0 || cut || i + 1 == frames)
            std::cout << "frame " << i << ", jitter " << frame.jitter.x << ',' << frame.jitter.y
                      << ", reset " << (fsr && (i == 0 || cut)) << ", hash " << std::hex << output.hash
                      << std::dec << '\n';
    }
    if (!changed) {
        if (fsr) throw FsrFailure("Output did not change during camera motion");
        throw std::runtime_error("Original output did not change during camera motion");
    }
    std::cout << "Readback checks passed for " << frames << " frames\n";
}

unsigned number(std::string_view text, unsigned max)
{
    unsigned result{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || result > max)
        throw std::runtime_error("Invalid command-line number");
    return result;
}

} // namespace

void interop_probe(const fs::path& peer, ID3D12Device* device);

int main(int argc, char** argv)
{
    try {
        unsigned frames = 48;
        unsigned adapter_number = 0;
        bool interop = false;
        bool guides = false;
        bool shaders_only = false;
        fs::path capture_path;
        fs::path peer;
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--check-shaders") shaders_only = true;
            else if (arg == "--interop") interop = true;
            else if (arg == "--guides") guides = true;
            else if (arg == "--frames" && i + 1 < argc) frames = number(argv[++i], 1000);
            else if (arg == "--adapter" && i + 1 < argc) adapter_number = number(argv[++i], 32);
            else if (arg == "--peer" && i + 1 < argc) peer = argv[++i];
            else if (arg == "--capture" && i + 1 < argc) capture_path = argv[++i];
            else throw std::runtime_error("Usage: ffxi-fsr-probe [--check-shaders] [--adapter N] [--frames 4..1000] [--capture DIRECTORY [--guides]] [--interop [--peer PATH]]");
        }
        if (shaders_only) {
            shader("vs", "vs_5_0");
            shader("ps", "ps_5_0");
            std::cout << "Compiled both standalone raster shaders\n";
            return 0;
        }
        if (guides && (interop || capture_path.empty()))
            throw std::runtime_error("--guides requires --capture in raster probe mode");
        if (frames < 4) throw std::runtime_error("At least four frames are required");

        wchar_t path[32768]{};
        const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
        if (length == 0 || length >= std::size(path)) throw std::runtime_error("Could not locate executable directory");
        const auto directory = fs::path(path).parent_path();
        auto adapter = hardware_adapter(adapter_number);
        ComPtr<ID3D12Device> device;
        check_hr(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "Create D3D12 device");
        if (interop) {
            if (peer.empty()) peer = directory.parent_path() / "trace" / "ffxi-share-client.exe";
            interop_probe(fs::absolute(peer), device.Get());
            return 0;
        }

        auto config = settings(directory / "probe.ini");
        const auto runtime = directory / "amd_fidelityfx_loader_dx12.dll";
        Backend effective{};
        try {
            run(device.Get(), config, runtime, capture_path, frames, guides, effective);
            return 0;
        } catch (const FsrFailure& error) {
            std::cerr << "AMD run failed: " << error.what() << '\n';
            if (config.backend == Backend::automatic && effective == Backend::fsr4) {
                config.backend = Backend::fsr31;
                std::cerr << "Retrying with FSR 3.1.\n";
                try {
                    const auto retry = capture_path.empty() ? fs::path{} : capture_path / "fsr31-retry";
                    run(device.Get(), config, runtime, retry, frames, guides, effective);
                    return 0;
                } catch (const FsrFailure& retry_error) {
                    std::cerr << "FSR 3.1 retry failed: " << retry_error.what() << '\n';
                }
            }
            if (config.backend == Backend::off || config.fallback == Fallback::error) return 1;
            std::cerr << "Falling back to original rendering.\n";
            config.backend = Backend::off;
            const auto original = capture_path.empty() ? fs::path{} : capture_path / "original-fallback";
            run(device.Get(), config, runtime, original, frames, guides, effective);
            return 3;
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
