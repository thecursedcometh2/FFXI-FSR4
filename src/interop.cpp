#include "d3d.hpp"

#include <array>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string_view>

using namespace ffxi;
namespace fs = std::filesystem;

namespace {

struct Pattern {
    const char* label;
    DXGI_FORMAT format;
    std::array<float, 4> clear;
    uint32_t bits;
};

constexpr std::array patterns{
    Pattern{"color", DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0, 0, 1}, 0xff0000ffu},
    Pattern{"depth guide", DXGI_FORMAT_R32_FLOAT, {.25f, 0, 0, 0}, 0x3e800000u},
    Pattern{"motion guide", DXGI_FORMAT_R16G16_FLOAT, {1, -1, 0, 0}, 0xbc003c00u},
    Pattern{"output", DXGI_FORMAT_R8G8B8A8_UNORM, {0, 1, 0, 1}, 0xff00ff00u},
};

Handle share(ID3D12Device* device, ID3D12DeviceChild* object)
{
    HANDLE raw{};
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    check_hr(device->CreateSharedHandle(object, &attributes, GENERIC_ALL, nullptr, &raw), "Export inheritable GPU handle");
    return Handle(raw);
}

class HandleList {
public:
    explicit HandleList(std::array<HANDLE, 3>& handles)
    {
        SIZE_T bytes{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        if (!bytes) throw std::runtime_error("Could not size handle list");
        buffer_ = std::make_unique<unsigned char[]>(bytes);
        list_ = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer_.get());
        if (!InitializeProcThreadAttributeList(list_, 1, 0, &bytes))
            throw std::runtime_error("Could not initialize handle list");
        if (!UpdateProcThreadAttribute(list_, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       handles.data(), sizeof(HANDLE) * handles.size(), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(list_);
            throw std::runtime_error("Could not set inherited handles");
        }
    }

    ~HandleList() { DeleteProcThreadAttributeList(list_); }
    LPPROC_THREAD_ATTRIBUTE_LIST get() const { return list_; }
private:
    std::unique_ptr<unsigned char[]> buffer_;
    LPPROC_THREAD_ATTRIBUTE_LIST list_{};
};

std::optional<DWORD> launch(const fs::path& path, LUID luid, std::array<HANDLE, 3> handles,
                            uint64_t ticket, std::wstring_view operation, DWORD timeout_ms)
{
    std::wstring args = L"\"" + path.wstring() + L"\" ffxi-share-v1 " +
                        std::to_wstring(luid.LowPart) + L" " + std::to_wstring(static_cast<uint32_t>(luid.HighPart));
    for (auto handle : handles) args += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(handle));
    args += L" " + std::to_wstring(ticket);
    args += L' ';
    args += operation;

    HandleList attributes(handles);
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof(start);
    start.lpAttributeList = attributes.get();
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(path.c_str(), args.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &start.StartupInfo, &info))
        throw std::runtime_error("Could not start x86 share client, Win32 error " + std::to_string(GetLastError()));
    const Handle process(info.hProcess), thread(info.hThread);
    const auto waited = WaitForSingleObject(process.get(), timeout_ms);
    if (waited != WAIT_OBJECT_0) {
        if (!TerminateProcess(process.get(), 2) && GetLastError() != ERROR_ACCESS_DENIED)
            throw std::runtime_error("Could not terminate diagnostic x86 share client");
        if (WaitForSingleObject(process.get(), 1000) != WAIT_OBJECT_0)
            throw std::runtime_error("Could not confirm diagnostic x86 share client termination");
        if (waited == WAIT_TIMEOUT) return std::nullopt;
        throw std::runtime_error("Could not wait on diagnostic x86 share client");
    }
    DWORD code{};
    if (!GetExitCodeProcess(process.get(), &code)) throw std::runtime_error("Could not query x86 share client exit");
    return code;
}

