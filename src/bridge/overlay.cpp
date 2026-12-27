// D3D11 overlay: hooks IDXGISwapChain::Present (vtable slot 8), draws the mod menu / frame-time
// HUD with its own tiny renderer (GDI-baked font atlas, one dynamic vertex buffer) and records
// frame intervals for `perf`. All pipeline state it touches is saved and restored every frame.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include "bridge.h"
#include "menu.h"
#include "console.h"

namespace hfb {

// ---- frame timing ---------------------------------------------------------------------------
static const int kRing = 16384;
static float g_frameMs[kRing];
static float g_presentMs[kRing];          // time spent inside the original Present call
static UINT g_lastSync = 0, g_lastFlags = 0;
static double g_frameAt[kRing];           // seconds since hook install, at end of that frame
static std::atomic<unsigned> g_frameCount(0);
static LARGE_INTEGER g_qpf, g_qpcStart, g_qpcLast;
static std::atomic<unsigned> g_perfResetAt(0);

struct PerfStats { int frames; double seconds, avgMs, p50, p95, p99, maxMs, low1Fps, low01Fps, presentMs; int over33, over50, over100; };

static PerfStats ComputePerf(double windowSec) {
    PerfStats s{};
    unsigned count = g_frameCount, resetAt = g_perfResetAt;
    if (count == 0) return s;
    double now = g_frameAt[(count - 1) % kRing];
    std::vector<float> v;
    for (unsigned i = count; i-- > resetAt && count - i <= (unsigned)kRing;) {
        if (windowSec > 0 && now - g_frameAt[i % kRing] > windowSec) break;
        v.push_back(g_frameMs[i % kRing]);
        s.presentMs += g_presentMs[i % kRing];
    }
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    double sum = 0;
    for (float f : v) sum += f;
    size_t n = v.size();
    s.frames = (int)n;
    s.seconds = sum / 1000.0;
    s.avgMs = sum / n;
    s.presentMs /= n;
    s.p50 = v[n / 2]; s.p95 = v[(size_t)(n * 0.95)]; s.p99 = v[(size_t)(n * 0.99)]; s.maxMs = v[n - 1];
    for (float f : v) { s.over33 += f > 33.4f; s.over50 += f > 50.0f; s.over100 += f > 100.0f; }
    auto lowFps = [&](double frac) {
        size_t k = (size_t)(n * frac); if (k < 1) k = 1;
        double t = 0;
        for (size_t i = n - k; i < n; i++) t += v[i];
        return 1000.0 / (t / k);
    };
    s.low1Fps = lowFps(0.01);
    s.low01Fps = lowFps(0.001);
    return s;
}

// ---- renderer -------------------------------------------------------------------------------
struct Vtx { float x, y, u, v; unsigned col; };

static struct Gfx {
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11InputLayout* layout = nullptr;
    ID3D11Buffer* vb = nullptr;
    ID3D11BlendState* blend = nullptr;
    ID3D11RasterizerState* raster = nullptr;
    ID3D11DepthStencilState* depth = nullptr;
    ID3D11SamplerState* sampler = nullptr;
    ID3D11ShaderResourceView* font = nullptr;
    int fontPx = 0, cw = 0, ch = 0, atlasW = 0, atlasH = 0;
    bool failed = false;
} g;

static const int kMaxVerts = 6 * 6000;
static std::vector<Vtx> g_verts;
static float g_w = 1, g_h = 1;
// Overlay text size: frame height / this. 50 is the default (small), 25 the largest.
static std::atomic<int> g_uiDiv(50);
static std::string g_overlayError;
static std::atomic<unsigned> g_framesDrawn(0);
static std::atomic<bool> g_perfHud(false);
static DWORD g_bannerUntil = 0;

static const char* kShader =
    "struct VI{float2 p:POSITION;float2 t:TEXCOORD0;float4 c:COLOR0;};"
    "struct PI{float4 p:SV_POSITION;float2 t:TEXCOORD0;float4 c:COLOR0;};"
    "Texture2D tex:register(t0);SamplerState smp:register(s0);"
    "PI vs(VI i){PI o;o.p=float4(i.p,0,1);o.t=i.t;o.c=i.c;return o;}"
    "float4 ps(PI i):SV_Target{return i.c*float4(1,1,1,tex.Sample(smp,i.t).a);}";

template <typename T> static void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

static void ReleaseGfx() {
    SafeRelease(g.font); SafeRelease(g.sampler); SafeRelease(g.depth); SafeRelease(g.raster); SafeRelease(g.blend);
    SafeRelease(g.vb); SafeRelease(g.layout); SafeRelease(g.ps); SafeRelease(g.vs); SafeRelease(g.ctx); SafeRelease(g.dev);
    g.fontPx = 0;
}

// Bakes printable ASCII into a 16x6 grid with GDI; the last cell is solid (used for rectangles).
static bool BuildFont(int px) {
    SafeRelease(g.font);
    HDC dc = CreateCompatibleDC(nullptr);
    HFONT font = CreateFontA(-px, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, "Consolas");
    HGDIOBJ oldFont = SelectObject(dc, font);
    TEXTMETRICA tm{};
    GetTextMetricsA(dc, &tm);
    g.cw = tm.tmAveCharWidth + 1;
    g.ch = tm.tmHeight + 1;
    g.atlasW = g.cw * 16;
    g.atlasH = g.ch * 6;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = g.atlasW;
    bi.bmiHeader.biHeight = -g.atlasH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (bmp && bits) {
        HGDIOBJ oldBmp = SelectObject(dc, bmp);
        memset(bits, 0, (size_t)g.atlasW * g.atlasH * 4);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        for (int c = 32; c < 127; c++) {
            char ch = (char)c;
            TextOutA(dc, ((c - 32) % 16) * g.cw, ((c - 32) / 16) * g.ch, &ch, 1);
        }
        GdiFlush();
        std::vector<unsigned> px32((size_t)g.atlasW * g.atlasH);
        const unsigned* src = (const unsigned*)bits;
        for (size_t i = 0; i < px32.size(); i++) px32[i] = 0x00FFFFFF | ((src[i] & 0xFF) << 24);
        for (int y = 5 * g.ch; y < 6 * g.ch; y++)
            for (int x = 15 * g.cw; x < 16 * g.cw; x++) px32[(size_t)y * g.atlasW + x] = 0xFFFFFFFF;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = g.atlasW; td.Height = g.atlasH; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd{px32.data(), (UINT)g.atlasW * 4, 0};
        ID3D11Texture2D* tex = nullptr;
        if (SUCCEEDED(g.dev->CreateTexture2D(&td, &sd, &tex))) {
            ok = SUCCEEDED(g.dev->CreateShaderResourceView(tex, nullptr, &g.font));
            tex->Release();
        }
        SelectObject(dc, oldBmp);
    }
    SelectObject(dc, oldFont);
    if (bmp) DeleteObject(bmp);
    DeleteObject(font);
    DeleteDC(dc);
    if (ok) g.fontPx = px;
    return ok;
}

static bool InitGfx(IDXGISwapChain* sc) {
    if (g.failed) return false;
    ID3D11Device* dev = nullptr;
    if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&dev))) { g.failed = true; g_overlayError = "swap chain has no D3D11 device"; return false; }
    if (g.dev == dev) { dev->Release(); return true; }
    ReleaseGfx();
    g.dev = dev;
    dev->GetImmediateContext(&g.ctx);
    ID3DBlob *vsb = nullptr, *psb = nullptr, *err = nullptr;
    bool ok = SUCCEEDED(D3DCompile(kShader, strlen(kShader), nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vsb, &err)) &&
              SUCCEEDED(D3DCompile(kShader, strlen(kShader), nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0, &psb, &err));
    if (ok) {
        D3D11_INPUT_ELEMENT_DESC il[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0}};
        ok = SUCCEEDED(dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g.vs)) &&
             SUCCEEDED(dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g.ps)) &&
             SUCCEEDED(dev->CreateInputLayout(il, 3, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g.layout));
    }
    SafeRelease(vsb); SafeRelease(psb); SafeRelease(err);
    if (ok) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = kMaxVerts * sizeof(Vtx); bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        D3D11_BLEND_DESC bl{};
        bl.RenderTarget[0].BlendEnable = TRUE;
        bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode = D3D11_FILL_SOLID; rs.CullMode = D3D11_CULL_NONE; rs.DepthClipEnable = TRUE;
        D3D11_DEPTH_STENCIL_DESC ds{};
        D3D11_SAMPLER_DESC sm{};
        sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        ok = SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &g.vb)) && SUCCEEDED(dev->CreateBlendState(&bl, &g.blend)) &&
             SUCCEEDED(dev->CreateRasterizerState(&rs, &g.raster)) && SUCCEEDED(dev->CreateDepthStencilState(&ds, &g.depth)) &&
             SUCCEEDED(dev->CreateSamplerState(&sm, &g.sampler));
    }
    if (!ok) { g.failed = true; g_overlayError = "failed to create overlay D3D resources"; ReleaseGfx(); }
    return ok;
}

