#pragma once

#include "runtime_guides.hpp"

#include <chrono>

namespace ffxi::runtime {

class Experiment {
public:
    bool enabled() const { return enabled_; }
    bool ready() const { return guides_ != nullptr; }

    void toggle()
    {
        if (enabled_) {
            stop("Experimental FSR disabled");
            return;
        }
        enabled_ = true;
        reshade::log::message(reshade::log::level::info, "Experimental FSR armed; waiting for the scene scaling draw");
    }

    void stop(const char* message, bool warning = false) noexcept
    {
        if (profile_ && (profile_->samples || worker_samples_)) log_gpu_timing();
        if (enabled_) reshade::log::message(warning ? reshade::log::level::warning : reshade::log::level::info, message);
        profile_.reset();
        guides_.reset();
        session_.reset();
        enabled_ = false;
        attempted = false;
        rendered = false;
        sequence_ = phase_ = 0;
        first_completed_ = false;
        reset_ = true;
        missed_frames_ = 0;
        slow_frames_ = 0;
        timing_ = {};
        worker_samples_ = 0;
        dispatch_ms_ = copy_ms_ = 0;
        gpu_timing_logged_ = false;
        force_copies_ = false;
        previous_ = {};
    }

    void begin_frame() { attempted = rendered = false; }
    void reset_history()
    {
        reset_ = true;
        slow_frames_ = 0;
        timing_ = {};
    }
    void missing_frame()
    {
        reset_history();
        if (ready() && ++missed_frames_ >= 2)
            stop("Experimental FSR disabled: the scene scaling draw was not found", true);
    }
    Vec2 jitter() const { return scale_pixels(session_->jitter(phase_), extent_, scene_extent_); }