void transfer(const fs::path& peer, ID3D12Device* device, Commands& commands, Extent size,
              const Pattern& pattern, bool test_exit)
{
    constexpr auto shared_flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                                  D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
    auto input = texture(device, size, pattern.format, shared_flags,
                         D3D12_RESOURCE_STATE_COMMON, D3D12_HEAP_FLAG_SHARED);
    auto output = texture(device, size, pattern.format, shared_flags,
                          D3D12_RESOURCE_STATE_COMMON, D3D12_HEAP_FLAG_SHARED);
    ComPtr<ID3D12Fence> fence;
    check_hr(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence)), "Create shared fence");
    const auto input_handle = share(device, input.Get());
    const auto output_handle = share(device, output.Get());
    const auto fence_handle = share(device, fence.Get());
    const std::array handles{input_handle.get(), output_handle.get(), fence_handle.get()};
    Readback readback(device, output.Get());

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 2;
    ComPtr<ID3D12DescriptorHeap> heap;
    check_hr(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)), "Create interop RTV heap");
    const auto input_rtv = heap->GetCPUDescriptorHandleForHeapStart();
    auto output_rtv = input_rtv;
    output_rtv.ptr += device->GetDescriptorHandleIncrementSize(heap_desc.Type);
    device->CreateRenderTargetView(input.Get(), nullptr, input_rtv);
    device->CreateRenderTargetView(output.Get(), nullptr, output_rtv);

    auto* list = commands.list.Get();
    commands.begin();
    constexpr float blank[4]{};
    transition(list, output.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->ClearRenderTargetView(output_rtv, blank, 0, nullptr);
    transition(list, output.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
    transition(list, input.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->ClearRenderTargetView(input_rtv, pattern.clear.data(), 0, nullptr);
    transition(list, input.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
    commands.execute();
    if (FAILED(commands.queue->Signal(fence.Get(), 1))) ExitProcess(2);
    wait_gpu(fence.Get(), 1);

    if (test_exit) {
        const auto aborted = launch(peer, device->GetAdapterLuid(), handles, 2, L"abort", 8000);
        if (aborted != 4 || fence->GetCompletedValue() != 1)
            throw std::runtime_error("Unexpected signal or result from aborted peer");
        std::cout << "Peer exit before the output fence was detected\n";
        const auto stalled = launch(peer, device->GetAdapterLuid(), handles, 2, L"stall", 500);
        if (stalled || fence->GetCompletedValue() != 1)
            throw std::runtime_error("Stalled peer test did not time out cleanly");
        std::cout << "Stalled peer timeout detected and child terminated\n";
    }
    const auto code = launch(peer, device->GetAdapterLuid(), handles, 2, L"copy", 8000);
    if (!code) throw std::runtime_error("x86 share client timed out for " + std::string(pattern.label));
    if (*code != 0 || fence->GetCompletedValue() != 2)
        throw std::runtime_error("Peer exited without valid output for " + std::string(pattern.label) +
                                 " (exit code " + std::to_string(*code) + ')');

    commands.begin();
    transition(list, output.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    readback.copy(list, output.Get());
    transition(list, output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    commands.execute();
    commands.drain();
    readback.read([&](const uint8_t* data, UINT stride) {
        for (unsigned y = 0; y < size.height; ++y) {
            for (unsigned x = 0; x < size.width; ++x) {
                uint32_t bits;
                std::memcpy(&bits, data + size_t(y) * stride + x * sizeof(bits), sizeof(bits));
                if (bits != pattern.bits) throw std::runtime_error(std::string("Wrong round-trip data: ") + pattern.label);
            }
        }
    });
    std::cout << pattern.label << " verified at " << size.width << 'x' << size.height << '\n';
}

} // namespace

void interop_probe(const fs::path& peer, ID3D12Device* device)
{
    if (!fs::is_regular_file(peer)) throw std::runtime_error("x86 share client is missing (use --peer PATH)");
    Commands commands(device);
    bool test_exit = true;
    for (const Extent size : {Extent{64, 32}, Extent{128, 72}}) {
        for (const auto& pattern : patterns) {
            transfer(peer, device, commands, size, pattern, test_exit);
            test_exit = false;
        }
    }
    std::cout << "x64 D3D12 / x86 D3D11 GPU texture round trips passed\n";
}
