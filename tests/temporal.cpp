#include "runtime_protocol.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>

#define CHECK(condition) do { if (!(condition)) { std::cerr << #condition << '\n'; return EXIT_FAILURE; } } while (false)

int main()
{
    using namespace ffxi;
    CHECK(parse_backend("Auto") == Backend::automatic);
    CHECK(!parse_backend("FSR40"));
    CHECK(classify_provider("FSR 4.1.2 *") == Backend::fsr4);
    CHECK(classify_provider("FSR 3.1.6") == Backend::fsr31);
    CHECK(classify_provider("3.1.6") == Backend::fsr31);
    CHECK(classify_provider("4.1.") == Backend::off);
    CHECK(classify_provider("4.1.2 Preview") == Backend::off);
    CHECK(classify_provider("FSR 3.10.0") == Backend::off);
    CHECK(classify_provider("FSR 4.x") == Backend::off);

    constexpr Extent extent{1024, 512};
    constexpr Vec2 offset = projection_offset({.25f, -.25f}, extent);
    CHECK(offset.x == 1.f / 2048 && offset.y == 1.f / 1024);
    constexpr Vec2 motion = motion_pixels({.25f, .25f}, {-.25f, -.25f}, extent);
    CHECK(motion.x == -256.f && motion.y == 128.f);

    Frame frame{0, 0, extent, extent, {.25f, -.25f}, 16.f, false};
    CHECK(valid_native_frame(frame));
    frame.output.width /= 2;
    CHECK(!valid_native_frame(frame));
    frame.output = extent;
    frame.jitter.x = std::numeric_limits<float>::quiet_NaN();
    CHECK(!valid_native_frame(frame));
    frame.jitter.x = 0.f;
    frame.delta_ms = 0;
    CHECK(!valid_native_frame(frame));
    frame.delta_ms = 16.f;

    History history;
    CHECK(history.needs_reset(frame));
    history.commit(frame);
    CHECK(history.needs_reset(frame));
    ++frame.sequence;
    CHECK(!history.needs_reset(frame));
    frame.cut = true;
    CHECK(history.needs_reset(frame));
    frame.cut = false;
    ++frame.sequence;
    CHECK(history.needs_reset(frame));
    history.commit(frame);
    ++frame.sequence;
    ++frame.generation;
    CHECK(history.needs_reset(frame));
    history.commit(frame);
    ++frame.sequence;
    frame.input = {800, 600};
    frame.output = frame.input;
    CHECK(history.needs_reset(frame));
    history.commit(frame);
    ++frame.sequence;
    history.invalidate();
    CHECK(history.needs_reset(frame));

    runtime::FrameRequest request{1, 1, 16.f, .1f, 100.f, 1.f, 0};
    CHECK(runtime::supported_extent({4096, 4096}));
    CHECK(!runtime::supported_extent({4097, 4096}));
    constexpr Extent game_scene{3072, 3072}, native_output{2560, 1440};
    const Vec2 aa_jitter{.25f, -.375f};
    const auto scene_jitter = runtime::scale_pixels(aa_jitter, native_output, game_scene);
    const auto scene_offset = projection_offset(scene_jitter, game_scene);
    const auto aa_offset = projection_offset(aa_jitter, native_output);
    CHECK(std::abs(scene_offset.x - aa_offset.x) < 1e-8f);
    CHECK(std::abs(scene_offset.y - aa_offset.y) < 1e-8f);
    const auto aa_motion = runtime::scale_pixels({12.f, -32.f}, game_scene, native_output);
    CHECK(aa_motion.x == 10.f && aa_motion.y == -15.f);
    CHECK(runtime::valid_request(request, 0, 8));
    CHECK(!runtime::valid_request(request, 1, 8));
    request.sequence = 3;
    CHECK(!runtime::valid_request(request, 1, 8));
    CHECK(runtime::input_ticket(request.sequence) == 5);
    CHECK(runtime::output_ticket(request.sequence) == 6);
    CHECK(!runtime::fence_reached(5, runtime::output_ticket(request.sequence)));
    CHECK(runtime::fence_reached(6, runtime::output_ticket(request.sequence)));
    CHECK(runtime::fence_reached(7, runtime::output_ticket(request.sequence)));
    CHECK(!runtime::fence_reached(std::numeric_limits<uint64_t>::max(), runtime::output_ticket(request.sequence)));
    request.jitter_phase = 8;
    CHECK(!runtime::valid_request(request, 2, 8));
    request.jitter_phase = 0;
    request.far_plane = std::numeric_limits<float>::infinity();
    CHECK(!runtime::valid_request(request, 2, 8));
}
