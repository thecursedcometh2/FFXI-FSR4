#include "d3d.hpp"

#include <d3d11_4.h>

#include <charconv>
#include <string_view>

using namespace ffxi;

namespace {

uint64_t number(std::string_view word)
{
    uint64_t value{};
    const auto result = std::from_chars(word.data(), word.data() + word.size(), value);
    if (result.ec != std::errc{} || result.ptr != word.data() + word.size())
        throw std::runtime_error("Invalid share protocol number");
    return value;
}

HANDLE inherited(std::string_view word)
{
    const auto value = number(word);
    if (!value || value > UINTPTR_MAX) throw std::runtime_error("Invalid inherited handle");
    return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value));
}

void copy_on_adapter(LUID luid, HANDLE input, HANDLE output, HANDLE signal, uint64_t ticket)
{
    ComPtr<IDXGIFactory4> factory;
    check_hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "Create DXGI factory");
    ComPtr<IDXGIAdapter1> adapter;
    check_hr(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)), "Open producer adapter");

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check_hr(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                               D3D11_SDK_VERSION, &device, nullptr, &context), "Create consumer D3D11 device");
    ComPtr<ID3D11Device1> sharing;
    ComPtr<ID3D11Device5> fencing;
    ComPtr<ID3D11DeviceContext4> commands;
    check_hr(device.As(&sharing), "Query D3D11 resource interface");
    check_hr(device.As(&fencing), "Query D3D11 fence interface");
    check_hr(context.As(&commands), "Query D3D11 fenced context");
    ComPtr<ID3D11Texture2D> source, target;
    check_hr(sharing->OpenSharedResource1(input, IID_PPV_ARGS(&source)), "Open source texture");
    check_hr(sharing->OpenSharedResource1(output, IID_PPV_ARGS(&target)), "Open destination texture");
    ComPtr<ID3D11Fence> fence;
    check_hr(fencing->OpenSharedFence(signal, IID_PPV_ARGS(&fence)), "Open producer fence");

    D3D11_TEXTURE2D_DESC src{}, dst{};
    source->GetDesc(&src);
    target->GetDesc(&dst);
    if (src.Width != dst.Width || src.Height != dst.Height || src.Format != dst.Format ||
        src.MipLevels != 1 || dst.MipLevels != 1 || src.ArraySize != 1 || dst.ArraySize != 1 ||
        src.SampleDesc.Count != 1 || dst.SampleDesc.Count != 1 || ticket == 0 ||
        fence->GetCompletedValue() != ticket - 1)
        throw std::runtime_error("Invalid peer resource description or fence ticket");

    Handle completed(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!completed.get()) throw std::runtime_error("Create completion event");
    commands->CopyResource(target.Get(), source.Get());
    if (FAILED(commands->Signal(fence.Get(), ticket)) ||
        FAILED(fence->SetEventOnCompletion(ticket, completed.get()))) ExitProcess(2);
    commands->Flush();
    if (WaitForSingleObject(completed.get(), 5000) != WAIT_OBJECT_0 ||
        fence->GetCompletedValue() != ticket) ExitProcess(2);
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc != 9 || std::string_view(argv[1]) != "ffxi-share-v1")
            throw std::runtime_error("Expected the ffxi-share-v1 protocol");
        const auto low = number(argv[2]);
        const auto high = number(argv[3]);
        if (low > UINT32_MAX || high > UINT32_MAX) throw std::runtime_error("Invalid adapter LUID");
        const Handle input(inherited(argv[4]));
        const Handle output(inherited(argv[5]));
        const Handle signal(inherited(argv[6]));
        const auto ticket = number(argv[7]);
        const std::string_view operation = argv[8];
        if (operation == "abort") return 4;
        if (operation == "stall") {
            Sleep(3000);
            return 4;
        }
        if (operation != "copy") throw std::runtime_error("Unknown peer operation");
        copy_on_adapter({static_cast<DWORD>(low), static_cast<LONG>(high)}, input.get(), output.get(), signal.get(), ticket);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