static void Quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, unsigned col) {
    if (g_verts.size() + 6 > (size_t)kMaxVerts) return;
    float ax = x0 / g_w * 2 - 1, ay = 1 - y0 / g_h * 2, bx = x1 / g_w * 2 - 1, by = 1 - y1 / g_h * 2;
    Vtx q[6] = {{ax, ay, u0, v0, col}, {bx, ay, u1, v0, col}, {ax, by, u0, v1, col},
                {bx, ay, u1, v0, col}, {bx, by, u1, v1, col}, {ax, by, u0, v1, col}};
    g_verts.insert(g_verts.end(), q, q + 6);
}
static void Rect(float x, float y, float w, float h, unsigned col) {
    float u = (15.5f * g.cw) / g.atlasW, v = (5.5f * g.ch) / g.atlasH;
    Quad(x, y, x + w, y + h, u, v, u, v, col);
}
static void Text(float x, float y, const std::string& s, unsigned col) {
    for (char c : s) {
        if (c > 32 && c < 127) {
            int i = c - 32;
            float u0 = (float)((i % 16) * g.cw) / g.atlasW, v0 = (float)((i / 16) * g.ch) / g.atlasH;
            Quad(x, y, x + g.cw, y + g.ch, u0, v0, u0 + (float)g.cw / g.atlasW, v0 + (float)g.ch / g.atlasH, col);
        }
        x += g.cw - 1;
    }
}
static unsigned RGBA(int r, int gr, int b, int a) { return (unsigned)r | ((unsigned)gr << 8) | ((unsigned)b << 16) | ((unsigned)a << 24); }

