#include "d3d.hpp"
#include "fsr.hpp"
#include "runtime_protocol.hpp"

#include <array>
#include <charconv>
#include <filesystem>
#include <memory>
#include <string_view>

using namespace ffxi;
using namespace ffxi::runtime;

namespace {

struct Unmap {
    void operator()(Channel* mapping) const { UnmapViewOfFile(mapping); }
};

HANDLE parse_handle(std::string_view text)
{
    uintptr_t value{};
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    DWORD flags{};
    auto handle = reinterpret_cast<HANDLE>(value);
    if (!value || result.ec != std::errc{} || result.ptr != text.data() + text.size() ||
        !GetHandleInformation(handle, &flags)) throw std::runtime_error("Invalid inherited handle");
    return handle;
}

std::filesystem::path amd_loader()
{
    wchar_t exe[MAX_PATH]{};
    const auto count = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!count || count >= MAX_PATH) throw std::runtime_error("Could not locate the runtime worker");
    return std::filesystem::path(exe).parent_path() / "amd_fidelityfx_loader_dx12.dll";
}

ComPtr<ID3D12Device> open_device(const Channel& channel)
{
    ComPtr<IDXGIFactory4> factory;
    check_hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "Create DXGI factory");
    const LUID luid{channel.adapter_low, channel.adapter_high};
    ComPtr<IDXGIAdapter1> adapter;
    check_hr(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)), "Open game graphics adapter");
    ComPtr<ID3D12Device> device;
    check_hr(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "Create D3D12 device");
    return device;
}

Backend select_backend(BackendChoice requested)
{
    if (requested == BackendChoice::fsr31) return Backend::fsr31;
    if (requested == BackendChoice::fsr4) return Backend::fsr4;
    return Backend::automatic;
}

