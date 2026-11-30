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
    Session(ID3D11Device* graphics, const std::filesystem::path& worker, Extent extent, BackendChoice backend,
            bool shared_uav)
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
        stop_.reset(CreateEventW(&inherit, TRUE, FALSE, nullptr));
        HANDLE client{};
        if (!mapping_ || !request_ || !response_ || !stop_ ||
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
        channel_->request_shared_uav = shared_uav ? 1u : 0u;

        std::array handles{mapping_.get(), request_.get(), response_.get(), stop_.get(), client_handle.get()};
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
        // An acknowledged frame can still have a D3D11 wait queued. Let
        // the worker finish that frame before asking the OS to release it.
        if (ready_) SetEvent(stop_.get());
        else if (WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT) TerminateProcess(process_.get(), 1);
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
    bool use_shared_uavs() const { return channel_->request_shared_uav != 0; }
    bool direct_output() const { return channel_->direct_output != 0; }
    bool completed(uint32_t sequence) const
    {
        return fence_reached(fence_->GetCompletedValue(), output_ticket(sequence));
    }

    WorkerTiming render(ID3D11DeviceContext* context, const FrameRequest& frame)
    {
        Microsoft::WRL::ComPtr<ID3D11DeviceContext4> fenced;
        if (FAILED(context->QueryInterface(IID_PPV_ARGS(&fenced))) ||
            FAILED(fenced->Signal(fence_.Get(), input_ticket(frame.sequence))))
            throw std::runtime_error("Could not signal scene inputs");
        context->Flush();

        channel_->request = frame;
        if (!SetEvent(request_.get())) throw std::runtime_error("Could not request a frame");
        constexpr DWORD budget_ms = 50;
        const DWORD reply = wait_reply(budget_ms);
        if (reply == WAIT_TIMEOUT) {
            throw std::runtime_error("AMD submission for frame " + std::to_string(frame.sequence) +
                                     " exceeded " + std::to_string(budget_ms) + " ms (fence=" +
                                     std::to_string(fence_->GetCompletedValue()) + ')');
        }
        check_reply(reply, Status::submitted);
        if (channel_->submitted_sequence != frame.sequence)
            throw std::runtime_error("Runtime acknowledged the wrong GPU frame");
        const auto ticket = output_ticket(frame.sequence);
        const auto value = fence_->GetCompletedValue();
        if (value == UINT64_MAX || (value < ticket && WaitForSingleObject(process_.get(), 0) != WAIT_TIMEOUT))
            throw std::runtime_error("AMD worker exited or the graphics device was removed before frame completion");
        // Order the following encode and scale draw on the D3D11 queue.
        if (FAILED(fenced->Wait(fence_.Get(), ticket)))
            throw std::runtime_error("Could not queue the wait for the FSR output");
        // The worker publishes the retired frame's sample before acknowledging
        // this request, then leaves it alone until the next acknowledgement.
        return channel_->timing;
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
    OwnedHandle mapping_, request_, response_, stop_, process_;
    std::unique_ptr<Channel, UnmapChannel> channel_;
    bool ready_{};
};

} // namespace ffxi::runtime