static void BuildFrame() {
    g_verts.clear();
    {   // console: a band across the top, drawn even in screenshot mode because the player asked for it
        console::Snapshot con;
        float clh = (float)g.ch + 2, cadv = (float)(g.cw - 1), cpad = (float)g.ch * 0.4f;
        int rows = (int)(g_h * 0.45f / clh) - 2;
        if (rows > 16) rows = 16;
        if (rows < 4) rows = 4;
        console::GetSnapshot(con, rows);
        if (con.visible) {
            size_t cols = (size_t)((g_w - cpad * 2) / cadv);
            float h = clh * (rows + 1) + cpad * 2;
            Rect(0, 0, g_w, h, RGBA(8, 10, 14, 225));
            Rect(0, h, g_w, 2, RGBA(190, 70, 20, 235));
            float y = cpad + clh * (rows - (int)con.lines.size());
            for (auto& l : con.lines) { Text(cpad, y, l.substr(0, cols), RGBA(200, 205, 210, 255)); y += clh; }
            std::string in = "> " + con.input + ((GetTickCount() / 400) % 2 ? "_" : " ");
            if (in.size() > cols) in = "> ..." + in.substr(in.size() - (cols - 6));
            Text(cpad, cpad + clh * rows, in, RGBA(255, 170, 70, 255));
            if (con.scrolled) Text(g_w - cpad - 9 * cadv, cpad + clh * rows, "[scrolled]", RGBA(160, 165, 170, 255));
            return;  // the console owns the screen while it is open
        }
    }
    if (CleanScreen() && !menu::Visible()) return;  // screenshot mode: draw nothing
    const unsigned white = RGBA(235, 235, 235, 255), dim = RGBA(160, 165, 170, 255), accent = RGBA(255, 140, 40, 255);
    float adv = (float)(g.cw - 1), lh = (float)g.ch + 2, pad = (float)g.ch * 0.4f;

    menu::Snapshot snap;
    menu::GetSnapshot(snap);
    float y = pad;
    if (snap.visible) {
        const int cols = 40;
        float w = cols * adv + pad * 2, x = pad;
        float h = lh * (snap.lines.size() + 3) + pad * 2;
        Rect(x, y, w, h, RGBA(12, 14, 18, 215));
        Rect(x, y, w, lh + pad, RGBA(190, 70, 20, 235));
        Text(x + pad, y + pad * 0.5f, "HF MOD MENU  /  " + snap.title, white);
        float ly = y + lh + pad * 1.5f;
        for (auto& ln : snap.lines) {
            if (ln.selected) Rect(x + 2, ly - 1, w - 4, lh, RGBA(255, 140, 40, 70));
            std::string val = ln.submenu ? ">" : ln.value.substr(0, 10);
            std::string label = ln.label.substr(0, cols - val.size() - 2);
            Text(x + pad, ly, label, ln.selected ? white : dim);
            Text(x + w - pad - val.size() * adv, ly, val, ln.selected ? accent : white);
            ly += lh;
        }
        std::string foot = Fmt("%d/%d  arrows:move  enter:use  bksp:back  F2:close", snap.total ? snap.cursor + 1 : 0, snap.total);
        Text(x + pad, ly + pad * 0.5f, foot.substr(0, cols), dim);
        if (!snap.toast.empty()) Text(x + pad, ly + pad * 0.5f + lh, snap.toast.substr(0, cols), accent);
        y += h + pad;
    } else if (!snap.toast.empty()) {
        Rect(pad, y, snap.toast.size() * adv + pad * 2, lh + pad, RGBA(12, 14, 18, 200));
        Text(pad * 2, y + pad * 0.5f, snap.toast, accent);
        y += lh + pad * 2;
    }
    if (g_perfHud) {
        PerfStats s = ComputePerf(5.0);
        std::string l1 = Fmt("%5.1f fps %6.2f ms", s.avgMs > 0 ? 1000.0 / s.avgMs : 0.0, s.avgMs);
        std::string l2 = Fmt("1%%low %4.0f max %4.0fms", s.low1Fps, s.maxMs);
        float w = 21 * adv + pad * 2, x = g_w - w - pad;
        Rect(x, pad, w, lh * 2 + pad + 26, RGBA(12, 14, 18, 190));
        Text(x + pad, pad + 2, l1, white);
        Text(x + pad, pad + 2 + lh, l2, dim);
        // frame-time graph: last 120 frames, 24 px tall, clamped at 50 ms
        unsigned count = g_frameCount;
        float gx = x + pad, gy = pad + lh * 2 + 4 + 24, bw = (w - pad * 2) / 120.0f;
        for (unsigned i = 0; i < 120 && i < count; i++) {
            float ms = g_frameMs[(count - 1 - i) % kRing];
            float bh = (ms > 50 ? 50 : ms) / 50.0f * 24.0f;
            Rect(gx + (119 - i) * bw, gy - bh, bw, bh, ms > 33.4f ? RGBA(240, 70, 60, 230) : ms > 16.8f ? RGBA(240, 190, 60, 230) : RGBA(90, 210, 110, 230));
        }
    }
    if (GetTickCount() < g_bannerUntil && !snap.visible) {
        std::string b = "HF mod menu loaded - press F2";
        Rect(pad, g_h - lh - pad * 2, b.size() * adv + pad * 2, lh + pad, RGBA(12, 14, 18, 200));
        Text(pad * 2, g_h - lh - pad * 1.5f, b, white);
    }
}

