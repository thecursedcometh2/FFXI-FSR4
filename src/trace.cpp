#include <reshade.hpp>

#include "trace_image.hpp"
#include "trace_constants.hpp"
#include "trace_shader.hpp"
#include "trace_jitter.hpp"
#include "runtime_experiment.hpp"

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

struct ShaderSample {
    uint64_t shader{};
    unsigned last_draw{};
    unsigned count{};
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
    Surface current_target;
    Surface scene_target;
    Microsoft::WRL::ComPtr<ID3D11Resource> scene_depth;
    Surface pixel_input;
    uint64_t image_stamp{};
    uint64_t image_output{};
    bool output_pending{};
    bool source_saved{};
    bool depth_saved{};
    bool output_saved{};
    bool constants_requested{};
    bool shader_assembly_requested{};
    bool raw_depth_requested{};
    unsigned burst_frame{};
    bool jitter_pair{};
    bool experiment_frame{};
    trace_jitter::Probe jitter;
    trace_motion::Camera camera;
    trace_motion::Camera previous_camera;
    unsigned scene_draws{};
    unsigned constant_samples{};
    unsigned constant_slots{};
    std::array<ShaderSample, 8> shader_samples{};
};

SRWLOCK capture_lock = SRWLOCK_INIT;
std::atomic<uint64_t> active_context{};
Capture capture;
bool f8_down{};
bool f9_down{};
bool f10_down{};
bool reprojection_key_down{};
bool burst_keys_down{};
bool jitter_keys_down{};
bool experiment_keys_down{};
HMODULE addon_module{};
ffxi::runtime::Experiment experiment;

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
    if (capture.experiment_frame) return;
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
    const bool follow_burst = capture.swapchain == swapchain && capture.burst_frame == 1;
    const bool follow_jitter = follow_burst && capture.jitter_pair;
    if (capture.swapchain == swapchain) {
        active_context.store(0, std::memory_order_relaxed);
        capture.swapchain = nullptr;
        capture.scene_depth.Reset();
        if (capture.raw_depth_requested) {
            char message[210];
            std::snprintf(message, sizeof(message),
                          "FFXI reprojection capture [prefix=ffxi-trace-%lu-%llu scene=%s device-depth=%s burst_frame=%u]",
                          GetCurrentProcessId(), static_cast<U64>(capture.image_stamp),
                          capture.source_saved ? "saved" : "missing", capture.depth_saved ? "saved" : "missing", capture.burst_frame);
            reshade::log::message(capture.source_saved && capture.depth_saved ? Level::info : Level::warning, message);
        } else if (capture.image_stamp) {
            if (capture.source_saved && capture.output_saved) {
                char message[140];
                std::snprintf(message, sizeof(message),
                              "FFXI images saved in %%TEMP%% as ffxi-trace-%lu-%llu-scene.bmp and -scaled.bmp",
                              GetCurrentProcessId(), static_cast<U64>(capture.image_stamp));
                reshade::log::message(Level::info, message);
            } else {
                reshade::log::message(Level::warning, "FFXI image capture incomplete: scene scaling signature not found or image write failed");
            }
            reshade::log::message(capture.depth_saved ? Level::info : Level::warning,
                                 capture.depth_saved ? "FFXI depth preview saved as the matching -depth.bmp"
                                                     : "FFXI depth preview unavailable: D24S8 readback or image write failed");
        }
        if (capture.constants_requested) {
            char message[144];
            std::snprintf(message, sizeof(message), "FFXI constants end [samples=%u readable_slots=%u scene_draws=%u]",
                          capture.constant_samples, capture.constant_slots, capture.scene_draws);
            reshade::log::message(capture.constant_slots ? Level::info : Level::warning, message);
        }
        if (capture.jitter_pair) {
            char message[210];
            std::snprintf(message, sizeof(message),
                          "FFXI jitter test [frame=%u dx=%.3f dy=%.3f mirrored=%u eligible=%u applied=%u]",
                          capture.burst_frame, capture.burst_frame == 2 ? double(trace_jitter::offset_x) : 0.0,
                          capture.burst_frame == 2 ? double(trace_jitter::offset_y) : 0.0,
                          capture.jitter.mirrored, capture.jitter.eligible, capture.jitter.applied);
            reshade::log::message(Level::info, message);
            capture.jitter.reset();
        }
        if (capture.experiment_frame) {
            if (!experiment.rendered) experiment.missing_frame();
            capture.jitter.reset();
        } else if (!capture.burst_frame) {
            finish_capture();
        }
    }
    if (GetForegroundWindow() != swapchain->get_hwnd()) return;
    const bool experiment_down = (GetAsyncKeyState(VK_OEM_3) & 0x8000) != 0 &&
                                 (GetAsyncKeyState(VK_F4) & 0x8000) != 0;
    if (experiment_down && !experiment_keys_down && !capture.swapchain) experiment.toggle();
    experiment_keys_down = experiment_down;
    const bool down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    const bool image_down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    const bool reprojection_down = (GetAsyncKeyState(VK_F12) & 0x8000) != 0;
    const bool reprojection_pressed = reprojection_down && !reprojection_key_down;
    const bool burst_down = (GetAsyncKeyState(VK_OEM_3) & 0x8000) != 0 &&
                            (GetAsyncKeyState(VK_F2) & 0x8000) != 0;
    const bool jitter_down = (GetAsyncKeyState(VK_OEM_3) & 0x8000) != 0 &&
                              (GetAsyncKeyState(VK_F3) & 0x8000) != 0;
    const bool start_jitter = jitter_down && !jitter_keys_down;
    const bool start_burst = (burst_down && !burst_keys_down) || start_jitter;
    const bool reprojection_requested = reprojection_pressed || start_burst || follow_burst;
    const bool image_requested = (image_down && !f9_down) || reprojection_requested;
    const bool constants_down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    const bool constants_requested = (constants_down && !f10_down) || reprojection_requested;
    const bool diagnostic = (down && !f8_down) || image_requested || constants_requested;
    if ((diagnostic || experiment.enabled()) && !capture.swapchain) {
        capture.experiment_frame = experiment.enabled() && !diagnostic;
        if (experiment.enabled()) {
            experiment.begin_frame();
            if (diagnostic) experiment.reset_history();
        }
        if (capture.experiment_frame && experiment.ready()) {
            const auto jitter = experiment.jitter();
            capture.jitter.begin(queue->get_device(), jitter.x, jitter.y);
        }
        capture.constants_requested = constants_requested;
        capture.shader_assembly_requested = constants_down && !f10_down && !reprojection_requested;
        capture.raw_depth_requested = reprojection_requested;
        capture.burst_frame = follow_burst ? 2u : (start_burst ? 1u : 0u);
        capture.jitter_pair = follow_jitter || (!follow_burst && start_jitter);
        if (follow_jitter) capture.jitter.begin(queue->get_device());
        capture.previous_camera = follow_burst ? capture.camera : trace_motion::Camera{};
        capture.camera = {};
        capture.scene_draws = capture.constant_samples = capture.constant_slots = 0;
        capture.shader_samples.fill({});
        if (constants_requested) reshade::log::message(Level::info, "FFXI constants begin");
        capture.current_target = capture.scene_target = capture.pixel_input = {};
        capture.image_stamp = image_requested ? std::max<uint64_t>(GetTickCount64(), capture.image_stamp + 1) : 0;
        capture.image_output = 0;
        capture.output_pending = capture.source_saved = capture.output_saved = capture.depth_saved = false;
        capture.count = capture.omitted = 0;
        capture.vertex_shader = capture.pixel_shader = capture.blend = capture.depth_state = 0;
        capture.initial_backbuffer = surface(queue->get_device(), swapchain->get_current_back_buffer());
        capture.swapchain = swapchain;
        active_context.store(queue->get_native(), std::memory_order_relaxed);
    }
    f8_down = down;
    f9_down = image_down;
    f10_down = constants_down;
    reprojection_key_down = reprojection_down;
    burst_keys_down = burst_down;
    jitter_keys_down = jitter_down;
}

