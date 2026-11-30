#include "fsr.hpp"

#include <api/include/dx12/ffx_api_dx12.h>
#include <upscalers/include/ffx_upscale.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace ffxi {
namespace {

template<class Function>
Function load(HMODULE library, const char* name)
{
    const auto address = GetProcAddress(library, name);
    if (!address) throw FsrFailure(std::string("Missing AMD API export: ") + name);
    static_assert(sizeof(address) == sizeof(Function));
    Function result;
    std::memcpy(&result, &address, sizeof(result));
    return result;
}

void check(ffxReturnCode_t code, const char* operation)
{
    if (code != FFX_API_RETURN_OK)
        throw FsrFailure(std::string(operation) + " returned AMD error " + std::to_string(code));
}

void message(uint32_t type, const wchar_t* text)
{
    if (text) std::fprintf(stderr, "AMD FSR (%u): %ls\n", type, text);
}

bool matches(ID3D12Resource* resource, Extent extent, DXGI_FORMAT format,
             D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
{
    if (!resource) return false;
    const auto desc = resource->GetDesc();
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
           desc.Width == extent.width && desc.Height == extent.height &&
           desc.DepthOrArraySize == 1 && desc.MipLevels == 1 && desc.SampleDesc.Count == 1 &&
           desc.Format == format && (desc.Flags & flags) == flags;
}

} // namespace

Fsr::Fsr(const std::filesystem::path& dll, ID3D12Device* device, Extent size,
         Backend requested, bool debug_view) : size_(size), debug_(debug_view)
{
    try {
        module_ = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module_) throw FsrFailure("AMD loader DLL unavailable, Win32 error " + std::to_string(GetLastError()));
        create_ = load<PfnFfxCreateContext>(module_, "ffxCreateContext");
        destroy_ = load<PfnFfxDestroyContext>(module_, "ffxDestroyContext");
        query_ = load<PfnFfxQuery>(module_, "ffxQuery");
        dispatch_ = load<PfnFfxDispatch>(module_, "ffxDispatch");

        uint64_t count = 0;
        ffxQueryDescGetVersions versions{};
        versions.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
        versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        versions.device = device;
        versions.outputCount = &count;
        check(query_(nullptr, &versions.header), "Enumerate AMD provider count");
        if (count == 0 || count > 128) throw FsrFailure("No usable AMD provider list");

        std::vector<uint64_t> ids(static_cast<size_t>(count));
        std::vector<const char*> names(static_cast<size_t>(count));
        versions.versionIds = ids.data();
        versions.versionNames = names.data();
        check(query_(nullptr, &versions.header), "Enumerate AMD providers");
        if (count > ids.size()) throw FsrFailure("AMD provider list changed during enumeration");

        const std::array preference{Backend::fsr4, Backend::fsr31};
        for (const auto family : preference) {
            if (requested != Backend::automatic && requested != family) continue;
            if (requested == Backend::automatic && family == Backend::fsr4 && create(device, size, family, 0))
                break;
            for (size_t i = 0; i < count; ++i) {
                if (ids[i] && names[i] && classify_provider(names[i]) == family &&
                    create(device, size, family, ids[i]))
                    break;
            }
            if (context_) break;
        }
        if (!context_) throw FsrFailure("Requested FSR implementation did not create a verifiable context");

    } catch (...) {
        close();
        throw;
    }
}

