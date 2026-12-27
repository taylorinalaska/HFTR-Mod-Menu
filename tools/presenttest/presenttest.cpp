// presenttest - minimal D3D11 window that presents with sync interval 0 for a few seconds and
// reports the achieved rate. Control experiment: if this is capped too, the cap is system-level
// (driver / OS / vendor utility), not something inside the game.
// Usage: presenttest [seconds=5] [adapterIndex=-1 (default adapter)] [flip=0]
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv) {
    int seconds = argc > 1 ? atoi(argv[1]) : 5, adapterIdx = argc > 2 ? atoi(argv[2]) : -1;
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PresentTest";
    RegisterClassExW(&wc);
    HWND wnd = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"presenttest", WS_OVERLAPPEDWINDOW, 40, 40, 320, 200, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(wnd, SW_SHOWNOACTIVATE);

    IDXGIFactory1* factory = nullptr;
    CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&factory);
    IDXGIAdapter1* adapter = nullptr;
    if (adapterIdx >= 0) factory->EnumAdapters1(adapterIdx, &adapter);
    for (UINT i = 0;; i++) {
        IDXGIAdapter1* a = nullptr;
        if (factory->EnumAdapters1(i, &a) != S_OK) break;
        DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d);
        printf("adapter %u: %ls\n", i, d.Description);
        a->Release();
    }
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = wnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    IDXGISwapChain* sc = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                               D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
    if (FAILED(hr)) { printf("device creation failed 0x%08lX\n", (unsigned long)hr); return 1; }
    IDXGIDevice* dxgiDev = nullptr; dev->QueryInterface(&dxgiDev);
    IDXGIAdapter* used = nullptr; dxgiDev->GetAdapter(&used);
    DXGI_ADAPTER_DESC ud; used->GetDesc(&ud);
    printf("rendering on: %ls\n", ud.Description);
    ID3D11Texture2D* back = nullptr; sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    ID3D11RenderTargetView* rtv = nullptr; dev->CreateRenderTargetView(back, nullptr, &rtv);

    LARGE_INTEGER f, t0, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    int frames = 0; double inPresent = 0;
    for (;;) {
        MSG msg; while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        float c[4] = {(frames % 60) / 60.0f, 0.2f, 0.4f, 1};
        ctx->ClearRenderTargetView(rtv, c);
        LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
        sc->Present(0, 0);
        QueryPerformanceCounter(&b);
        inPresent += (double)(b.QuadPart - a.QuadPart) / f.QuadPart;
        frames++;
        QueryPerformanceCounter(&t);
        if ((double)(t.QuadPart - t0.QuadPart) / f.QuadPart >= seconds) break;
    }
    double el = (double)(t.QuadPart - t0.QuadPart) / f.QuadPart;
    printf("frames=%d seconds=%.2f fps=%.1f avg_present_ms=%.3f\n", frames, el, frames / el, inPresent / frames * 1000);
    return 0;
}
