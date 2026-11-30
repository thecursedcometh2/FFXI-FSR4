#pragma once

#include "temporal.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace ffxi::runtime {

constexpr uint32_t signature = 0x31525846u; // FXR1
constexpr uint32_t version = 5;
constexpr uint32_t max_extent = 4096;
constexpr uint32_t max_jitter_phases = 64;
constexpr uint32_t last_profile_frame = 25;

constexpr bool profile_frame(uint32_t sequence)
{
    return sequence > 1 && sequence <= last_profile_frame;
}

enum class BackendChoice : uint32_t { automatic, fsr31, fsr4 };
enum class Status : uint32_t { starting, ready, submitted, failed };
enum Texture : size_t { color, depth, motion, output, texture_count };

struct FrameRequest {
    uint32_t sequence{};
    uint32_t reset{};
    float delta_ms{};
    float near_plane{};
    float far_plane{};
    float vertical_fov{};
    uint32_t jitter_phase{};
};

struct WorkerTiming {
    uint32_t sequence{};
    float dispatch_ms{};
    float copy_ms{};
};

// Private inherited mapping. Each side publishes data before signalling its
// event, and reads the peer's data only after the corresponding event.
struct alignas(8) Channel {
    uint32_t magic{signature};
    uint32_t protocol{version};
    Extent extent{};
    uint32_t adapter_low{};
    int32_t adapter_high{};
    BackendChoice requested{};
    BackendChoice effective{};
    Status status{};
    uint32_t jitter_count{};
    uint32_t submitted_sequence{};
    uint32_t request_shared_uav{};
    std::array<uint64_t, texture_count> texture_handles{};
    uint64_t fence_handle{};
    FrameRequest request{};
    std::array<Vec2, max_jitter_phases> jitter{};
    std::array<char, 256> error{};
    uint32_t direct_output{};
    WorkerTiming timing{};
};

static_assert(sizeof(FrameRequest) == 28);
static_assert(offsetof(Channel, texture_handles) == 48);
static_assert(offsetof(Channel, request) == 88);
static_assert(offsetof(Channel, timing) == 888);
static_assert(sizeof(Channel) == 904);
static_assert(std::is_trivially_copyable_v<Channel>);

constexpr bool supported_extent(Extent extent)
{
    return extent.width >= 16 && extent.height >= 16 &&
           extent.width <= max_extent && extent.height <= max_extent;
}

constexpr Vec2 scale_pixels(Vec2 pixels, Extent from, Extent to)
{
    return {pixels.x * static_cast<float>(to.width) / static_cast<float>(from.width),
            pixels.y * static_cast<float>(to.height) / static_cast<float>(from.height)};
}

constexpr bool supported_backend(BackendChoice backend)
{
    return backend == BackendChoice::automatic || backend == BackendChoice::fsr31 ||
           backend == BackendChoice::fsr4;
}

constexpr uint64_t input_ticket(uint32_t sequence) { return 2ull * sequence - 1; }
constexpr uint64_t output_ticket(uint32_t sequence) { return 2ull * sequence; }
constexpr bool fence_reached(uint64_t value, uint64_t ticket)
{
    return value != UINT64_MAX && value >= ticket;
}

inline bool valid_request(const FrameRequest& request, uint32_t previous_sequence, uint32_t jitter_count)
{
    return request.sequence > previous_sequence && request.sequence - previous_sequence == 1 &&
           request.reset <= 1 && request.jitter_phase < jitter_count &&
           std::isfinite(request.delta_ms) && request.delta_ms > 0.f && request.delta_ms <= 500.f &&
           std::isfinite(request.near_plane) && request.near_plane > 0.f &&
           std::isfinite(request.far_plane) && request.far_plane > request.near_plane &&
           std::isfinite(request.vertical_fov) && request.vertical_fov > 0.f && request.vertical_fov < 3.142f;
}

} // namespace ffxi::runtime
