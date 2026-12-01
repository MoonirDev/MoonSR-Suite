// moonsr_fg_dump: writes what the frame generator produces for pairs of raw BGRA8 frames, for offline experiments.
//   moonsr_fg_dump <adapter> <w> <h> <flow> <list> [options]
//   list lines: "<a.bgra>|...|<c.bgra>|<out prefix>" (two or more frames; the last two are the pair, earlier ones are history)
//   options: p = precise motion, f = fast search, h = hardware acceleration (fails if it did not run), q = Quality, b = Balanced
// <out>.g = generated BGRA8 frame at t = 0.5; <out>.s = half-resolution RGBA16F selection (motion.xy, beta, confidence).
#include "core/log.h"
#include "framegen/frame_generator.h"
#include "gpu/gpu_device.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace moonsr;
using Microsoft::WRL::ComPtr;

static bool Save(GpuDevice& g, ID3D11Resource* r, uint32_t bytes, const std::string& name) {
    ComPtr<ID3D11Texture2D> t, s;
    if (FAILED(r->QueryInterface(IID_PPV_ARGS(&t)))) return false;
    D3D11_TEXTURE2D_DESC d;
    t->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = d.MiscFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(g.Device()->CreateTexture2D(&d, nullptr, &s))) return false;
    g.Context()->CopyResource(s.Get(), t.Get());
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(g.Context()->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    std::ofstream f(name, std::ios::binary);
    for (uint32_t y = 0; y < d.Height; ++y)
        f.write(static_cast<const char*>(m.pData) + size_t(y) * m.RowPitch, std::streamsize(d.Width) * bytes);
    g.Context()->Unmap(s.Get(), 0);
    return f.good();
}

int main(int argc, char** argv) {
    if (argc < 6) return 1;
    InitLog(L"fg_dump.log");
    const uint32_t w = std::stoul(argv[2]), h = std::stoul(argv[3]);
    const std::string want = argv[1];
    std::wstring error;
    std::unique_ptr<GpuDevice> g;
    for (const auto& a : GpuDevice::EnumerateAdapters())
        if (!a.isSoftware && a.name.find(std::wstring(want.begin(), want.end())) != std::wstring::npos)
            g = GpuDevice::Create(&a.luid, error);
    if (!g) return 2;
    auto fg = FrameGenerator::Create(*g, error);
    if (!fg) return 3;
    FrameGenSettings st;
    st.quality = FrameGenQuality::Performance;
    st.flowScale = std::stof(argv[4]);
    const std::string options = argc > 6 ? argv[6] : "";
    const auto has = [&](char c) { return options.find(c) != std::string::npos; };
    st.preciseMotion = has('p');
    st.fastSearch = has('f');
    st.hardwareAcceleration = has('h');
    if (has('q')) st.quality = FrameGenQuality::Quality;
    if (has('b')) st.quality = FrameGenQuality::Balanced;
    fg->SetSettings(st);
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> src, out;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(g->Device()->CreateTexture2D(&d, nullptr, &src)) || FAILED(g->Device()->CreateTexture2D(&d, nullptr, &out)) ||
        FAILED(g->Device()->CreateRenderTargetView(out.Get(), nullptr, &rtv)))
        return 4;
    std::ifstream list(argv[5]);
    std::string line;
    std::vector<char> px(size_t(w) * h * 4);
    int n = 0;
    while (std::getline(list, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<std::string> names;
        size_t at = 0;
        for (size_t e; (e = line.find('|', at)) != std::string::npos; at = e + 1) names.push_back(line.substr(at, e - at));
        if (names.size() < 2) continue;
        fg->Reset();
        for (const std::string& name : names) {
            std::ifstream f(name, std::ios::binary);
            if (!f.read(px.data(), std::streamsize(px.size()))) return 5;
            g->Context()->UpdateSubresource(src.Get(), 0, nullptr, px.data(), w * 4, 0);
            if (!fg->PushFrame(src.Get(), RectI{0, 0, int32_t(w), int32_t(h)}, 1 + n)) return 6;
        }
        if (has('h') && fg->Acceleration() == FrameGenAcceleration::None) return 9;
        ID3D11ShaderResourceView* sel = nullptr;
        if (!fg->Interpolate(0.5f, rtv.Get(), &sel) || !sel) return 7;
        ComPtr<ID3D11Resource> res;
        sel->GetResource(&res);
        const std::string o = line.substr(at);
        if (!Save(*g, out.Get(), 4, o + ".g") || !Save(*g, res.Get(), 8, o + ".s")) return 8;
        ++n;
    }
    std::printf("%d pairs\n", n);
    return 0;
}