static void RenderFrame(IDXGISwapChain* sc) {
    if (!InitGfx(sc)) return;
    ID3D11Texture2D* back = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back))) return;
    D3D11_TEXTURE2D_DESC td{};
    back->GetDesc(&td);
    ID3D11RenderTargetView* rtv = nullptr;
    HRESULT hr = td.SampleDesc.Count == 1 ? g.dev->CreateRenderTargetView(back, nullptr, &rtv) : E_FAIL;
    back->Release();
    if (FAILED(hr)) { g_overlayError = "cannot create a render target view on the back buffer"; return; }
    g_w = (float)td.Width; g_h = (float)td.Height;
    int px = (int)(td.Height / (float)g_uiDiv.load() + 0.5f);  // text height as a fraction of the frame
    if (px < 10) px = 10;
    if (px != g.fontPx && !BuildFont(px)) { rtv->Release(); g_overlayError = "font atlas creation failed"; return; }

    BuildFrame();
    if (g_verts.empty()) { rtv->Release(); return; }
    ID3D11DeviceContext* c = g.ctx;
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(c->Map(g.vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) { rtv->Release(); return; }
    memcpy(map.pData, g_verts.data(), g_verts.size() * sizeof(Vtx));
    c->Unmap(g.vb, 0);

    // ---- save state ----
    struct Saved {
        ID3D11RenderTargetView* rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]; ID3D11DepthStencilView* dsv;
        UINT nvp, nsc; D3D11_VIEWPORT vp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        D3D11_RECT scr[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        ID3D11RasterizerState* rs; ID3D11BlendState* bs; FLOAT bf[4]; UINT mask;
        ID3D11DepthStencilState* dss; UINT sref;
        ID3D11ShaderResourceView* srv; ID3D11SamplerState* smp;
        ID3D11PixelShader* ps; ID3D11VertexShader* vs; ID3D11GeometryShader* gs; ID3D11HullShader* hs; ID3D11DomainShader* dsh;
        ID3D11ClassInstance* psi[256]; ID3D11ClassInstance* vsi[256]; UINT npsi, nvsi;
        D3D11_PRIMITIVE_TOPOLOGY topo; ID3D11Buffer* ib; DXGI_FORMAT ibf; UINT ibo;
        ID3D11Buffer* vb; UINT vbs, vbo; ID3D11InputLayout* il;
    };
    static Saved s;
    c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, s.rtv, &s.dsv);
    s.nvp = s.nsc = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    c->RSGetViewports(&s.nvp, s.vp);
    c->RSGetScissorRects(&s.nsc, s.scr);
    c->RSGetState(&s.rs);
    c->OMGetBlendState(&s.bs, s.bf, &s.mask);
    c->OMGetDepthStencilState(&s.dss, &s.sref);
    c->PSGetShaderResources(0, 1, &s.srv);
    c->PSGetSamplers(0, 1, &s.smp);
    s.npsi = s.nvsi = 256;
    c->PSGetShader(&s.ps, s.psi, &s.npsi);
    c->VSGetShader(&s.vs, s.vsi, &s.nvsi);
    c->GSGetShader(&s.gs, nullptr, nullptr);
    c->HSGetShader(&s.hs, nullptr, nullptr);
    c->DSGetShader(&s.dsh, nullptr, nullptr);
    c->IAGetPrimitiveTopology(&s.topo);
    c->IAGetIndexBuffer(&s.ib, &s.ibf, &s.ibo);
    c->IAGetVertexBuffers(0, 1, &s.vb, &s.vbs, &s.vbo);
    c->IAGetInputLayout(&s.il);

    // ---- draw ----
    D3D11_VIEWPORT vp{0, 0, g_w, g_h, 0, 1};
    UINT stride = sizeof(Vtx), offset = 0;
    FLOAT bf[4] = {0, 0, 0, 0};
    c->OMSetRenderTargets(1, &rtv, nullptr);
    c->RSSetViewports(1, &vp);
    c->RSSetState(g.raster);
    c->OMSetBlendState(g.blend, bf, 0xFFFFFFFF);
    c->OMSetDepthStencilState(g.depth, 0);
    c->IASetInputLayout(g.layout);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->IASetVertexBuffers(0, 1, &g.vb, &stride, &offset);
    c->VSSetShader(g.vs, nullptr, 0);
    c->PSSetShader(g.ps, nullptr, 0);
    c->GSSetShader(nullptr, nullptr, 0);
    c->HSSetShader(nullptr, nullptr, 0);
    c->DSSetShader(nullptr, nullptr, 0);
    c->PSSetShaderResources(0, 1, &g.font);
    c->PSSetSamplers(0, 1, &g.sampler);
    c->Draw((UINT)g_verts.size(), 0);

    // ---- restore state ----
    c->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, s.rtv, s.dsv);
    for (auto& r : s.rtv) SafeRelease(r);
    SafeRelease(s.dsv);
    c->RSSetViewports(s.nvp, s.vp);
    c->RSSetScissorRects(s.nsc, s.scr);
    c->RSSetState(s.rs); SafeRelease(s.rs);
    c->OMSetBlendState(s.bs, s.bf, s.mask); SafeRelease(s.bs);
    c->OMSetDepthStencilState(s.dss, s.sref); SafeRelease(s.dss);
    c->PSSetShaderResources(0, 1, &s.srv); SafeRelease(s.srv);
    c->PSSetSamplers(0, 1, &s.smp); SafeRelease(s.smp);
    c->PSSetShader(s.ps, s.psi, s.npsi); SafeRelease(s.ps);
    for (UINT i = 0; i < s.npsi; i++) SafeRelease(s.psi[i]);
    c->VSSetShader(s.vs, s.vsi, s.nvsi); SafeRelease(s.vs);
    for (UINT i = 0; i < s.nvsi; i++) SafeRelease(s.vsi[i]);
    c->GSSetShader(s.gs, nullptr, 0); SafeRelease(s.gs);
    c->HSSetShader(s.hs, nullptr, 0); SafeRelease(s.hs);
    c->DSSetShader(s.dsh, nullptr, 0); SafeRelease(s.dsh);
    c->IASetPrimitiveTopology(s.topo);
    c->IASetIndexBuffer(s.ib, s.ibf, s.ibo); SafeRelease(s.ib);
    c->IASetVertexBuffers(0, 1, &s.vb, &s.vbs, &s.vbo); SafeRelease(s.vb);
    c->IASetInputLayout(s.il); SafeRelease(s.il);
    rtv->Release();
    g_framesDrawn++;
}

