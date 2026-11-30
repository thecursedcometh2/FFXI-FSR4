#pragma once

#include "runtime_protocol.hpp"

#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>

namespace ffxi::runtime {

struct CloseHandleDeleter {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using OwnedHandle = std::unique_ptr<void, CloseHandleDeleter>;

struct UnmapChannel {
    void operator()(Channel* channel) const { UnmapViewOfFile(channel); }
};

class Session {
public:
    Session(ID3D11Device* graphics, const std::filesystem::path& worker, Extent extent, BackendChoice backend)
        : graphics_(graphics)
    {
        using Microsoft::WRL::ComPtr;
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC adapter_desc{};
        if (FAILED(graphics_->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter)) ||
            FAILED(adapter->GetDesc(&adapter_desc)))
            throw std::runtime_error("Cannot identify the game's graphics adapter");

        SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        mapping_.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0, sizeof(Channel), nullptr));
        request_.reset(CreateEventW(&inherit, FALSE, FALSE, nullptr));
        response_.reset(CreateEventW(&inherit, FALSE, FALSE, nullptr));
        HANDLE client{};
        if (!mapping_ || !request_ || !response_ ||
            !DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &client, SYNCHRONIZE, TRUE, 0))
            throw std::runtime_error("Cannot create private runtime channel");
        const OwnedHandle client_handle(client);
        channel_.reset(static_cast<Channel*>(MapViewOfFile(mapping_.get(), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Channel))));
        if (!channel_) throw std::runtime_error("Cannot map runtime channel");
        *channel_ = Channel{};
        channel_->extent = extent;
        channel_->adapter_low = adapter_desc.AdapterLuid.LowPart;
        channel_->adapter_high = adapter_desc.AdapterLuid.HighPart;
        channel_->requested = backend;

        std::array handles{mapping_.get(), request_.get(), response_.get(), client_handle.get()};
        std::wstring args = L"\"" + worker.native() + L"\" --inherited-session";
        for (auto handle : handles) args += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(handle));

        SIZE_T bytes{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        if (!bytes) throw std::runtime_error("Cannot size runtime handle list");
        auto storage = std::make_unique<unsigned char[]>(bytes);
        auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.get());
        if (!InitializeProcThreadAttributeList(attributes, 1, 0, &bytes))
            throw std::runtime_error("Cannot initialize runtime handle list");
        const auto clear = [](LPPROC_THREAD_ATTRIBUTE_LIST list) { DeleteProcThreadAttributeList(list); };
        const std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST, decltype(clear)> owned_attributes(attributes, clear);
        if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       handles.data(), sizeof(handles), nullptr, nullptr))
            throw std::runtime_error("Cannot select inherited runtime handles");
        STARTUPINFOEXW start{};
        start.StartupInfo.cb = sizeof(start);
        start.lpAttributeList = attributes;
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(worker.c_str(), args.data(), nullptr, nullptr, TRUE,
                            EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                            nullptr, worker.parent_path().c_str(), &start.StartupInfo, &process))
            throw std::runtime_error("Could not start ffxi-fsr-runtime.exe (Win32 " + std::to_string(GetLastError()) + ")");
        process_.reset(process.hProcess);
        CloseHandle(process.hThread);
    }

    ~Session()
    {
        if (!process_) return;
        // A request in flight can still be reading the mapping. Never overwrite it.
        // Release the session's worker if it has not completed a bounded wait.
        if (in_flight_ || !ready_) {
            if (WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT) TerminateProcess(process_.get(), 1);
        } else {
            channel_->operation = Operation::stop;
            SetEvent(request_.get());
        }
    }

    bool poll()
    {
        if (ready_) return true;
        const auto result = wait_reply(0);
        if (result == WAIT_TIMEOUT) return false;
        check_reply(result, Status::ready);
        using Microsoft::WRL::ComPtr;
        ComPtr<ID3D11Device1> textures;
        ComPtr<ID3D11Device5> fences;
        if (FAILED(graphics_->QueryInterface(IID_PPV_ARGS(&textures))) ||
            FAILED(graphics_->QueryInterface(IID_PPV_ARGS(&fences))))
            throw std::runtime_error("The game device lacks shared texture or fence support");

        for (size_t i = 0; i < texture_count; ++i) {
            const auto handle = duplicate(channel_->texture_handles[i]);
            if (FAILED(textures->OpenSharedResource1(handle.get(), IID_PPV_ARGS(&resources_[i]))))
                throw std::runtime_error("Could not open shared game texture " + std::to_string(i));
        }
        const auto handle = duplicate(channel_->fence_handle);
        if (FAILED(fences->OpenSharedFence(handle.get(), IID_PPV_ARGS(&fence_))))
            throw std::runtime_error("Could not open the shared frame fence");
        if (channel_->jitter_count == 0 || channel_->jitter_count > max_jitter_phases)
            throw std::runtime_error("The runtime supplied an invalid jitter sequence");
        ready_ = true;
        return true;
    }

    bool belongs_to(ID3D11Device* graphics) const { return graphics_.Get() == graphics; }
    ID3D11Texture2D* texture(Texture which) const { return resources_[which].Get(); }
    Vec2 jitter(uint32_t phase) const { return channel_->jitter[phase]; }
    uint32_t advance(uint32_t phase) const { return (phase + 1) % channel_->jitter_count; }
    BackendChoice backend() const { return channel_->effective; }

    void render(ID3D11DeviceContext* context, const FrameRequest& frame)
    {
        Microsoft::WRL::ComPtr<ID3D11DeviceContext4> fenced;
        if (FAILED(context->QueryInterface(IID_PPV_ARGS(&fenced))) ||
            FAILED(fenced->Signal(fence_.Get(), input_ticket(frame.sequence))))
            throw std::runtime_error("Could not signal scene inputs");
        context->Flush();

        channel_->request = frame;
        channel_->operation = Operation::frame;
        in_flight_ = true;
        if (!SetEvent(request_.get())) throw std::runtime_error("Could not request a frame");
        const DWORD budget_ms = frame.sequence == 1 ? 500 : 120;
        const DWORD reply = wait_reply(budget_ms);
        if (reply == WAIT_TIMEOUT) {
            const auto completed = fence_->GetCompletedValue();
            const auto* pending = completed == UINT64_MAX ? "device removed" :
                                  completed < input_ticket(frame.sequence) ? "D3D11 input fence pending" :
                                  completed < output_ticket(frame.sequence) ? "D3D12 output fence pending" :
                                  "worker reply pending";
            throw std::runtime_error("AMD frame " + std::to_string(frame.sequence) +
                                     " exceeded " + std::to_string(budget_ms) + " ms (" + pending +
                                     ", fence=" + std::to_string(completed) + ')');
        }
        check_reply(reply, Status::complete);
        if (channel_->completed_sequence != frame.sequence || fence_->GetCompletedValue() != output_ticket(frame.sequence))
            throw std::runtime_error("Runtime did not complete the requested GPU frame");
        in_flight_ = false;
    }