void destroy_swapchain(api::swapchain* swapchain, bool)
{
    std::scoped_lock guard(lock);
    if (capture.swapchain != swapchain) return;
    active_context.store(0, std::memory_order_relaxed);
    capture.swapchain = nullptr;
    capture.scene_depth.Reset();
    capture.jitter.reset();
    if (capture.experiment_frame) experiment.stop("Experimental FSR disabled after swap-chain change", true);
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
    capture.current_target = entry.first;
    if (entry.first.width && entry.first.width == entry.second.width &&
        entry.first.height == entry.second.height &&
        (entry.first.width > capture.initial_backbuffer.width || entry.first.height > capture.initial_backbuffer.height)) {
        capture.scene_target = entry.first;
        if ((capture.image_stamp && !capture.image_output) ||
            (capture.experiment_frame && !experiment.attempted)) {
            auto* native_depth = reinterpret_cast<ID3D11DepthStencilView*>(static_cast<uintptr_t>(depth.handle));
            native_depth->GetResource(capture.scene_depth.ReleaseAndGetAddressOf());
        }
    }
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
    capture.pixel_input = input;
    // Track slot-zero topology changes. Consecutive repetitions add no evidence.
    if (capture.count && capture.entries[capture.count - 1].kind == Kind::pixel_input &&
        capture.entries[capture.count - 1].first.id == input.id) return;
    Entry entry{};
    entry.kind = Kind::pixel_input;
    entry.first = input;
    append(entry);
}