// ---- keyboard (polled on the render thread while the game window has focus) -----------------
static void PollKeys() {
    static bool prev[8];
    if (InputListenerActive()) return;  // keys arrive through the engine's input system instead
    if (GetForegroundWindow() != g_hwnd) { memset(prev, 0, sizeof prev); return; }
    const int vk[8] = {VK_F2, VK_INSERT, VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_RETURN, VK_BACK};
    const menu::Key key[8] = {menu::kToggle, menu::kToggle, menu::kUp, menu::kDown, menu::kLeft, menu::kRight, menu::kEnter, menu::kBack};
    for (int i = 0; i < 8; i++) {
        bool down = (GetAsyncKeyState(vk[i]) & 0x8000) != 0;
        if (down && !prev[i]) menu::Input(key[i]);
        prev[i] = down;
    }
}

// ---- Present hook ---------------------------------------------------------------------------
typedef HRESULT(STDMETHODCALLTYPE* PresentFn)(IDXGISwapChain*, UINT, UINT);
static PresentFn g_origPresent = nullptr;
static void** g_presentSlot = nullptr;
static std::atomic<int> g_inHook(0);
static std::atomic<bool> g_hookActive(false);

static void OnPresent(IDXGISwapChain* sc) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (g_qpcLast.QuadPart) {
        unsigned i = g_frameCount % kRing;
        g_frameMs[i] = (float)((now.QuadPart - g_qpcLast.QuadPart) * 1000.0 / g_qpf.QuadPart);
        g_frameAt[i] = (double)(now.QuadPart - g_qpcStart.QuadPart) / g_qpf.QuadPart;
        g_frameCount++;
    }
    g_qpcLast = now;
    PollKeys();
    menu::Tick();
    RenderFrame(sc);
}

