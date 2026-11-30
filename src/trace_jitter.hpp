#pragma once

#include "trace_shader.hpp"
#include "trace_motion.hpp"

#include <array>
#include <atomic>
#include <cmath>
#include <cstring>

namespace trace_jitter {

inline constexpr float offset_x = 0.75f;
inline constexpr float offset_y = -0.75f;
inline constexpr GUID perspective_key{0x1163fdf4, 0x30bf, 0x425c, {0xbb, 0x5c, 0x28, 0xbb, 0x29, 0xdc, 0xad, 0x57}};

class Probe {
public:
    void begin(reshade::api::device* device, float x = offset_x, float y = offset_y, bool stage_uploads = false)
    {
        reset();
        device_ = device;
        thread_ = GetCurrentThreadId();
        x_ = x;
        y_ = y;
        stage_uploads_ = stage_uploads;
    }

    void reset()
    {
        device_ = nullptr;
        for (auto& entry : mirrors_) {
            entry.valid = false;
            // An upload already exposed to the game still needs its writeback.
            if (entry.redirected) continue;
            entry.source.Reset();
            entry.mapped = nullptr;
        }
        shaders_.fill({});
        replacement_.Reset();
        replacement_size_ = 0;
        mirrored = eligible = applied = 0;
        camera = {};
    }

    bool pending_uploads() const { return pending_.load(std::memory_order_relaxed) != 0; }

    void map(reshade::api::device* device, reshade::api::resource resource, uint64_t offset,
             reshade::api::map_access access, void** data)
    {
        if (!accepts(device) || !resource.handle) return;
        auto* source = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(resource.handle));
        const bool discard = offset == 0 && access == reshade::api::map_access::write_discard && data && *data;
        for (auto& entry : mirrors_) {
            if (entry.source.Get() == source) {
                if (entry.redirected) return;
                entry.valid = false;
                entry.mapped = nullptr;
                if (discard) map_upload(entry, data);
                return;
            }
        }
        if (!discard) return;
        D3D11_BUFFER_DESC desc{};
        source->GetDesc(&desc);
        if (desc.Usage != D3D11_USAGE_DYNAMIC || !(desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) ||
            desc.ByteWidth < 188 * 16 || desc.ByteWidth > capacity) return;
        for (auto& entry : mirrors_) {
            if (entry.source) continue;
            entry.source = source;
            entry.size = desc.ByteWidth;
            map_upload(entry, data);
            return;
        }
    }

    void unmap(reshade::api::device* device, reshade::api::resource resource)
    {
        const bool tracking = accepts(device);
        if (!tracking && !pending_uploads()) return;
        for (auto& entry : mirrors_) {
            if (!entry.mapped || reinterpret_cast<uintptr_t>(entry.source.Get()) != resource.handle) continue;
            if (entry.redirected) {
                std::memcpy(entry.mapped, entry.bytes.data(), entry.size);
                entry.redirected = false;
                pending_.fetch_sub(1, std::memory_order_relaxed);
            } else {
                if (!tracking) return;
                std::memcpy(entry.bytes.data(), entry.mapped, entry.size);
            }
            entry.mapped = nullptr;
            entry.valid = tracking;
            if (tracking) ++mirrored;
            else entry.source.Reset();
            return;
        }
    }

