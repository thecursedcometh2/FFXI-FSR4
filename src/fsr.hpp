#pragma once

#include "temporal.hpp"

#include <d3d12.h>
#include <api/include/ffx_api.h>

#include <filesystem>
#include <stdexcept>

namespace ffxi {

struct Inputs {
    ID3D12Resource* color;
    ID3D12Resource* depth;
    ID3D12Resource* motion;
    ID3D12Resource* output;
};

class FsrFailure : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Fsr {
public:
    Fsr(const std::filesystem::path& dll, ID3D12Device* device, Extent size,
        Backend requested, bool debug_view);
    ~Fsr();
    Fsr(const Fsr&) = delete;
    Fsr& operator=(const Fsr&) = delete;

    Backend effective() const { return effective_; }
    int32_t jitter_phase_count() const { return phases_; }
    Vec2 jitter(int32_t index);
    void record(ID3D12GraphicsCommandList* list, Inputs inputs, const Frame& frame,
                float near_plane, float far_plane, float vertical_fov, float sharpness);
    void completed(const Frame& frame) { history_.commit(frame); }

private:
    bool create(ID3D12Device* device, Extent size, Backend requested, uint64_t version);
    void close() noexcept;

    HMODULE module_{};
    PfnFfxCreateContext create_{};
    PfnFfxDestroyContext destroy_{};
    PfnFfxQuery query_{};
    PfnFfxDispatch dispatch_{};
    ffxContext context_{};
    Extent size_;
    Backend effective_ = Backend::off;
    bool debug_;
    int32_t phases_{};
    History history_;
};

} // namespace ffxi