static std::atomic<DWORD> g_renderTid(0);
DWORD RenderThreadId() { return g_renderTid; }

static HRESULT STDMETHODCALLTYPE HkPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    g_inHook++;
    g_renderTid = GetCurrentThreadId();
    if (g_hookActive && !(flags & DXGI_PRESENT_TEST)) {
        DWORD code = 0;
        std::function<void()> f = [&] { OnPresent(sc); };
        if (!GuardedCall(f, &code)) { g_hookActive = false; g_overlayError = Fmt("overlay faulted (0x%08lX) and was disabled", code); }
    }
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    HRESULT hr = g_origPresent(sc, sync, flags);
    QueryPerformanceCounter(&t1);
    if (g_qpf.QuadPart) {
        g_presentMs[g_frameCount % kRing] = (float)((t1.QuadPart - t0.QuadPart) * 1000.0 / g_qpf.QuadPart);
        g_lastSync = sync; g_lastFlags = flags;
    }
    g_inHook--;
    return hr;
}

// The swap chain vtable lives in dxgi.dll and is shared by every swap chain of that class, so a
// throwaway device + swap chain on a hidden window tells us where the game's Present pointer is.
static bool InstallHook() {
    if (g_presentSlot) return true;
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = g_self;
    wc.lpszClassName = L"HFBridgeDummy";
    RegisterClassExW(&wc);
    HWND wnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 8, 8, nullptr, nullptr, g_self, nullptr);
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = 8; sd.BufferDesc.Height = 8;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = wnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx);
    if (FAILED(hr))
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx);
    bool ok = false;
    if (SUCCEEDED(hr) && sc) {
        void** vtbl = *(void***)sc;
        DWORD old = 0;
        if (VirtualProtect(&vtbl[8], sizeof(void*), PAGE_READWRITE, &old)) {
            QueryPerformanceFrequency(&g_qpf);
            QueryPerformanceCounter(&g_qpcStart);
            g_origPresent = (PresentFn)vtbl[8];
            g_hookActive = true;
            InterlockedExchangePointer(&vtbl[8], (void*)HkPresent);
            VirtualProtect(&vtbl[8], sizeof(void*), old, &old);
            g_presentSlot = &vtbl[8];
            ok = true;
        } else g_overlayError = Fmt("VirtualProtect on swap chain vtable failed (%lu)", GetLastError());
    } else g_overlayError = Fmt("could not create probe swap chain (0x%08lX)", (unsigned long)hr);
    SafeRelease(sc); SafeRelease(ctx); SafeRelease(dev);
    if (wnd) DestroyWindow(wnd);
    UnregisterClassW(wc.lpszClassName, g_self);
    if (ok) { g_bannerUntil = GetTickCount() + 8000; Log("Present hooked, original=%p", g_origPresent); }
    else Log("overlay hook failed: %s", g_overlayError.c_str());
    return ok;
}