    template<class Draw>
    bool draw(ID3D11DeviceContext* context, uint64_t shader, uint32_t width, uint32_t height, Draw&& issue)
    {
        if (!device_ || GetCurrentThreadId() != thread_ || !shader || !width || !height ||
            !perspective_shader(context, shader)) return false;
        ++eligible;

        Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
        if (FAILED(context->QueryInterface(IID_PPV_ARGS(&context1)))) return false;
        Microsoft::WRL::ComPtr<ID3D11Buffer> original;
        UINT first = 0, count = 0;
        context1->VSGetConstantBuffers1(0, 1, &original, &first, &count);
        if (!original || first != 0) return false;

        for (const auto& entry : mirrors_) {
            if (!entry.valid || entry.source.Get() != original.Get() || count < entry.size / 16) continue;
            std::array<std::array<float, 4>, 4> projection{};
            std::memcpy(projection.data(), entry.bytes.data() + 35 * 16, sizeof(projection));
            if (!(projection[0][0] > 0.f && projection[1][1] > 0.f && projection[2][3] < 0.f) ||
                projection[3] != std::array<float, 4>{0.f, 0.f, -1.f, 0.f}) return false;

            D3D11_VIEWPORT viewport{};
            UINT viewport_count = 1;
            context->RSGetViewports(&viewport_count, &viewport);
            if (viewport_count != 1 || viewport.Width != float(width) || viewport.Height != float(height))
                return false;

            if (!replacement_ || replacement_size_ != entry.size) {
                Microsoft::WRL::ComPtr<ID3D11Device> device;
                context->GetDevice(&device);
                D3D11_BUFFER_DESC desc{};
                desc.ByteWidth = entry.size;
                desc.Usage = D3D11_USAGE_DYNAMIC;
                desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                if (FAILED(device->CreateBuffer(&desc, nullptr, replacement_.ReleaseAndGetAddressOf()))) return false;
                replacement_size_ = entry.size;
            }

            if (!camera.valid() && viewport.MinDepth == 0.f && viewport.MaxDepth == 1.f) {
                trace_motion::Float4 position{};
                std::memcpy(position.data(), entry.bytes.data() + 30 * 16, 16);
                if (position[0] != 0.f || position[1] != 0.f || position[2] != 0.f) {
                    std::memcpy(camera.view.data(), entry.bytes.data() + 23 * 16, 48);
                    camera.projection = {projection[0][0], projection[1][1], projection[2][2], projection[2][3]};
                    camera.viewport = {viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height};
                }
            }

            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(replacement_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
            auto* bytes = static_cast<unsigned char*>(mapped.pData);
            for (size_t c = 0; c < 4; ++c) {
                projection[0][c] += 2.f * x_ / viewport.Width * projection[3][c];
                projection[1][c] -= 2.f * y_ / viewport.Height * projection[3][c];
            }
            std::memcpy(bytes, entry.bytes.data(), entry.size);
            std::memcpy(bytes + 35 * 16, projection.data(), sizeof(projection));
            context->Unmap(replacement_.Get(), 0);

            auto* bound = replacement_.Get();
            context->VSSetConstantBuffers(0, 1, &bound);
            issue(context);
            bound = original.Get();
            context1->VSSetConstantBuffers1(0, 1, &bound, &first, &count);
            ++applied;
            return true;
        }
        return false;
    }

    unsigned mirrored{}, eligible{}, applied{};
    trace_motion::Camera camera;

private:
    static constexpr size_t capacity = 4096;
    struct Mirror {
        Microsoft::WRL::ComPtr<ID3D11Buffer> source;
        void* mapped{};
        alignas(64) std::array<unsigned char, capacity> bytes{};
        UINT size{};
        bool valid{}, redirected{};
    };
    struct Shader {
        uint64_t id{};
        bool perspective{};
    };

    void map_upload(Mirror& entry, void** data)
    {
        entry.mapped = *data;
        if (!stage_uploads_) return;
        // WRITE_DISCARD gives no guarantee about unwritten bytes. The game
        // fills this ordinary memory, so Unmap only writes to the driver map.
        *data = entry.bytes.data();
        entry.redirected = true;
        pending_.fetch_add(1, std::memory_order_relaxed);
    }

    bool accepts(reshade::api::device* device) const
    {
        return device_ == device && thread_ == GetCurrentThreadId();
    }

    bool perspective_shader(ID3D11DeviceContext* context, uint64_t id)
    {
        for (auto& shader : shaders_) {
            if (shader.id == id) return shader.perspective;
            if (shader.id) continue;
            shader.id = id;
            try {
                Microsoft::WRL::ComPtr<ID3D11VertexShader> current;
                context->VSGetShader(&current, nullptr, nullptr);
                if (reinterpret_cast<uintptr_t>(current.Get()) != id) return false;
                UINT cached{}, size = sizeof(cached);
                if (SUCCEEDED(current->GetPrivateData(perspective_key, &size, &cached)) && size == sizeof(cached)) {
                    shader.perspective = cached != 0;
                    return shader.perspective;
                }
                const auto code = trace_shader::disassemble(context, id);
                if (!code) return false;
                std::string_view text(static_cast<const char*>(code->GetBufferPointer()), code->GetBufferSize());
                const auto uses = [text](std::string_view output, std::string_view row) {
                    const auto offset = text.find(output);
                    return offset != std::string_view::npos &&
                           text.substr(offset, text.find('\n', offset) - offset).find(row) != std::string_view::npos;
                };
                shader.perspective = uses("dp4 o0.x,", "cb0[35]") && uses("dp4 o0.y,", "cb0[36]") &&
                                     uses("dp4 o0.z,", "cb0[37]") && uses("dp4 o0.w,", "cb0[38]");
                cached = shader.perspective ? 1u : 0u;
                current->SetPrivateData(perspective_key, sizeof(cached), &cached);
            } catch (...) {
                return false;
            }
            return shader.perspective;
        }
        return false;
    }

    reshade::api::device* device_{};
    DWORD thread_{};
    float x_{}, y_{};
    bool stage_uploads_{};
    std::atomic<unsigned> pending_{};
    std::array<Mirror, 16> mirrors_{};
    std::array<Shader, 24> shaders_{};
    Microsoft::WRL::ComPtr<ID3D11Buffer> replacement_;
    UINT replacement_size_{};
};

} // namespace trace_jitter
