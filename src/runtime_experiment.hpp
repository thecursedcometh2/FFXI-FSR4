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
        if (enabled_) reshade::log::message(warning ? reshade::log::level::warning : reshade::log::level::info, message);
        guides_.reset();
        session_.reset();
        enabled_ = false;
        attempted = false;
        rendered = false;
        sequence_ = phase_ = 0;
        reset_ = true;
        missed_frames_ = 0;
        previous_ = {};
    }

    void begin_frame() { attempted = rendered = false; }
    void reset_history() { reset_ = true; }
    void missing_frame()
    {
        reset_ = true;
        if (ready() && ++missed_frames_ >= 2)
            stop("Experimental FSR disabled: the scene scaling draw was not found", true);
    }
    Vec2 jitter() const { return session_->jitter(phase_); }

    ID3D11ShaderResourceView* process(ID3D11DeviceContext* context, HMODULE module, Extent extent,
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
                if (!supported_extent(extent)) throw std::runtime_error("Unsupported experimental scene extent");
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
                session_ = std::make_unique<Session>(device.Get(), folder / "ffxi-fsr-runtime.exe", extent, backend);
                extent_ = extent;
                launch_time_ = now;
                return nullptr;
            }
            if (extent != extent_ || !session_->belongs_to(device.Get()))
                throw std::runtime_error("Scene size or graphics device changed");
            if (!guides_) {
                if (!session_->poll()) {
                    if (now - launch_time_ > std::chrono::seconds(30))
                        throw std::runtime_error("AMD runtime startup exceeded 30 seconds");
                    return nullptr;
                }
                guides_ = std::make_unique<Guides>(device.Get(), *session_, extent_);
                reshade::log::message(reshade::log::level::info,
                    session_->backend() == BackendChoice::fsr4 ? "Experimental FSR 4 Native AA ready"
                                                              : "Experimental FSR 3.1 Native AA ready");
                return nullptr;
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
            const bool cut = reset_ || !previous_.valid() || elapsed > 100.f ||
                             camera.projection != previous_.projection ||
                             camera.viewport != previous_.viewport || is_cut(camera, previous_);
            const auto& prior = cut ? camera : previous_;
            guides_->prepare(context, *session_, source, depth, camera, prior, jitter());
            const float a = camera.projection[2], b = camera.projection[3];
            const float near_plane = b / a;
            const float far_plane = b / (a + 1.f);
            const float fov = 2.f * std::atan(1.f / camera.projection[1]);
            const FrameRequest frame{sequence_ + 1, cut ? 1u : 0u,
                                     cut ? 16.67f : std::clamp(elapsed, 1.f, 100.f),
                                     near_plane, far_plane, fov, phase_};
            session_->render(context, frame);
            auto* result = guides_->encode(context);
            sequence_ = frame.sequence;
            phase_ = session_->advance(phase_);
            previous_ = camera;
            last_frame_ = now;
            reset_ = false;
            rendered = true;
            if (sequence_ == 1)
                reshade::log::message(reshade::log::level::info, "Experimental FSR completed its first in-game Native AA frame");
            return result;
        } catch (const std::exception& error) {
            char line[300];
            std::snprintf(line, sizeof(line), "Experimental FSR disabled: %s", error.what());
            stop(line, true);
            return nullptr;
        }
    }

    bool attempted{}, rendered{};

private:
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
    Extent extent_{};
    trace_motion::Camera previous_{};
    std::chrono::steady_clock::time_point launch_time_{}, last_frame_{};
    uint32_t sequence_{}, phase_{};
    unsigned missed_frames_{};
    bool enabled_{};
    bool reset_ = true;
};

} // namespace ffxi::runtime