private:
    DWORD wait_reply(DWORD timeout) const
    {
        const HANDLE handles[]{response_.get(), process_.get()};
        return WaitForMultipleObjects(2, handles, FALSE, timeout);
    }

    void check_reply(DWORD result, Status expected)
    {
        if (result != WAIT_OBJECT_0) throw std::runtime_error("AMD runtime helper exited or the event failed");
        if (channel_->status != expected)
            throw std::runtime_error(channel_->status == Status::failed ? channel_->error.data() : "Unexpected runtime response");
    }

    OwnedHandle duplicate(uint64_t value) const
    {
        HANDLE local{};
        if (!value || value > UINTPTR_MAX ||
            !DuplicateHandle(process_.get(), reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value)),
                             GetCurrentProcess(), &local, 0, FALSE, DUPLICATE_SAME_ACCESS))
            throw std::runtime_error("Could not duplicate a runtime GPU handle");
        return OwnedHandle(local);
    }

    Microsoft::WRL::ComPtr<ID3D11Device> graphics_;
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, texture_count> resources_;
    Microsoft::WRL::ComPtr<ID3D11Fence> fence_;
    OwnedHandle mapping_, request_, response_, process_;
    std::unique_ptr<Channel, UnmapChannel> channel_;
    bool ready_{};
    bool in_flight_{};
};

} // namespace ffxi::runtime