    ID3D11ShaderResourceView* process(ID3D11DeviceContext* context, HMODULE module, Extent scene_extent, Extent extent,
                                     ID3D11ShaderResourceView* source, ID3D11Resource* depth,
                                     const trace_motion::Camera& camera, unsigned patched, unsigned eligible)
    {
        using Microsoft::WRL::ComPtr;
        using clock = std::chrono::steady_clock;
        const auto now = clock::now();
        attempted = true;
        try {
            ComPtr<ID3D11Device> device;
            context->GetDevice(&device);
            if (!session_) {
                if (!supported_extent(scene_extent) || !supported_extent(extent))
                    throw std::runtime_error("Unsupported experimental scene or output extent");
                wchar_t module_filename[MAX_PATH]{};
                const auto length = GetModuleFileNameW(module, module_filename, MAX_PATH);
                if (!length || length >= MAX_PATH) throw std::runtime_error("Could not locate the ReShade add-on");
                const auto folder = std::filesystem::path(module_filename).parent_path() / "ffxi-fsr-runtime";
                auto ini = folder / "runtime.ini";
                wchar_t value[32]{};
                GetPrivateProfileStringW(L"FSR", L"Backend", L"Auto", value, 32, ini.c_str());
                const std::wstring_view requested(value);
                const auto backend = requested == L"FSR31" ? BackendChoice::fsr31 :
                                     requested == L"FSR4" ? BackendChoice::fsr4 : BackendChoice::automatic;
                if (requested != L"Auto" && requested != L"FSR31" && requested != L"FSR4")
                    throw std::runtime_error("Invalid Backend in runtime.ini");
                const bool shared_uav = !force_copies_ &&
                    GetPrivateProfileIntW(L"FSR", L"SharedUav", 1, ini.c_str()) != 0;
                session_ = std::make_unique<Session>(device.Get(), folder / "ffxi-fsr-runtime.exe", extent, backend, shared_uav);
                extent_ = extent;
                scene_extent_ = scene_extent;
                launch_time_ = now;
                return nullptr;
            }
            if (extent != extent_ || scene_extent != scene_extent_ || !session_->belongs_to(device.Get()))
                throw std::runtime_error("Scene size, output size or graphics device changed");
            if (!guides_) {
                try {
                    if (!session_->poll()) {
                        if (now - launch_time_ > std::chrono::seconds(30))
                            throw std::runtime_error("AMD runtime startup exceeded 30 seconds");
                        return nullptr;
                    }
                    guides_ = std::make_unique<Guides>(device.Get(), *session_, scene_extent_, extent_);
                } catch (const std::exception& error) {
                    if (!session_->use_shared_uavs()) throw;
                    char line[300];
                    std::snprintf(line, sizeof(line), "Experimental FSR retrying with texture copies: %s", error.what());
                    reshade::log::message(reshade::log::level::warning, line);
                    session_.reset();
                    force_copies_ = true;
                    return nullptr;
                }
                profile_ = std::make_unique<GuideProfile>(device.Get());
                char sharing[100];
                std::snprintf(sharing, sizeof(sharing), "Experimental FSR shared textures: direct inputs=%u/3, output=%s",
                              guides_->direct_inputs(), session_->direct_output() ? "direct" : "copy");
                reshade::log::message(reshade::log::level::info, sharing);
                char sizes[140];
                std::snprintf(sizes, sizeof(sizes), "Experimental FSR sizes: game scene=%ux%u, Native AA input/output=%ux%u",
                              scene_extent_.width, scene_extent_.height, extent_.width, extent_.height);
                reshade::log::message(reshade::log::level::info, sizes);
                reshade::log::message(reshade::log::level::info,
                    session_->backend() == BackendChoice::fsr4 ? "Experimental FSR 4 Native AA ready"
                                                              : "Experimental FSR 3.1 Native AA ready");
                return nullptr;
            }

            if (sequence_ && !first_completed_ && session_->completed(1)) {
                first_completed_ = true;
                reshade::log::message(reshade::log::level::info, "Experimental FSR completed its first in-game Native AA frame");
            }
            missed_frames_ = 0;
            if (!camera.valid() || !patched || patched != eligible) {
                char line[170];
                std::snprintf(line, sizeof(line), "Experimental FSR disabled: incomplete world jitter (applied=%u eligible=%u)",
                              patched, eligible);
                stop(line, true);
                return nullptr;
            }

            const auto elapsed = std::chrono::duration<float, std::milli>(now - last_frame_).count();
            const bool measure = sequence_ != 0 && !reset_;
            slow_frames_ = measure && elapsed >= 100.f ? slow_frames_ + 1 : 0;
            if (slow_frames_ == 3) {
                log_timing();
                stop("Experimental FSR disabled: three consecutive frame intervals reached 100 ms", true);
                return nullptr;
            }
            const bool cut = reset_ || !previous_.valid() || elapsed > 100.f ||
                             camera.projection != previous_.projection ||
                             camera.viewport != previous_.viewport || is_cut(camera, previous_);
            const auto& prior = cut ? camera : previous_;
            const auto next = sequence_ + 1;
            const bool gpu_queries_pending = !gpu_timing_logged_ && profile_->collect(context);
            profile_->begin(context, next);
            guides_->prepare(context, *session_, source, depth, camera, prior, jitter(), *profile_);
            profile_->mark(context, GuideProfile::prepare_end);
            const float a = camera.projection[2], b = camera.projection[3];
            const float near_plane = b / a;
            const float far_plane = b / (a + 1.f);
            const float fov = 2.f * std::atan(1.f / camera.projection[1]);
            const FrameRequest frame{next, cut ? 1u : 0u,
                                     cut ? 16.67f : std::clamp(elapsed, 1.f, 100.f),
                                     near_plane, far_plane, fov, phase_};
            const auto submitted = clock::now();
            const auto worker_timing = session_->render(context, frame);
            const auto returned = clock::now();
            profile_->mark(context, GuideProfile::encode_start);
            auto* result = guides_->encode(context);
            profile_->mark(context, GuideProfile::encode_end);
            profile_->finish(context, true);
            if (profile_frame(worker_timing.sequence) && worker_timing.sequence == sequence_) {
                ++worker_samples_;
                dispatch_ms_ += worker_timing.dispatch_ms;
                copy_ms_ += worker_timing.copy_ms;
            }
            if (next > last_profile_frame && (!gpu_queries_pending || next > last_profile_frame + 8))
                log_gpu_timing();
            if (measure && timing_.samples < 8) {
                timing_.period += elapsed;
                timing_.prepare += milliseconds(submitted - now);
                timing_.submission += milliseconds(returned - submitted);
                timing_.encode += milliseconds(clock::now() - returned);
                if (++timing_.samples == 8) log_timing();
            }
            sequence_ = frame.sequence;
            phase_ = session_->advance(phase_);
            previous_ = camera;
            last_frame_ = now;
            reset_ = false;
            rendered = true;
            if (sequence_ == 1)
                reshade::log::message(reshade::log::level::info, "Experimental FSR queued its first in-game Native AA frame");
            return result;
        } catch (const std::exception& error) {
            if (profile_) profile_->finish(context, false);
            char line[300];
            std::snprintf(line, sizeof(line), "Experimental FSR disabled: %s", error.what());
            stop(line, true);
            return nullptr;
        }
    }

