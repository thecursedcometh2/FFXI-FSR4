#pragma once

#include "runtime_protocol.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <array>

namespace ffxi::runtime {

class GuideProfile {
public:
    enum Marker { prepare_start, copies_start, prepare_end, encode_start, encode_end, marker_count };

    explicit GuideProfile(ID3D11Device* device)
    {
        const D3D11_QUERY_DESC disjoint{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        const D3D11_QUERY_DESC timestamp{D3D11_QUERY_TIMESTAMP, 0};
        for (auto& slot : slots_) {
            if (FAILED(device->CreateQuery(&disjoint, &slot.disjoint))) return;
            for (auto& query : slot.timestamps)
                if (FAILED(device->CreateQuery(&timestamp, &query))) return;
        }
        available_ = true;
    }

    void begin(ID3D11DeviceContext* context, uint32_t sequence)
    {
        if (!available_ || !profile_frame(sequence)) return;
        for (auto& slot : slots_) {
            if (slot.pending) continue;
            active_ = &slot;
            context->Begin(slot.disjoint.Get());
            mark(context, prepare_start);
            return;
        }
    }

    void mark(ID3D11DeviceContext* context, Marker marker) const
    {
        if (active_) context->End(active_->timestamps[marker].Get());
    }

    void finish(ID3D11DeviceContext* context, bool valid)
    {
        if (!active_) return;
        context->End(active_->disjoint.Get());
        active_->pending = valid;
        active_ = nullptr;
    }

    // GetData is always non-flushing. A frame whose timestamps are not ready
    // stays in its slot while later frames continue.
    bool collect(ID3D11DeviceContext* context)
    {
        bool pending = false;
        for (auto& slot : slots_) {
            if (slot.pending) slot.pending = !collect_slot(context, slot);
            pending |= slot.pending;
        }
        return pending;
    }

    unsigned samples{};
    double prepare_ms{}, copies_ms{}, encode_ms{};

private:
    using Query = Microsoft::WRL::ComPtr<ID3D11Query>;
    struct Slot {
        Query disjoint;
        std::array<Query, marker_count> timestamps;
        bool pending{};
    };

    bool collect_slot(ID3D11DeviceContext* context, const Slot& slot)
    {
        constexpr UINT flags = D3D11_ASYNC_GETDATA_DONOTFLUSH;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT status{};
        auto hr = context->GetData(slot.disjoint.Get(), &status, sizeof(status), flags);
        if (hr == S_FALSE) return false;
        if (FAILED(hr) || status.Disjoint || !status.Frequency) return true;

        std::array<uint64_t, marker_count> ticks{};
        for (size_t i = 0; i < ticks.size(); ++i) {
            hr = context->GetData(slot.timestamps[i].Get(), &ticks[i], sizeof(ticks[i]), flags);
            if (hr == S_FALSE) return false;
            if (FAILED(hr) || (i && ticks[i] < ticks[i - 1])) return true;
        }
        const auto milliseconds = 1000.0 / double(status.Frequency);
        prepare_ms += double(ticks[copies_start] - ticks[prepare_start]) * milliseconds;
        copies_ms += double(ticks[prepare_end] - ticks[copies_start]) * milliseconds;
        encode_ms += double(ticks[encode_end] - ticks[encode_start]) * milliseconds;
        ++samples;
        return true;
    }

    std::array<Slot, 8> slots_{};
    Slot* active_{};
    bool available_{};
};

} // namespace ffxi::runtime
