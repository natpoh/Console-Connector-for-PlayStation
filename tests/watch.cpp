//
// Reads the shared pictures the way FlatVR does (media/rpb_frame_share.h):
//   bridge-checks watch <share name> <file.bmp>
// Counts them for as long as they come, and writes one down.
#include "rpb_frame_share.h"

#include <windows.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <cstdio>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxguid.lib")

using Microsoft::WRL::ComPtr;

int Watch(const char *name, const char *file) {
    const std::wstring share(name, name + strlen(name));
    HANDLE map = nullptr;
    for (int i = 0; i < 1000 && !map; i++, Sleep(10))
        map = OpenFileMappingW(FILE_MAP_READ, FALSE, (L"Local\\" + share + L".Header").c_str());
    const auto *h = map ? static_cast<const volatile RpbFrameHeader *>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, RPB_HEADER_BYTES)) : nullptr;
    if (!h || h->magic != RPB_MAGIC || h->version != RPB_VERSION)
        return std::printf("no shared pictures\n"), 1;
    ComPtr<ID3D11Device> plain;
    ComPtr<ID3D11Device1> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &plain, nullptr, &context)) ||
        FAILED(plain.As(&device)))
        return std::printf("no device\n"), 1;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC about = {};
    plain.As(&dxgi);
    if (dxgi && SUCCEEDED(dxgi->GetAdapter(&adapter)))
        adapter->GetDesc(&about);
    std::printf("adapter %x%08x\n", static_cast<unsigned>(about.AdapterLuid.HighPart), static_cast<unsigned>(about.AdapterLuid.LowPart));
    ComPtr<ID3D11Texture2D> slots[RPB_SLOTS], copy;
    uint32_t generation = 0, states = 0;
    uint64_t last = 0, seen = 0, missed = 0, busy = 0;
    double fps = 0, kbps = 0;
    int64_t age = 0;
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    while (h->state != RPB_STATE_ENDED) {
        states |= 1u << h->state;
        const uint64_t published = h->published;
        if (published == last) {
            Sleep(1);
            continue;
        }
        if (h->generation != generation) {
            generation = h->generation;
            for (uint32_t i = 0; i < RPB_SLOTS; i++) {
                const std::wstring slot = L"Local\\" + share + L".G" + std::to_wstring(generation) + L".S" + std::to_wstring(i);
                if (FAILED(device->OpenSharedResourceByName(slot.c_str(), DXGI_SHARED_RESOURCE_READ, IID_PPV_ARGS(slots[i].ReleaseAndGetAddressOf()))))
                    return std::printf("slot %u cannot be opened\n", i), 1;
            }
            D3D11_TEXTURE2D_DESC d;
            slots[0]->GetDesc(&d);
            std::printf("generation %u: %ux%u, header %ux%u\n", generation, d.Width, d.Height, h->width, h->height);
            d.Usage = D3D11_USAGE_STAGING;
            d.BindFlags = d.MiscFlags = 0;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            device->CreateTexture2D(&d, nullptr, copy.ReleaseAndGetAddressOf());
        }
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const int64_t old = now.QuadPart - h->latestQpc;
        age = old > age && last ? old : age;
        missed += last ? published - last - 1 : 0;
        last = published;
        seen++;
        fps = h->fps;
        kbps = h->kbps;
        ComPtr<ID3D11Texture2D> &slot = slots[h->latest];
        ComPtr<IDXGIKeyedMutex> mutex;
        slot.As(&mutex);
        if (mutex->AcquireSync(0, 8) != S_OK) {
            busy++;
            continue;
        }
        context->CopyResource(copy.Get(), slot.Get());
        mutex->ReleaseSync(0);
        if (seen != 100)
            continue;
        D3D11_TEXTURE2D_DESC d;
        copy->GetDesc(&d);
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &m)))
            continue;
        BITMAPFILEHEADER bf = {0x4d42, static_cast<DWORD>(54 + d.Width * d.Height * 4), 0, 0, 54};
        BITMAPINFOHEADER bi = {40, static_cast<LONG>(d.Width), -static_cast<LONG>(d.Height), 1, 32, BI_RGB};
        FILE *f = nullptr;
        fopen_s(&f, file, "wb");
        std::fwrite(&bf, sizeof(bf), 1, f);
        std::fwrite(&bi, sizeof(bi), 1, f);
        for (UINT y = 0; y < d.Height; y++)
            std::fwrite(static_cast<const char *>(m.pData) + static_cast<size_t>(y) * m.RowPitch, 4, d.Width, f);
        std::fclose(f);
        context->Unmap(copy.Get(), 0);
    }
    std::printf("pictures seen %llu, passed over %llu, slot busy %llu, oldest when seen %.1f ms, last fps %.1f, kbps %.0f, lost %llu, states %x\n",
                static_cast<unsigned long long>(seen), static_cast<unsigned long long>(missed), static_cast<unsigned long long>(busy),
                1000.0 * static_cast<double>(age) / static_cast<double>(frequency.QuadPart), fps, kbps,
                static_cast<unsigned long long>(h->lost), states);
    return 0;
}
