#include <reshade.hpp>

#include <array>
#include <atomic>
#include <cstdio>
#include <mutex>

namespace {

namespace api = reshade::api;
using Event = reshade::addon_event;
using Level = reshade::log::level;
using U64 = unsigned long long;

struct Surface {
    uint64_t id{};
    uint32_t width{};
    uint32_t height{};
    uint32_t format{};
    uint32_t samples{};
    uint32_t view_format{};
};

Surface surface(api::device* device, api::resource resource)
{
    if (!resource.handle) return {};
    const auto desc = device->get_resource_desc(resource);
    if (desc.type != api::resource_type::texture_2d && desc.type != api::resource_type::surface)
        return {resource.handle};
    return {resource.handle, desc.texture.width, desc.texture.height,
            static_cast<uint32_t>(desc.texture.format), desc.texture.samples};
}

Surface view_surface(api::device* device, api::resource_view view)
{
    if (!view.handle) return {};
    auto result = surface(device, device->get_resource_from_view(view));
    result.view_format = static_cast<uint32_t>(device->get_resource_view_desc(view).format);
    return result;
}

enum class Kind { pass, viewport, depth_clear, copy, pixel_input, draw };

struct Entry {
    Kind kind{};
    Surface first, second;
    api::viewport viewport;
    uint64_t vertex_shader{};
    uint64_t pixel_shader{};
    uint64_t blend{};
    uint64_t depth_state{};
    uint32_t draws{};
    uint32_t target_count{};
    float clear_depth{};
};

struct Capture {
    std::array<Entry, 8192> entries;
    size_t count{};
    size_t omitted{};
    api::swapchain* swapchain{};
    uint64_t vertex_shader{};
    uint64_t pixel_shader{};
    uint64_t blend{};
    uint64_t depth_state{};
    Surface initial_backbuffer;
};

SRWLOCK capture_lock = SRWLOCK_INIT;
std::atomic<uint64_t> active_context{};
Capture capture;
bool f8_down{};

struct Lock {
    void lock() { AcquireSRWLockExclusive(&capture_lock); }
    void unlock() { ReleaseSRWLockExclusive(&capture_lock); }
};

Lock lock;

bool recording(api::command_list* command)
{
    const auto context = active_context.load(std::memory_order_relaxed);
    return context != 0 && command->get_native() == context;
}

void append(Entry entry)
{
    if (capture.count < capture.entries.size()) capture.entries[capture.count++] = entry;
    else ++capture.omitted;
}

void describe(const Surface& s, char (&buffer)[96])
{
    std::snprintf(buffer, sizeof(buffer), "%llx %ux%u fmt=%u view=%u samples=%u",
                  static_cast<U64>(s.id), s.width, s.height, s.format, s.view_format, s.samples);
}

void finish_capture()
{
    char line[320];
    char first[96], second[96];
    describe(capture.initial_backbuffer, first);
    std::snprintf(line, sizeof(line), "FFXI trace begin [backbuffer=%s]", first);
    reshade::log::message(Level::info, line);
    for (size_t i = 0; i < capture.count; ++i) {
        const auto& event = capture.entries[i];
        describe(event.first, first);
        describe(event.second, second);
        switch (event.kind) {
        case Kind::pass:
            std::snprintf(line, sizeof(line), "OM [RTVs=%u first=%s] [depth=%s]", event.target_count, first, second);
            break;
        case Kind::viewport:
            std::snprintf(line, sizeof(line), "Viewport %.1f %.1f %.1f %.1f depth %.6f to %.6f",
                          event.viewport.x, event.viewport.y, event.viewport.width, event.viewport.height,
                          event.viewport.min_depth, event.viewport.max_depth);
            break;
        case Kind::depth_clear:
            std::snprintf(line, sizeof(line), "Depth clear value=%.7f [depth=%s]", event.clear_depth, first);
            break;
        case Kind::copy:
            std::snprintf(line, sizeof(line), "Copy [source=%s] [destination=%s]", first, second);
            break;
        case Kind::pixel_input:
            std::snprintf(line, sizeof(line), "PS SRV slot 0 [source=%s]", first);
            break;
        case Kind::draw:
            std::snprintf(line, sizeof(line), "Draws=%u VS=%llx PS=%llx blend=%llx depth_state=%llx",
                          event.draws, static_cast<U64>(event.vertex_shader), static_cast<U64>(event.pixel_shader),
                          static_cast<U64>(event.blend), static_cast<U64>(event.depth_state));
            break;
        }
        reshade::log::message(Level::info, line);
    }
    std::snprintf(line, sizeof(line), "FFXI trace end [events=%zu omitted=%zu]", capture.count, capture.omitted);
    reshade::log::message(capture.omitted ? Level::warning : Level::info, line);
}

void present(api::command_queue* queue, api::swapchain* swapchain, const api::rect*, const api::rect*,
             uint32_t, const api::rect*)
{
    if (queue->get_device()->get_api() != api::device_api::d3d11) return;
    std::scoped_lock guard(lock);
    if (capture.swapchain == swapchain) {
        active_context.store(0, std::memory_order_relaxed);
        capture.swapchain = nullptr;
        finish_capture();
    }
    if (GetForegroundWindow() != swapchain->get_hwnd()) return;
    const bool down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (down && !f8_down && !capture.swapchain) {
        capture.count = capture.omitted = 0;
        capture.vertex_shader = capture.pixel_shader = capture.blend = capture.depth_state = 0;
        capture.initial_backbuffer = surface(queue->get_device(), swapchain->get_current_back_buffer());
        capture.swapchain = swapchain;
        active_context.store(queue->get_native(), std::memory_order_relaxed);
    }
    f8_down = down;
}

void destroy_swapchain(api::swapchain* swapchain, bool)
{
    std::scoped_lock guard(lock);
    if (capture.swapchain != swapchain) return;
    active_context.store(0, std::memory_order_relaxed);
    capture.swapchain = nullptr;
    reshade::log::message(Level::warning, "FFXI trace cancelled because the swap chain was destroyed or resized");
}

void targets(api::command_list* command, uint32_t count, const api::resource_view* rtvs, api::resource_view depth)
{
    if (!recording(command)) return;
    std::scoped_lock guard(lock);
    if (!recording(command)) return;
    auto* device = command->get_device();
    Entry entry{};
    entry.kind = Kind::pass;
    entry.target_count = count;
    entry.first = view_surface(device, count && rtvs ? rtvs[0] : api::resource_view{});
    entry.second = view_surface(device, depth);
    append(entry);
}

void viewports(api::command_list* command, uint32_t first, uint32_t count, const api::viewport* list)
{
    if (!recording(command) || first != 0 || !count || !list) return;
    std::scoped_lock guard(lock);
    if (!recording(command)) return;
    Entry entry{};
    entry.kind = Kind::viewport;
    entry.viewport = list[0];
    append(entry);
}

void pipeline(api::command_list* command, api::pipeline_stage stages, api::pipeline state)
{
    if (!recording(command)) return;
    std::scoped_lock guard(lock);
    if (!recording(command)) return;
    if ((stages & api::pipeline_stage::vertex_shader) != api::pipeline_stage{0}) capture.vertex_shader = state.handle;
    if ((stages & api::pipeline_stage::pixel_shader) != api::pipeline_stage{0}) capture.pixel_shader = state.handle;
    if ((stages & api::pipeline_stage::output_merger) != api::pipeline_stage{0}) capture.blend = state.handle;
    if ((stages & api::pipeline_stage::depth_stencil) != api::pipeline_stage{0}) capture.depth_state = state.handle;
}

void descriptors(api::command_list* command, api::shader_stage stages, api::pipeline_layout, uint32_t,
                 const api::descriptor_table_update& update)
{
    if (!recording(command) || (stages & api::shader_stage::pixel) == api::shader_stage{0} ||
        update.type != api::descriptor_type::shader_resource_view || update.binding != 0 ||
        !update.count || !update.descriptors) return;
    std::scoped_lock guard(lock);
    if (!recording(command)) return;
    const auto view = static_cast<const api::resource_view*>(update.descriptors)[0];
    const auto input = view_surface(command->get_device(), view);
    // Track slot-zero topology changes. Consecutive repetitions add no evidence.
    if (capture.count && capture.entries[capture.count - 1].kind == Kind::pixel_input &&
        capture.entries[capture.count - 1].first.id == input.id) return;
    Entry entry{};
    entry.kind = Kind::pixel_input;
    entry.first = input;
    append(entry);
}

void draw_marker(api::command_list* command)
{
    if (!recording(command)) return;
    std::scoped_lock guard(lock);
    if (!recording(command)) return;
    if (capture.count && capture.omitted == 0) {
        auto& last = capture.entries[capture.count - 1];
        if (last.kind == Kind::draw && last.vertex_shader == capture.vertex_shader &&
            last.pixel_shader == capture.pixel_shader && last.blend == capture.blend &&
            last.depth_state == capture.depth_state) {
            ++last.draws;
            return;
        }
    }
    Entry entry{};
    entry.kind = Kind::draw;
    entry.vertex_shader = capture.vertex_shader;
    entry.pixel_shader = capture.pixel_shader;
    entry.blend = capture.blend;
    entry.depth_state = capture.depth_state;
    entry.draws = 1;
    append(entry);
}

bool draw(api::command_list* command, uint32_t, uint32_t, uint32_t, uint32_t)
{
    draw_marker(command);
    return false;
}

bool draw_indexed(api::command_list* command, uint32_t, uint32_t, uint32_t, int32_t, uint32_t)
{
    draw_marker(command);
    return false;
}

bool depth_clear(api::command_list* command, api::resource_view depth, const float* value, const uint8_t*,
                 uint32_t, const api::rect*)
{
    if (!recording(command) || !value) return false;
    std::scoped_lock guard(lock);
    if (!recording(command)) return false;
    Entry entry{};
    entry.kind = Kind::depth_clear;
    entry.first = view_surface(command->get_device(), depth);
    entry.clear_depth = *value;
    append(entry);
    return false;
}

bool copy(api::command_list* command, api::resource source, api::resource dest)
{
    if (!recording(command)) return false;
    std::scoped_lock guard(lock);
    if (!recording(command)) return false;
    auto* device = command->get_device();
    Entry entry{};
    entry.kind = Kind::copy;
    entry.first = surface(device, source);
    entry.second = surface(device, dest);
    append(entry);
    return false;
}

bool copy_region(api::command_list* command, api::resource source, uint32_t, const api::subresource_box*,
                 api::resource dest, uint32_t, const api::subresource_box*, api::filter_mode)
{
    return copy(command, source, dest);
}

} // namespace

extern "C" __declspec(dllexport) const char* NAME = "FFXI Pass Trace";
extern "C" __declspec(dllexport) const char* DESCRIPTION = "Captures one D3D11 frame's pass metadata with F8";

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        if (!reshade::register_addon(module)) return FALSE;
        reshade::register_event<Event::present>(present);
        reshade::register_event<Event::destroy_swapchain>(destroy_swapchain);
        reshade::register_event<Event::bind_render_targets_and_depth_stencil>(targets);
        reshade::register_event<Event::bind_viewports>(viewports);
        reshade::register_event<Event::bind_pipeline>(pipeline);
        reshade::register_event<Event::push_descriptors>(descriptors);
        reshade::register_event<Event::draw>(draw);
        reshade::register_event<Event::draw_indexed>(draw_indexed);
        reshade::register_event<Event::clear_depth_stencil_view>(depth_clear);
        reshade::register_event<Event::copy_resource>(copy);
        reshade::register_event<Event::copy_texture_region>(copy_region);
    } else if (reason == DLL_PROCESS_DETACH) {
        reshade::unregister_addon(module);
    }
    return TRUE;
}