void capture_images(api::command_list* command)
{
    auto* native = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(command->get_native()));
    const auto& target = capture.current_target;
    if (capture.output_pending) {
        capture.output_pending = false;
        if (target.id == capture.image_output) {
            Microsoft::WRL::ComPtr<ID3D11RenderTargetView> view;
            native->OMGetRenderTargets(1, &view, nullptr);
            Microsoft::WRL::ComPtr<ID3D11Resource> resource;
            if (view) view->GetResource(&resource);
            if (reinterpret_cast<uintptr_t>(resource.Get()) == target.id)
                capture.output_saved = trace_image::save(native, resource.Get(), capture.image_stamp, L"scaled");
        }
        return;
    }
    if (!capture.image_output && target.id && target.id != capture.initial_backbuffer.id &&
        target.width == capture.initial_backbuffer.width &&
        target.height == capture.initial_backbuffer.height && capture.pixel_input.id &&
        capture.pixel_input.id == capture.scene_target.id) {
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
        native->PSGetShaderResources(0, 1, &view);
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        if (view) view->GetResource(&resource);
        if (reinterpret_cast<uintptr_t>(resource.Get()) != capture.pixel_input.id) return;
        capture.image_output = target.id;
        capture.source_saved = trace_image::save(native, resource.Get(), capture.image_stamp, L"scene");
        capture.depth_saved = trace_image::save(native, capture.scene_depth.Get(), capture.image_stamp,
            capture.raw_depth_requested ? L"device-depth" : L"depth",
            capture.raw_depth_requested ? trace_image::Mode::depth_bits : trace_image::Mode::depth_preview);
        if (capture.burst_frame == 2 && !capture.jitter_pair) {
            const auto* error = trace_motion::save(native, capture.scene_depth.Get(), capture.camera,
                                                   capture.previous_camera, capture.image_stamp);
            char message[180];
            std::snprintf(message, sizeof(message), "FFXI GPU camera motion [status=%s]",
                          error ? error : "saved as matching -camera-motion.bin");
            reshade::log::message(error ? Level::warning : Level::info, message);
        }
        capture.scene_depth.Reset();
        capture.output_pending = capture.source_saved && !capture.raw_depth_requested;
    }
}

void capture_constants(api::command_list* command)
{
    if (!capture.scene_target.id || capture.current_target.id != capture.scene_target.id) return;
    ++capture.scene_draws;
    if (!capture.vertex_shader || capture.constant_samples == 16) return;

    if (capture.burst_frame) {
        if (capture.constant_slots || capture.scene_draws % 4 != 0 || capture.constant_samples >= 8) return;
        auto* native = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(command->get_native()));
        ++capture.constant_samples;
        capture.constant_slots = trace_constants::log_vertex(native, capture.vertex_shader, capture.scene_draws, &capture.camera);
        if (capture.constant_slots) {
            D3D11_VIEWPORT viewport{};
            UINT count = 1;
            native->RSGetViewports(&count, &viewport);
            if (count) {
                if (viewport.MinDepth == 0.f && viewport.MaxDepth == 1.f)
                    capture.camera.viewport = {viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height};
                char message[160];
                std::snprintf(message, sizeof(message), "FFXI camera viewport [%.3f %.3f %.3f %.3f %.7f %.7f]",
                              double(viewport.TopLeftX), double(viewport.TopLeftY), double(viewport.Width),
                              double(viewport.Height), double(viewport.MinDepth), double(viewport.MaxDepth));
                reshade::log::message(Level::info, message);
            }
        }
        return;
    }

    // Capture two separated draws per vertex shader so object-specific rows can
    // be distinguished from rows that remain stable across the frame.
    for (auto& sample : capture.shader_samples) {
        if (sample.shader && sample.shader != capture.vertex_shader) continue;
        if (sample.count == 2 || (sample.count && capture.scene_draws - sample.last_draw < 16)) return;
        sample.shader = capture.vertex_shader;
        sample.last_draw = capture.scene_draws;
        ++sample.count;
        ++capture.constant_samples;
        auto* native = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(command->get_native()));
        capture.constant_slots += trace_constants::log_vertex(native, sample.shader, sample.last_draw);
        if (capture.shader_assembly_requested && sample.count == 1)
            trace_shader::log_disassembly(native, sample.shader);
        return;
    }
}

