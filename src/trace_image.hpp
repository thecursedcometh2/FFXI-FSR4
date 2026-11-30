#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace trace_image {

enum class Mode { color, depth_preview, depth_bits };

// One-shot diagnostic. Read back the selected D3D11 texture and save a
// bounded RGB preview. Row order is top-down to match the texture.
inline bool save(ID3D11DeviceContext* context, ID3D11Resource* source, uint64_t stamp,
                 const wchar_t* label, Mode mode = Mode::color) noexcept
{
    if (!source) return false;
    const bool depth = mode != Mode::color;
    try {
        using Microsoft::WRL::ComPtr;
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(source->QueryInterface(IID_PPV_ARGS(&texture)))) return false;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        const bool rgba = desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS ||
                          desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                          desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        const bool d24 = desc.Format == DXGI_FORMAT_R24G8_TYPELESS ||
                         desc.Format == DXGI_FORMAT_D24_UNORM_S8_UINT;
        if ((depth ? !d24 || desc.MipLevels != 1 : !rgba) ||
            desc.SampleDesc.Count != 1 || desc.ArraySize != 1 ||
            desc.Width == 0 || desc.Height == 0) return false;

        wchar_t temp[MAX_PATH]{};
        const auto len = GetTempPathW(MAX_PATH, temp);
        if (!len || len >= MAX_PATH) return false;
        const auto path = std::wstring(temp) + L"ffxi-trace-" + std::to_wstring(GetCurrentProcessId()) +
                          L"-" + std::to_wstring(stamp) + L"-" + label + L".bmp";
        if (path.size() >= MAX_PATH) return false;

        const auto longest = std::max(desc.Width, desc.Height);
        const auto divisor = std::max(longest, 1536u);
        const UINT width = std::max(1u, desc.Width * 1536u / divisor);
        const UINT height = std::max(1u, desc.Height * 1536u / divisor);
        const UINT stride = (width * 3 + 3) & ~3u;
        std::vector<uint8_t> pixels(static_cast<size_t>(stride) * height);

        ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        ComPtr<ID3D11Texture2D> staging;
        desc.MipLevels = 1;
        desc.BindFlags = desc.MiscFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (depth) desc.Format = DXGI_FORMAT_R24G8_TYPELESS;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return false;
        if (depth) context->CopyResource(staging.Get(), texture.Get());
        else context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture.Get(), 0, nullptr);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
        for (UINT y = 0; y < height; ++y) {
            const auto* row = static_cast<const uint8_t*>(mapped.pData) +
                              static_cast<size_t>(y * desc.Height / height) * mapped.RowPitch;
            auto* out = pixels.data() + static_cast<size_t>(y) * stride;
            for (UINT x = 0; x < width; ++x) {
                const auto* rgba_pixel = row + (x * desc.Width / width) * 4;
                if (depth) {
                    uint32_t packed{};
                    std::memcpy(&packed, rgba_pixel, sizeof(packed));
                    if (mode == Mode::depth_bits) {
                        // BMP stores B, G, R. Recombine RGB as a 24-bit integer.
                        *out++ = static_cast<uint8_t>(packed);
                        *out++ = static_cast<uint8_t>(packed >> 8);
                        *out++ = static_cast<uint8_t>(packed >> 16);
                    } else {
                        const float z = float(packed & 0x00ffffffu) / 16777215.f;
                        // Contrast curve for inspecting device depth without assuming camera planes.
                        const auto gray = static_cast<uint8_t>(255.f / (1.f + 128.f * (1.f - z)));
                        *out++ = gray;
                        *out++ = gray;
                        *out++ = gray;
                    }
                } else {
                    *out++ = rgba_pixel[2];
                    *out++ = rgba_pixel[1];
                    *out++ = rgba_pixel[0];
                }
            }
        }
        context->Unmap(staging.Get(), 0);

        BITMAPFILEHEADER file_header{};
        BITMAPINFOHEADER image_header{};
        file_header.bfType = 0x4d42;
        file_header.bfOffBits = sizeof(file_header) + sizeof(image_header);
        file_header.bfSize = file_header.bfOffBits + static_cast<DWORD>(pixels.size());
        image_header.biSize = sizeof(image_header);
        image_header.biWidth = static_cast<LONG>(width);
        image_header.biHeight = -static_cast<LONG>(height);
        image_header.biPlanes = 1;
        image_header.biBitCount = 24;
        image_header.biCompression = BI_RGB;
        image_header.biSizeImage = static_cast<DWORD>(pixels.size());

        const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        const auto write = [file](const void* data, DWORD length) {
            DWORD written{};
            return WriteFile(file, data, length, &written, nullptr) && written == length;
        };
        const bool ok = write(&file_header, sizeof(file_header)) &&
                        write(&image_header, sizeof(image_header)) &&
                        write(pixels.data(), static_cast<DWORD>(pixels.size()));
        CloseHandle(file);
        if (!ok) DeleteFileW(path.c_str());
        return ok;
    } catch (...) {
        return false;
    }
}

} // namespace trace_image