void OverlayShutdown() {
    g_hookActive = false;
    if (g_presentSlot) {
        DWORD old = 0;
        if (VirtualProtect(g_presentSlot, sizeof(void*), PAGE_READWRITE, &old)) {
            InterlockedExchangePointer(g_presentSlot, (void*)g_origPresent);
            VirtualProtect(g_presentSlot, sizeof(void*), old, &old);
        }
        g_presentSlot = nullptr;
        Sleep(100);                                   // let a call that already loaded our pointer enter
        for (int i = 0; i < 400 && g_inHook > 0; i++) Sleep(5);
    }
    ReleaseGfx();
}

// ---- commands -------------------------------------------------------------------------------
static std::string CmdMenu(const std::vector<std::string>& a, const std::string&) {
    const char* usage = "menu show|hide|toggle|state | menu key up|down|left|right|enter|back";
    if (a.size() == 2 && a[1] == "show") menu::SetVisible(true);
    else if (a.size() == 2 && a[1] == "hide") menu::SetVisible(false);
    else if (a.size() == 2 && a[1] == "toggle") menu::Input(menu::kToggle);
    else if (a.size() == 3 && a[1] == "key") {
        const char* names[] = {"up", "down", "left", "right", "enter", "back"};
        int k = -1;
        for (int i = 0; i < 6; i++) if (a[2] == names[i]) k = i;
        if (k < 0) return Err("usage", usage);
        menu::Input((menu::Key)k);
    } else if (!(a.size() == 2 && a[1] == "state")) return Err("usage", usage);
    RunOnMain([] {});  // let queued item actions / value refreshes run before reporting
    RunOnMain([] {});
    return Ok(menu::StateText());
}

