#pragma once

#include "temporal.hpp"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdio>
#include <stdexcept>
#include <string>

namespace ffxi {

using Microsoft::WRL::ComPtr;

inline void check_hr(HRESULT value, const char* operation)
{
    if (FAILED(value)) {
        char code[16];
        std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(value));
        throw std::runtime_error(std::string(operation) + " failed (" + code + ')');
    }
}

class Handle {
public:
    explicit Handle(HANDLE handle = nullptr) : handle_(handle) {}
    ~Handle() { if (handle_) CloseHandle(handle_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const { return handle_; }
private:
    HANDLE handle_;
};

inline void wait_gpu(ID3D12Fence* fence, uint64_t value)
{
    Handle event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!event.get() || FAILED(fence->SetEventOnCompletion(value, event.get())) ||
        WaitForSingleObject(event.get(), 5000) != WAIT_OBJECT_0 || fence->GetCompletedValue() == UINT64_MAX) {
        // The standalone process owns the GPU workload. Avoid unwinding live GPU resources.
        std::fprintf(stderr, "GPU completion timed out or device was removed\n");
        std::fflush(stderr);
        ExitProcess(2);
    }
}

inline ComPtr<IDXGIAdapter1> hardware_adapter(uint32_t ordinal)
{
    ComPtr<IDXGIFactory1> factory;
    check_hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "Create DXGI factory");
    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        const auto hr = factory->EnumAdapters1(index, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        check_hr(hr, "Enumerate DXGI adapters");
        DXGI_ADAPTER_DESC1 desc{};
        check_hr(adapter->GetDesc1(&desc), "Get adapter description");
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if (ordinal-- == 0) {
            std::fprintf(stdout, "Adapter %ls, LUID %08lX:%08lX\n", desc.Description,
                          static_cast<unsigned long>(desc.AdapterLuid.HighPart),
                          static_cast<unsigned long>(desc.AdapterLuid.LowPart));
            return adapter;
        }
    }
    throw std::runtime_error("Requested hardware adapter is unavailable");
}

inline ComPtr<ID3D12Resource> texture(ID3D12Device* device, Extent size, DXGI_FORMAT format,
                                     D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state,
                                     D3D12_HEAP_FLAGS sharing = D3D12_HEAP_FLAG_NONE)
{
    ComPtr<ID3D12Resource> resource;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = size.width;
    desc.Height = size.height;
    desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Flags = flags;
    check_hr(device->CreateCommittedResource(&heap, sharing, &desc, state, nullptr,
                                              IID_PPV_ARGS(&resource)), "Create texture");
    return resource;
}

inline void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                       D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list->ResourceBarrier(1, &barrier);
}

class Commands {
public:
    explicit Commands(ID3D12Device* device)
    {
        D3D12_COMMAND_QUEUE_DESC desc{};
        check_hr(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)), "Create queue");
        check_hr(device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocator_)), "Create allocator");
        check_hr(device->CreateCommandList(0, desc.Type, allocator_.Get(), nullptr,
                                            IID_PPV_ARGS(&list)), "Create list");
        check_hr(list->Close(), "Close initial list");
        check_hr(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "Create fence");
    }

    void begin()
    {
        check_hr(allocator_->Reset(), "Reset allocator");
        check_hr(list->Reset(allocator_.Get(), nullptr), "Reset list");
    }

    void execute()
    {
        check_hr(list->Close(), "Close recorded list");
        ID3D12CommandList* lists[]{list.Get()};
        queue->ExecuteCommandLists(1, lists);
    }

    void drain()
    {
        if (FAILED(queue->Signal(fence_.Get(), ++value_))) {
            std::fputs("Could not signal submitted GPU workload\n", stderr);
            ExitProcess(2);
        }
        wait_gpu(fence_.Get(), value_);
    }

    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12CommandQueue> queue;
private:
    ComPtr<ID3D12CommandAllocator> allocator_;
    ComPtr<ID3D12Fence> fence_;
    uint64_t value_{};
};

class Readback {
public:
    Readback(ID3D12Device* device, ID3D12Resource* source)
    {
        auto desc = source->GetDesc();
        device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes_);
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC buffer{};
        buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        buffer.Width = bytes_;
        buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
        buffer.SampleDesc.Count = 1;
        check_hr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                                  D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                  IID_PPV_ARGS(&resource_)), "Create test readback");
    }

    void copy(ID3D12GraphicsCommandList* list, ID3D12Resource* source)
    {
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = source;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = resource_.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = footprint;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }

    template<class Reader>
    void read(Reader reader)
    {
        const D3D12_RANGE range{0, static_cast<SIZE_T>(bytes_)};
        void* mapping{};
        check_hr(resource_->Map(0, &range, &mapping), "Map test readback");
        const D3D12_RANGE written{0, 0};
        try {
            reader(static_cast<const uint8_t*>(mapping) + footprint.Offset, footprint.Footprint.RowPitch);
        } catch (...) {
            resource_->Unmap(0, &written);
            throw;
        }
        resource_->Unmap(0, &written);
    }

private:
    ComPtr<ID3D12Resource> resource_;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 bytes_{};
};

} // namespace ffxi