void draw_marker(api::command_list* command)
{
    if (!recording(command)) return;
    std::scoped_lock guard(lock);
    if (!recording(command)) return;
    if (capture.image_stamp && (!capture.image_output || capture.output_pending))
        capture_images(command);
    if (capture.constants_requested) capture_constants(command);
    if (capture.experiment_frame) return;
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

template<class Draw>
bool draw_jittered(api::command_list* command, Draw&& issue)
{
    if (!recording(command)) return false;
    std::scoped_lock guard(lock);
    if (!recording(command) || !capture.scene_target.id) return false;
    auto* native = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(command->get_native()));
    const auto& target = capture.current_target;
    if (capture.experiment_frame && experiment.enabled() && !experiment.attempted &&
        target.id && target.id != capture.initial_backbuffer.id &&
        target.width == capture.initial_backbuffer.width && target.height == capture.initial_backbuffer.height &&
        capture.pixel_input.id == capture.scene_target.id) {
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> original;
        native->PSGetShaderResources(0, 1, &original);
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        if (original) original->GetResource(&resource);
        if (reinterpret_cast<uintptr_t>(resource.Get()) != capture.scene_target.id) return false;
        auto* replacement = experiment.process(native, addon_module,
            {capture.scene_target.width, capture.scene_target.height}, original.Get(),
            capture.scene_depth.Get(), capture.jitter.camera, capture.jitter.applied, capture.jitter.eligible);
        capture.scene_depth.Reset();
        if (!replacement) return false;
        native->PSSetShaderResources(0, 1, &replacement);
        issue(native);
        auto* restore = original.Get();
        native->PSSetShaderResources(0, 1, &restore);
        return true;
    }
    const bool jittering = (capture.jitter_pair && capture.burst_frame == 2) ||
                           (capture.experiment_frame && experiment.ready() && !experiment.attempted);
    if (!jittering || target.id != capture.scene_target.id) return false;
    return capture.jitter.draw(native, capture.vertex_shader, capture.scene_target.width,
                               capture.scene_target.height, issue);
}

bool draw(api::command_list* command, uint32_t count, uint32_t instances, uint32_t first, uint32_t first_instance)
{
    draw_marker(command);
    return draw_jittered(command, [&](ID3D11DeviceContext* context) {
        if (instances == 1 && first_instance == 0) context->Draw(count, first);
        else context->DrawInstanced(count, instances, first, first_instance);
    });
}

bool draw_indexed(api::command_list* command, uint32_t count, uint32_t instances, uint32_t first,
                  int32_t base, uint32_t first_instance)
{
    draw_marker(command);
    return draw_jittered(command, [&](ID3D11DeviceContext* context) {
        if (instances == 1 && first_instance == 0) context->DrawIndexed(count, first, base);
        else context->DrawIndexedInstanced(count, instances, first, base, first_instance);
    });
}

void map_buffer(api::device* device, api::resource resource, uint64_t offset, uint64_t,
                api::map_access access, void** data)
{
    if (!active_context.load(std::memory_order_relaxed)) return;
    std::scoped_lock guard(lock);
    capture.jitter.map(device, resource, offset, access, data);
}

void unmap_buffer(api::device* device, api::resource resource)
{
    if (!active_context.load(std::memory_order_relaxed)) return;
    std::scoped_lock guard(lock);
    capture.jitter.unmap(device, resource);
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
        addon_module = module;
        reshade::register_event<Event::present>(present);
        reshade::register_event<Event::destroy_swapchain>(destroy_swapchain);
        reshade::register_event<Event::bind_render_targets_and_depth_stencil>(targets);
        reshade::register_event<Event::bind_viewports>(viewports);
        reshade::register_event<Event::init_pipeline>(trace_shader::remember);
        reshade::register_event<Event::bind_pipeline>(pipeline);
        reshade::register_event<Event::push_descriptors>(descriptors);
        reshade::register_event<Event::map_buffer_region>(map_buffer);
        reshade::register_event<Event::unmap_buffer_region>(unmap_buffer);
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