    bool attempted{}, rendered{};

private:
    void log_gpu_timing() noexcept
    {
        if (gpu_timing_logged_) return;
        gpu_timing_logged_ = true;
        const auto guides = double(std::max(1u, profile_->samples));
        const auto worker = double(std::max(1u, worker_samples_));
        char line[300];
        std::snprintf(line, sizeof(line),
                      "Experimental FSR GPU timings (%ux%u, averages in ms): D3D11 samples=%u guide prep=%.3f input copies=%.3f encode=%.3f; D3D12 samples=%u FSR dispatch=%.3f output copy=%.3f",
                      extent_.width, extent_.height, profile_->samples, profile_->prepare_ms / guides,
                      profile_->copies_ms / guides, profile_->encode_ms / guides,
                      worker_samples_, dispatch_ms_ / worker, copy_ms_ / worker);
        reshade::log::message(reshade::log::level::info, line);
    }

    static float milliseconds(std::chrono::steady_clock::duration value)
    {
        return std::chrono::duration<float, std::milli>(value).count();
    }

    void log_timing() const
    {
        if (!timing_.samples) return;
        const auto samples = static_cast<float>(timing_.samples);
        char line[225];
        std::snprintf(line, sizeof(line),
                      "Experimental FSR timings (%ux%u, %u frames, averages in ms): interval=%.1f prepare=%.1f CPU submission=%.1f encode=%.1f",
                      extent_.width, extent_.height, timing_.samples, timing_.period / samples, timing_.prepare / samples,
                      timing_.submission / samples, timing_.encode / samples);
        reshade::log::message(reshade::log::level::info, line);
    }

    static bool is_cut(const trace_motion::Camera& current, const trace_motion::Camera& previous)
    {
        std::array<trace_motion::Float4, 3> relative{};
        if (!trace_motion::relative_view(current, previous, relative)) return true;
        const float trace = relative[0][0] + relative[1][1] + relative[2][2];
        const float translation = std::hypot(relative[0][3], relative[1][3], relative[2][3]);
        return trace < 2.5f || translation > 20.f;
    }

    std::unique_ptr<Session> session_;
    std::unique_ptr<Guides> guides_;
    std::unique_ptr<GuideProfile> profile_;
    Extent extent_{};
    Extent scene_extent_{};
    trace_motion::Camera previous_{};
    std::chrono::steady_clock::time_point launch_time_{}, last_frame_{};
    uint32_t sequence_{}, phase_{};
    unsigned missed_frames_{}, slow_frames_{};
    struct Timings {
        unsigned samples{};
        float period{}, prepare{}, submission{}, encode{};
    } timing_;
    bool enabled_{};
    bool first_completed_{};
    bool gpu_timing_logged_{};
    bool force_copies_{};
    unsigned worker_samples_{};
    double dispatch_ms_{}, copy_ms_{};
    bool reset_ = true;
};

} // namespace ffxi::runtime