static std::string CmdPerf(const std::vector<std::string>& a, const std::string&) {
    if (a.size() == 2 && a[1] == "reset") { g_perfResetAt = g_frameCount.load(); return Ok("reset"); }
    if (a.size() == 2 && (a[1] == "hud")) { g_perfHud = !g_perfHud; return Ok(Fmt("hud=%d", (int)g_perfHud.load())); }
    double window = a.size() == 2 ? atof(a[1].c_str()) : 0;
    if (a.size() > 2 || (a.size() == 2 && window <= 0)) return Err("usage", "perf [seconds] | perf reset | perf hud");
    if (!g_presentSlot) return Err("no_overlay", "Present hook is not installed: " + g_overlayError);
    PerfStats s = ComputePerf(window);
    if (!s.frames) return Err("no_data", "no frames recorded yet");
    return Ok(Fmt("frames=%d\nseconds=%.2f\navg_fps=%.2f\navg_ms=%.3f\np50_ms=%.3f\np95_ms=%.3f\np99_ms=%.3f\nmax_ms=%.3f\nlow1_fps=%.2f\nlow01_fps=%.2f\npresent_call_ms=%.3f\npresent_sync_interval=%u\npresent_flags=0x%X\nframes_over_33ms=%d\nframes_over_50ms=%d\nframes_over_100ms=%d",
                  s.frames, s.seconds, 1000.0 / s.avgMs, s.avgMs, s.p50, s.p95, s.p99, s.maxMs, s.low1Fps, s.low01Fps, s.presentMs, g_lastSync, g_lastFlags,
                  s.over33, s.over50, s.over100));
}

static std::string CmdOverlay(const std::vector<std::string>&, const std::string&) {
    return Ok(Fmt("hooked=%d\nactive=%d\nframes_seen=%u\nframes_drawn=%u\nbackbuffer=%.0fx%.0f\nfont_px=%d\nerror=%s", (int)(g_presentSlot != nullptr),
                  (int)g_hookActive.load(), g_frameCount.load(), g_framesDrawn.load(), g_w, g_h, g.fontPx, g_overlayError.c_str()));
}

void RegisterOverlayCommands() {
    menu::AddCustom("Main", "Menu size", [] { int d = g_uiDiv; return std::string(d >= 50 ? "small" : d >= 36 ? "medium" : "large"); },
                    [](int dir) {
                        static const int sizes[] = {50, 36, 25};
                        int i = g_uiDiv >= 50 ? 0 : g_uiDiv >= 36 ? 1 : 2;
                        g_uiDiv = sizes[(i + (dir < 0 ? 2 : 1)) % 3];
                    });
    menu::BuildDefault();
    RegisterEntityMenu();
    menu::AddCustom("Main", "Frame-time HUD", [] { return std::string(g_perfHud ? "on" : "off"); }, [](int) { g_perfHud = !g_perfHud; });
    InstallHook();
    RegisterCommand("menu",
        "menu show|hide|toggle|state   in-game mod menu (F2 in game); state dumps the current page\n"
        "menu key up|down|left|right|enter|back   drive the menu remotely", CmdMenu);
    RegisterCommand("perf",
        "perf [seconds]            frame-time statistics from the Present hook (whole run or last N s)\n"
        "perf reset | perf hud     restart the measurement window / toggle the on-screen HUD", CmdPerf);
    RegisterCommand("overlay", "overlay                   Present-hook / renderer status", CmdOverlay);
}

}  // namespace hfb
