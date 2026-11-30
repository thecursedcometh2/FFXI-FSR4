#pragma once

#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace ffxi {

enum class Backend { off, automatic, fsr31, fsr4 };
enum class Fallback { original, error };

constexpr std::optional<Backend> parse_backend(std::string_view name)
{
    if (name == "Off") return Backend::off;
    if (name == "Auto") return Backend::automatic;
    if (name == "FSR31") return Backend::fsr31;
    if (name == "FSR4") return Backend::fsr4;
    return std::nullopt;
}

// The 3.1 source provider uses a bare dotted version. Driver providers may
// report a label such as "FSR 4.1.2 *".
constexpr Backend classify_provider(std::string_view name)
{
    if (name.starts_with("FSR ")) name.remove_prefix(4);
    if (name.ends_with(" *")) name.remove_suffix(2);
    const auto family = name.starts_with("4.") ? Backend::fsr4
                      : name.starts_with("3.1.") ? Backend::fsr31
                      : Backend::off;
    if (family == Backend::off) return family;
    unsigned dots = 0;
    bool digit = false;
    for (char c : name) {
        if (c == '.' && digit) {
            ++dots;
            digit = false;
        } else if (c >= '0' && c <= '9') {
            digit = true;
        } else {
            return Backend::off;
        }
    }
    return dots == 2 && digit ? family : Backend::off;
}

struct Extent {
    uint32_t width;
    uint32_t height;
    constexpr bool operator==(const Extent&) const = default;
};

struct Vec2 {
    float x;
    float y;
};

constexpr Vec2 projection_offset(Vec2 pixel, Extent size)
{
    return {2.f * pixel.x / static_cast<float>(size.width),
            -2.f * pixel.y / static_cast<float>(size.height)};
}

constexpr Vec2 motion_pixels(Vec2 current_ndc, Vec2 previous_ndc, Extent size)
{
    return {(previous_ndc.x - current_ndc.x) * .5f * static_cast<float>(size.width),
            (current_ndc.y - previous_ndc.y) * .5f * static_cast<float>(size.height)};
}

struct Frame {
    uint64_t sequence;
    uint64_t generation;
    Extent input;
    Extent output;
    Vec2 jitter;
    float delta_ms;
    bool cut;
};

inline bool valid_native_frame(const Frame& frame)
{
    return frame.input == frame.output && frame.input.width > 0 && frame.input.height > 0 &&
           std::isfinite(frame.jitter.x) && std::abs(frame.jitter.x) <= .5f &&
           std::isfinite(frame.jitter.y) && std::abs(frame.jitter.y) <= .5f &&
           std::isfinite(frame.delta_ms) && frame.delta_ms > 0.f;
}

class History {
public:
    bool needs_reset(const Frame& frame) const
    {
        return !last_ || frame.cut || frame.generation != last_->generation ||
               frame.input != last_->input || frame.sequence <= last_->sequence ||
               frame.sequence - last_->sequence != 1;
    }

    void commit(const Frame& frame) { last_ = frame; }
    void invalidate() { last_.reset(); }

private:
    std::optional<Frame> last_;
};

} // namespace ffxi