class Renderer {
public:
    explicit Renderer(Channel& channel)
        : device_(open_device(channel)), commands_(device_.Get()),
          fsr_(amd_loader(), device_.Get(), channel.extent, select_backend(channel.requested), false),
          extent_(channel.extent)
    {
        constexpr auto flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                               D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
        constexpr std::array formats{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT,
                                     DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT};
        for (size_t i = 0; i < resources_.size(); ++i) {
            if (channel.request_shared_uav) {
                try {
                    resources_[i] = texture(device_.Get(), extent_, formats[i],
                                            flags | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                            D3D12_RESOURCE_STATE_COMMON, D3D12_HEAP_FLAG_SHARED);
                    if (i == output) direct_output_ = true;
                    continue;
                } catch (const std::runtime_error&) {
                    // Use the interoperable copy-compatible layout if UAV sharing fails.
                }
            }
            resources_[i] = texture(device_.Get(), extent_, formats[i], flags,
                                    D3D12_RESOURCE_STATE_COMMON, D3D12_HEAP_FLAG_SHARED);
        }
        result_ = direct_output_ ? resources_[output] :
                  texture(device_.Get(), extent_, formats[output], D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        check_hr(device_->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence_)), "Create shared frame fence");
        if (!completed_event_.get()) throw std::runtime_error("Could not create the GPU completion event");
        setup_timestamps();
    }

    void publish(Channel& channel)
    {
        const auto phases = fsr_.jitter_phase_count();
        if (phases <= 0 || phases > static_cast<int32_t>(max_jitter_phases))
            throw std::runtime_error("Unsupported jitter phase count");
        jitter_count_ = static_cast<uint32_t>(phases);
        for (uint32_t i = 0; i < jitter_count_; ++i) {
            jitter_[i] = fsr_.jitter(static_cast<int32_t>(i));
            if (!valid_native_frame({0, 0, extent_, extent_, jitter_[i], 16.f, true}))
                throw std::runtime_error("Invalid AMD jitter sample");
        }
        warm_up();
        channel.jitter_count = jitter_count_;
        channel.jitter = jitter_;
        channel.effective = fsr_.effective() == Backend::fsr4 ? BackendChoice::fsr4 : BackendChoice::fsr31;
        channel.direct_output = direct_output_ ? 1u : 0u;
        for (size_t i = 0; i < resources_.size(); ++i)
            channel.texture_handles[i] = share(resources_[i].Get(), i);
        channel.fence_handle = share(fence_.Get(), texture_count);
        channel.status = Status::ready;
    }

    Frame submit(const FrameRequest& request)
    {
        if (!valid_request(request, completed_, jitter_count_)) throw std::runtime_error("Invalid or out-of-order frame");
        commands_.begin();
        auto* list = commands_.list.Get();
        const bool profile = timestamps_ && profile_frame(request.sequence);
        if (profile) list->EndQuery(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        for (size_t i = color; i <= motion; ++i)
            transition(list, resources_[i].Get(), D3D12_RESOURCE_STATE_COMMON,
                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        const Frame frame{request.sequence, 1, extent_, extent_, jitter_[request.jitter_phase],
                          request.delta_ms, request.reset != 0};
        dispatch(list, frame, request.near_plane, request.far_plane, request.vertical_fov);
        for (size_t i = color; i <= motion; ++i)
            transition(list, resources_[i].Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_COMMON);
        if (profile) list->EndQuery(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
        if (!direct_output_) {
            transition(list, result_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            transition(list, resources_[output].Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            list->CopyResource(resources_[output].Get(), result_.Get());
            transition(list, resources_[output].Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
            transition(list, result_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        if (profile) {
            list->EndQuery(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2);
            list->ResolveQueryData(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 3, timing_buffer_.Get(), 0);
        }
        const auto ticket = output_ticket(request.sequence);
        check_hr(fence_->SetEventOnCompletion(ticket, completed_event_.get()), "Register frame completion");
        // Record while D3D11 is still producing the inputs. Queue the GPU
        // dependency immediately before submitting commands that read them.
        check_hr(commands_.queue->Wait(fence_.Get(), input_ticket(request.sequence)), "Queue D3D11 input dependency");
        commands_.execute();

        if (FAILED(commands_.queue->Signal(fence_.Get(), ticket))) ExitProcess(2);
        return frame;
    }

    WorkerTiming retire(const Frame& frame, HANDLE client)
    {
        // Once acknowledged, keep the signal alive even when the add-on
        // requests shutdown. Only a dead game can abandon the dependency.
        const HANDLE events[]{completed_event_.get(), client};
        if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 ||
            !fence_reached(fence_->GetCompletedValue(), output_ticket(static_cast<uint32_t>(frame.sequence))))
            ExitProcess(2);
        fsr_.completed(frame);
        completed_ = static_cast<uint32_t>(frame.sequence);
        if (!timestamps_ || !profile_frame(completed_)) return {};

        const D3D12_RANGE read{0, 3 * sizeof(uint64_t)};
        void* data{};
        if (FAILED(timing_buffer_->Map(0, &read, &data))) return {};
        const auto* ticks = static_cast<const uint64_t*>(data);
        WorkerTiming timing{};
        if (ticks[0] <= ticks[1] && ticks[1] <= ticks[2])
            timing = {completed_, gpu_ms(ticks[1] - ticks[0]), direct_output_ ? 0.f : gpu_ms(ticks[2] - ticks[1])};
        const D3D12_RANGE written{0, 0};
        timing_buffer_->Unmap(0, &written);
        return timing;
    }

private:
    void dispatch(ID3D12GraphicsCommandList* list, const Frame& frame, float near_plane, float far_plane, float fov)
    {
        if (direct_output_)
            transition(list, result_.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        fsr_.record(list, {resources_[color].Get(), resources_[depth].Get(), resources_[motion].Get(), result_.Get()},
                    frame, near_plane, far_plane, fov, 0.f);
        if (direct_output_)
            transition(list, result_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    }

    float gpu_ms(uint64_t ticks) const { return static_cast<float>(1000.0 * double(ticks) / double(frequency_)); }

    void setup_timestamps()
    {
        if (FAILED(commands_.queue->GetTimestampFrequency(&frequency_)) || !frequency_) return;
        const D3D12_QUERY_HEAP_DESC query{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 3, 0};
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = 3 * sizeof(uint64_t);
        desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                    nullptr, IID_PPV_ARGS(&timing_buffer_)))) return;
        if (FAILED(device_->CreateQueryHeap(&query, IID_PPV_ARGS(&timestamps_)))) timing_buffer_.Reset();
    }

    void warm_up()
    {
        // Exercise the provider with the actual game resolution and formats
        // before the add-on begins jittering or waits for its first frame.
        D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        ComPtr<ID3D12DescriptorHeap> views;
        check_hr(device_->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&views)), "Create AMD warm-up descriptors");
        auto view = views->GetCPUDescriptorHandleForHeapStart();
        const auto stride = device_->GetDescriptorHandleIncrementSize(desc.Type);

        commands_.begin();
        auto* list = commands_.list.Get();
        for (size_t i = color; i <= motion; ++i) {
            auto* resource = resources_[i].Get();
            device_->CreateRenderTargetView(resource, nullptr, view);
            const float value[]{i == depth ? 1.f : 0.f, 0.f, 0.f, 1.f};
            transition(list, resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
            list->ClearRenderTargetView(view, value, 0, nullptr);
            transition(list, resource, D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            view.ptr += stride;
        }
        const Frame frame{0, 0, extent_, extent_, jitter_[0], 16.67f, true};
        dispatch(list, frame, .1f, 100.f, 1.f);
        for (size_t i = color; i <= motion; ++i)
            transition(list, resources_[i].Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_COMMON);
        commands_.execute();
        commands_.drain();
        fsr_.completed(frame);
    }

    uint64_t share(ID3D12DeviceChild* object, size_t index)
    {
        HANDLE handle{};
        check_hr(device_->CreateSharedHandle(object, nullptr, GENERIC_ALL, nullptr, &handle), "Create shared GPU handle");
        handles_[index] = std::make_unique<Handle>(handle);
        return reinterpret_cast<uintptr_t>(handle);
    }

    std::array<std::unique_ptr<Handle>, texture_count + 1> handles_;
    ComPtr<ID3D12Device> device_;
    Commands commands_;
    Fsr fsr_;
    Extent extent_;
    std::array<ComPtr<ID3D12Resource>, texture_count> resources_;
    ComPtr<ID3D12Resource> result_;
    ComPtr<ID3D12Fence> fence_;
    ComPtr<ID3D12QueryHeap> timestamps_;
    ComPtr<ID3D12Resource> timing_buffer_;
    uint64_t frequency_{};
    bool direct_output_{};
    Handle completed_event_{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::array<Vec2, max_jitter_phases> jitter_{};
    uint32_t jitter_count_{};
    uint32_t completed_{};
};

int serve(Channel& channel, HANDLE request, HANDLE response, HANDLE stop, HANDLE client)
{
    try {
        if (channel.magic != signature || channel.protocol != version || !supported_extent(channel.extent) ||
            !supported_backend(channel.requested)) throw std::runtime_error("Unsupported runtime protocol or configuration");
        Renderer renderer(channel);
        renderer.publish(channel);
        SetEvent(response);
        WorkerTiming timing{};
        for (;;) {
            const HANDLE events[]{client, stop, request};
            const auto received = WaitForMultipleObjects(3, events, FALSE, INFINITE);
            if (received == WAIT_OBJECT_0 || received == WAIT_OBJECT_0 + 1) return 0;
            if (received != WAIT_OBJECT_0 + 2) throw std::runtime_error("Could not wait for game frame");
            const auto frame = renderer.submit(channel.request);
            channel.timing = timing;
            channel.submitted_sequence = static_cast<uint32_t>(frame.sequence);
            channel.status = Status::submitted;
            const auto acknowledged = SetEvent(response);
            timing = renderer.retire(frame, client);
            if (!acknowledged) throw std::runtime_error("Could not acknowledge frame submission");
        }
    } catch (const std::exception& error) {
        std::snprintf(channel.error.data(), channel.error.size(), "%s", error.what());
        channel.status = Status::failed;
        SetEvent(response);
        return 1;
    }
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc != 7 || std::string_view(argv[1]) != "--inherited-session") return 1;
        const Handle mapping(parse_handle(argv[2])), request(parse_handle(argv[3])),
                     response(parse_handle(argv[4])), stop(parse_handle(argv[5])), client(parse_handle(argv[6]));
        std::unique_ptr<Channel, Unmap> channel(
            static_cast<Channel*>(MapViewOfFile(mapping.get(), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Channel))));
        if (!channel) return 1;
        return serve(*channel, request.get(), response.get(), stop.get(), client.get());
    } catch (const std::exception&) {
        return 1;
    }
}