bool Fsr::create(ID3D12Device* device, Extent size, Backend requested, uint64_t version)
{
    ffxOverrideVersion override_desc{{FFX_API_DESC_TYPE_OVERRIDE_VERSION, nullptr}, version};
    ffxCreateContextDescUpscaleVersion header_version{
        {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION, version ? &override_desc.header : nullptr},
        FFX_UPSCALER_VERSION};
    ffxCreateBackendDX12Desc backend{{FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12, &header_version.header}, device};
    ffxCreateContextDescUpscale desc{};
    desc.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &backend.header};
    desc.maxRenderSize = desc.maxUpscaleSize = {size.width, size.height};
    desc.flags = FFX_UPSCALE_ENABLE_AUTO_EXPOSURE | FFX_UPSCALE_ENABLE_DEBUG_CHECKING;
    if (debug_) desc.flags |= FFX_UPSCALE_ENABLE_DEBUG_VISUALIZATION;
    desc.fpMessage = message;

    auto result = create_(&context_, &desc.header, nullptr);
    if (result == FFX_API_RETURN_OK && context_) {
        ffxQueryGetProviderVersion effective{};
        effective.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        result = query_(&context_, &effective.header);
        if (result == FFX_API_RETURN_OK && effective.versionId && effective.versionName &&
            classify_provider(effective.versionName) == requested && (!version || effective.versionId == version)) {
            ffxCreateBackendDX12Desc query_backend{{FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12, nullptr}, device};
            ffxOverrideVersion query_version{{FFX_API_DESC_TYPE_OVERRIDE_VERSION, &query_backend.header},
                                             effective.versionId};
            ffxQueryDescUpscaleGetRenderResolutionFromQualityMode native{};
            native.header = {FFX_API_QUERY_DESC_TYPE_UPSCALE_GETRENDERRESOLUTIONFROMQUALITYMODE, &query_version.header};
            native.qualityMode = FFX_UPSCALE_QUALITY_MODE_NATIVEAA;
            native.displayWidth = size.width;
            native.displayHeight = size.height;
            Extent render{};
            native.pOutRenderWidth = &render.width;
            native.pOutRenderHeight = &render.height;
            const auto resolution = query_(nullptr, &native.header);

            ffxQueryDescUpscaleGetJitterPhaseCount phases{};
            phases.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT;
            phases.renderWidth = size.width;
            phases.displayWidth = size.width;
            phases_ = 0;
            phases.pOutPhaseCount = &phases_;
            const auto jitter = query_(&context_, &phases.header);
            if (resolution == FFX_API_RETURN_OK && render == size &&
                jitter == FFX_API_RETURN_OK && phases_ > 0) {
                effective_ = requested;
                std::cout << "Effective AMD provider: " << effective.versionName << " (" << effective.versionId
                          << ")\nNative AA " << size.width << 'x' << size.height << ", jitter phases " << phases_ << '\n';
                return true;
            }
            std::cerr << "AMD Native AA verification failed (resolution status " << resolution
                      << ", jitter status " << jitter << ")\n";
        } else {
            std::cerr << "AMD provider did not match requested family/version ("
                      << (effective.versionName ? effective.versionName : "unknown") << ")\n";
        }
    } else {
        std::cerr << "AMD context creation returned " << result << " for provider id " << version << '\n';
    }
    if (context_) check(destroy_(&context_, nullptr), "Release rejected AMD context");
    context_ = nullptr;
    return false;
}

Fsr::~Fsr() { close(); }

void Fsr::close() noexcept
{
    if (context_) {
        const auto result = destroy_(&context_, nullptr);
        if (result != FFX_API_RETURN_OK) std::fprintf(stderr, "AMD context cleanup failed: %u\n", result);
        context_ = nullptr;
    }
    if (module_) {
        FreeLibrary(module_);
        module_ = nullptr;
    }
}

Vec2 Fsr::jitter(int32_t index)
{
    Vec2 result{};
    ffxQueryDescUpscaleGetJitterOffset offset{};
    offset.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTEROFFSET;
    offset.index = index % phases_;
    offset.phaseCount = phases_;
    offset.pOutX = &result.x;
    offset.pOutY = &result.y;
    check(query_(&context_, &offset.header), "Query AMD jitter offset");
    return result;
}

void Fsr::record(ID3D12GraphicsCommandList* list, Inputs inputs, const Frame& frame,
                 float near_plane, float far_plane, float vertical_fov, float sharpness)
{
    const auto format = inputs.color ? inputs.color->GetDesc().Format : DXGI_FORMAT_UNKNOWN;
    if (!valid_native_frame(frame) || frame.input != size_ ||
        (format != DXGI_FORMAT_R8G8B8A8_UNORM && format != DXGI_FORMAT_R16G16B16A16_FLOAT) ||
        !matches(inputs.color, size_, format) ||
        !matches(inputs.depth, size_, DXGI_FORMAT_R32_FLOAT) ||
        !matches(inputs.motion, size_, DXGI_FORMAT_R16G16_FLOAT) ||
        !matches(inputs.output, size_, format, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) ||
        inputs.color == inputs.output)
        throw std::runtime_error("Resources violate the Native AA frame contract");

    ffxDispatchDescUpscale desc{};
    desc.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    desc.commandList = list;
    desc.color = ffxApiGetResourceDX12(inputs.color);
    desc.depth = ffxApiGetResourceDX12(inputs.depth);
    desc.motionVectors = ffxApiGetResourceDX12(inputs.motion);
    desc.output = ffxApiGetResourceDX12(inputs.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    desc.jitterOffset = {frame.jitter.x, frame.jitter.y};
    desc.motionVectorScale = {1.f, 1.f};
    desc.renderSize = desc.upscaleSize = {size_.width, size_.height};
    desc.enableSharpening = sharpness > 0.f;
    desc.sharpness = sharpness;
    desc.frameTimeDelta = frame.delta_ms;
    desc.preExposure = 1.f;
    desc.reset = history_.needs_reset(frame);
    desc.cameraNear = near_plane;
    desc.cameraFar = far_plane;
    desc.cameraFovAngleVertical = vertical_fov;
    desc.viewSpaceToMetersFactor = 1.f;
    if (debug_) desc.flags = FFX_UPSCALE_FLAG_DRAW_DEBUG_VIEW;
    check(dispatch_(&context_, &desc.header), "Record AMD Native AA dispatch");
}

} // namespace ffxi
