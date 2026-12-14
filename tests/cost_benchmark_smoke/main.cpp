// moonsr_cost_benchmark_smoke: the performance test behind the Benchmark page (engine/cost_benchmark.h).
//
//   moonsr_cost_benchmark_smoke [--gpu <name>] [--only units|features|monotone|repeat|cancel|leak] [--model <nvngx_dlssnr.dll>]
//   moonsr_cost_benchmark_smoke --print --gpu <name> [--main <name>] [--from WxH] [--to WxH] [--flow 0.7] [--group <g>]
//                               [--model <file>] [--passes n] [--csv]
// The first form runs the checks (on every hardware GPU unless --gpu is given) and returns the number of failures.
#include "core/log.h"
#include "engine/cost_benchmark.h"
#include "gpu/gpu_device.h"

#include <dxgi1_4.h>
#include <dxgidebug.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>

using namespace moonsr;
using Microsoft::WRL::ComPtr;

namespace {

int g_failed = 0, g_checks = 0;

void Check(bool ok, const std::wstring& what) {
    ++g_checks;
    if (!ok) ++g_failed;
    std::printf("%s  %ls\n", ok ? "ok  " : "FAIL", what.c_str());
    std::fflush(stdout);
}

Size ParseSize(const wchar_t* s) {
    Size v;
    swscanf_s(s, L"%ux%u", &v.width, &v.height);
    return v;
}

CostProgress Run(const CostRequest& r) {
    CostBenchmark b;
    std::wstring error;
    if (!b.Start(r, error)) {
        CostProgress p;
        p.error = error;
        return p;
    }
    b.Wait();
    return b.Progress();
}

const CostResult* Find(const CostProgress& p, const std::wstring& name) {
    for (const CostResult& r : p.results)
        if (r.name == name && r.reason.empty()) return &r;
    return nullptr;
}

CostRequest Request(const AdapterInfo& gpu) {
    CostRequest r;
    r.gpu = gpu.luid;
    r.from = {1280, 720};
    r.to = {1920, 1080};
    r.flowScale = 0.5f;
    return r;
}

void Units() {
    std::set<std::wstring> ids, groups;
    for (const CostFeatureInfo& f : CostFeatures()) {
        Check(!f.id.empty() && ids.insert(f.id).second, L"unique id " + f.id);
        Check(!f.name.empty() && !f.group.empty(), L"name and group of " + f.id);
        groups.insert(f.group);
    }
    Check(ids.size() >= 15, L"registry has " + std::to_wstring(ids.size()) + L" features");
    Check(CostGroups().size() == groups.size(), L"groups are listed once");
    Check(std::abs(CostPercent(1.0, 60.0) - 6.0) < 1e-9, L"1 ms at 60 fps = 6%");
    Check(std::abs(CostPercent(5.0, 140.0) - 70.0) < 1e-9, L"5 ms at 140 fps = 70%");
    Check(std::abs(CostPercent(10.0, 100.0) - 100.0) < 1e-9, L"10 ms at 100 fps = 100%");
    Check(std::abs(CostPercent(4.0, 120.0, 0.5) - 24.0) < 1e-9, L"4 ms once per two frames at 120 fps = 24%");

    CostRequest r;
    std::wstring error;
    CostBenchmark b;
    r.from = {1280, 720};
    r.to = {1920, 1080};
    Check(!b.Start(r, error) && !error.empty(), L"no GPU is refused");
    r.gpu.LowPart = 1;
    r.gpu.HighPart = 0x7fffffff;
    r.from = {10, 10};
    Check(!b.Start(r, error), L"a tiny resolution is refused");
    r.from = {1280, 720};
    r.flowScale = std::nanf("");
    Check(!b.Start(r, error), L"an invalid flow scale is refused");
    r.flowScale = 0.5f;
    r.group = L"No such group";
    Check(!b.Start(r, error), L"an unknown group is refused");
    r.group.clear();
    Check(b.Start(r, error), L"a GPU that does not exist starts");
    b.Wait();
    Check(b.Progress().finished && !b.Progress().error.empty() && b.Progress().results.empty(), L"... and ends with an error");

    CostProgress p;
    p.gpuName = L"GPU \"X\", 2";
    CostResult res;
    res.group = L"G";
    res.name = L"a, b";
    res.ms = 2.0;
    res.samples = 5;
    p.results.push_back(res);
    res.reason = L"no";
    p.results.push_back(res);
    const std::wstring csv = CostCsv(r, p, 100.0);
    size_t lines = 0;
    for (const wchar_t c : csv) lines += c == L'\n';
    Check(lines == 3 && csv.find(L"\"GPU \"\"X\"\", 2\"") != std::wstring::npos && csv.find(L",20.00,") != std::wstring::npos, L"CSV quoting and rows");
    std::set<size_t> commas; // same number of columns in every row
    size_t start = 0;
    while (start < csv.size()) {
        const size_t end = csv.find(L"\r\n", start);
        size_t n = 0;
        bool q = false;
        for (size_t i = start; i < end; ++i) {
            if (csv[i] == L'"') q = !q;
            if (csv[i] == L',' && !q) ++n;
        }
        commas.insert(n);
        start = end + 2;
    }
    Check(commas.size() == 1, L"every CSV row has the same number of columns");
    Check(CostText(r, p, 100.0).find(L"20.0%") != std::wstring::npos, L"text copy has the share");
}

void Features(const AdapterInfo& gpu, const std::wstring& model) {
    CostRequest r = Request(gpu);
    r.neuralModelPath = model;
    if (!model.empty()) r.neural.runtime = NeuralRuntime::Vendor;
    r.neural.passes = 2;
    const CostProgress p = Run(r);
    Check(p.finished && p.error.empty(), gpu.name + L": complete test finishes " + p.error);
    std::map<std::wstring, int> seen;
    for (const CostResult& x : p.results) {
        ++seen[x.featureId];
        const bool ok = !x.reason.empty() ? x.ms == 0.0 : std::isfinite(x.ms) && x.ms >= 0.0 && x.ms < 2000.0 && x.samples > 0 && x.p95Ms >= 0.0;
        if (!ok) Check(false, x.name + L" has neither a measurement nor a reason");
        const bool vendor = x.featureId == L"neural"; // what a runtime or model refuses is a reason, not a fault of the test
        if ((!vendor && x.reason.find(L"failed") != std::wstring::npos) || x.reason == L"Not measured.") Check(false, x.name + L": " + x.reason);
    }
    for (const CostFeatureInfo& f : CostFeatures()) {
        const std::wstring reason = CostUnavailable(f.id, r, gpu);
        Check(seen[f.id] > 0, gpu.name + L": " + f.id + (reason.empty() ? L" ran" : L": " + reason));
    }
    std::printf("      %.1f s, %u discarded intervals\n", p.seconds, p.discardedIntervals);
    Check(p.seconds < 62.0, L"total time is bounded");
    Check(!p.summary.empty(), L"has a summary");
}

void Monotone(const AdapterInfo& gpu) {
    CostRequest r = Request(gpu);
    const CostProgress low = Run(r);
    r.from = {1920, 1080};
    r.to = {3840, 2160};
    const CostProgress large = Run(r);
    int compared = 0;
    for (const CostResult& a : low.results) {
        if (!a.reason.empty() || a.ms < 0.1 || a.group == L"Overlays") continue;
        const CostResult* b = Find(large, a.name);
        if (!b) continue;
        ++compared;
        Check(b->ms > a.ms * 1.2, gpu.name + L": " + a.name + L" costs more at the larger resolution (" + std::to_wstring(a.ms) + L" -> " +
                                      std::to_wstring(b->ms) + L" ms)");
    }
    Check(compared >= 6, gpu.name + L": compared " + std::to_wstring(compared) + L" features");
    CostRequest f = Request(gpu);
    f.group = L"Frame generation";
    f.flowScale = 0.25f;
    const CostProgress slow = Run(f);
    f.flowScale = 0.8f;
    const CostProgress high = Run(f);
    const CostResult *a = Find(slow, L"Motion analysis"), *b = Find(high, L"Motion analysis");
    Check(a && b && b->ms > a->ms, gpu.name + L": a higher flow scale costs more");
}

void Repeat(const AdapterInfo& gpu) {
    const CostRequest r = Request(gpu);
    const CostProgress one = Run(r), two = Run(r);
    int outside = 0, compared = 0;
    for (const CostResult& a : one.results) {
        const CostResult* b = Find(two, a.name);
        if (!a.reason.empty() || !b || a.ms < 0.2) continue;
        ++compared;
        const double d = std::abs(a.ms - b->ms) / a.ms;
        if (d > 0.10) ++outside;
        std::printf("      %-42ls %8.3f %8.3f ms  %+5.1f%%\n", a.name.c_str(), a.ms, b->ms, (b->ms / a.ms - 1.0) * 100.0);
    }
    Check(compared > 0 && outside == 0, gpu.name + L": " + std::to_wstring(compared) + L" results above 0.2 ms repeat within 10%");
}

void Cancel(const AdapterInfo& gpu, const std::wstring& model) {
    for (const DWORD delay : {0u, 150u, 900u, 2500u, 6000u}) {
        CostRequest r = Request(gpu);
        CostBenchmark b;
        std::wstring error;
        if (!b.Start(r, error)) { Check(false, error); continue; }
        Sleep(delay);
        const int64_t t0 = QpcNow();
        b.Cancel();
        b.Wait();
        const double ms = QpcToMs(QpcNow() - t0);
        Check(ms < 1000.0 && b.Progress().finished && b.Progress().cancelled,
              gpu.name + L": cancel after " + std::to_wstring(delay) + L" ms took " + std::to_wstring(static_cast<int>(ms)) + L" ms");
        Check(b.Start(r, error), L"can be started again");
        Check(!b.Start(r, error), L"a second start while running is refused");
    }
    if (model.empty() || gpu.vendor != Vendor::Nvidia) return;
    for (const DWORD delay : {300u, 2500u}) { // starting and stopping the vendor runtime cannot be interrupted: reported, not judged
        CostRequest r = Request(gpu);
        r.group = L"Neural rendering";
        r.neuralModelPath = model;
        if (!model.empty()) r.neural.runtime = NeuralRuntime::Vendor;
        r.neural.passes = 8;
        CostBenchmark b;
        std::wstring error;
        b.Start(r, error);
        Sleep(delay);
        const int64_t t0 = QpcNow();
        b.Cancel();
        b.Wait();
        std::printf("      neural rendering: cancel after %lu ms took %.0f ms\n", delay, QpcToMs(QpcNow() - t0));
    }
}

bool g_leakOnPurpose = false; // --leak-on-purpose: proves that the leak check can fail

void Leak(const AdapterInfo& gpu, const std::wstring& model) {
    ComPtr<IDXGIFactory4> factory;
    CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    ComPtr<IDXGIAdapter3> adapter;
    factory->EnumAdapterByLuid(gpu.luid, IID_PPV_ARGS(&adapter));
    auto usage = [&] {
        DXGI_QUERY_VIDEO_MEMORY_INFO i{};
        if (adapter) adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &i);
        return i.CurrentUsage;
    };
    CostRequest r = Request(gpu);
    r.neuralModelPath = model;
    if (!model.empty()) r.neural.runtime = NeuralRuntime::Vendor;
    Run(r); // driver and shader caches
    Run(r);
    DWORD h0 = 0, h1 = 0;
    GetProcessHandleCount(GetCurrentProcess(), &h0);
    const UINT64 m0 = usage();
    for (int i = 0; i < 3; ++i) Run(r);
    GetProcessHandleCount(GetCurrentProcess(), &h1);
    if (g_leakOnPurpose) {
        std::wstring error;
        if (auto d = GpuDevice::Create(&gpu.luid, error)) d->Device()->AddRef();
    }
    const UINT64 m1 = usage();
    std::printf("      handles %lu -> %lu, GPU memory %.1f -> %.1f MB\n", h0, h1, double(m0) / 1e6, double(m1) / 1e6);
    Check(h1 < h0 + 60, gpu.name + L": no handle leak in three runs");
    Check(m1 < m0 + 2ull * 1024 * 1024, gpu.name + L": no GPU memory leak in three runs");

    // With the debug layer (Debug builds): nothing of ours may be alive.
    const HMODULE lib = GetModuleHandleW(L"dxgidebug.dll");
    const auto get = lib ? reinterpret_cast<HRESULT(WINAPI*)(REFIID, void**)>(GetProcAddress(lib, "DXGIGetDebugInterface")) : nullptr;
    ComPtr<IDXGIInfoQueue> queue;
    ComPtr<IDXGIDebug> debug;
    adapter.Reset();
    factory.Reset();
    if (!get || FAILED(get(IID_PPV_ARGS(&queue))) || FAILED(get(IID_PPV_ARGS(&debug)))) {
        std::printf("skip  the Direct3D debug layer is not active in this build\n");
        return;
    }
    constexpr GUID all{0xe48ae283, 0xda80, 0x490b, {0x87, 0xe6, 0x43, 0xe9, 0xa9, 0xcf, 0xda, 0x08}}; // DXGI_DEBUG_ALL
    UINT64 bad = 0;
    for (UINT64 i = 0; i < queue->GetNumStoredMessages(all); ++i) {
        SIZE_T n = 0;
        queue->GetMessage(all, i, nullptr, &n);
        std::vector<char> buf(n);
        auto* m = reinterpret_cast<DXGI_INFO_QUEUE_MESSAGE*>(buf.data());
        if (FAILED(queue->GetMessage(all, i, m, &n))) continue;
        if (m->Severity <= DXGI_INFO_QUEUE_MESSAGE_SEVERITY_ERROR) {
            if (++bad <= 5) std::printf("      %s\n", m->pDescription);
        }
    }
    Check(bad == 0, gpu.name + L": debug layer errors: " + std::to_wstring(bad));
    queue->ClearStoredMessages(all);
    debug->ReportLiveObjects(all, static_cast<DXGI_DEBUG_RLO_FLAGS>(DXGI_DEBUG_RLO_DETAIL | DXGI_DEBUG_RLO_IGNORE_INTERNAL));
    UINT64 live = 0;
    for (UINT64 i = 0; i < queue->GetNumStoredMessages(all); ++i) {
        SIZE_T n = 0;
        queue->GetMessage(all, i, nullptr, &n);
        std::vector<char> buf(n);
        auto* m = reinterpret_cast<DXGI_INFO_QUEUE_MESSAGE*>(buf.data());
        if (FAILED(queue->GetMessage(all, i, m, &n))) continue;
        const std::string text(m->pDescription ? m->pDescription : "");
        if (text.find("Live") != std::string::npos && text.find("Refcount") != std::string::npos && ++live <= 12) std::printf("      %s\n", text.c_str());
    }
    Check(live == 0, gpu.name + L": live objects after the test: " + std::to_wstring(live));
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    InitLog(L"cost_benchmark_smoke.log");
    std::wstring gpuName, mainName, only, model, group;
    bool print = false, csv = false;
    CostRequest r;
    r.from = {1280, 720};
    r.to = {1920, 1080};
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        auto next = [&] { return i + 1 < argc ? argv[++i] : L""; };
        if (a == L"--gpu") gpuName = next();
        else if (a == L"--main") mainName = next();
        else if (a == L"--only") only = next();
        else if (a == L"--model") model = next();
        else if (a == L"--group") group = next();
        else if (a == L"--print") print = true;
        else if (a == L"--csv") csv = true;
        else if (a == L"--leak-on-purpose") g_leakOnPurpose = true;
        else if (a == L"--from") r.from = ParseSize(next());
        else if (a == L"--to") r.to = ParseSize(next());
        else if (a == L"--flow") r.flowScale = static_cast<float>(_wtof(next()));
        else if (a == L"--passes") r.neural.passes = static_cast<uint32_t>(_wtoi(next()));
    }
    const auto adapters = GpuDevice::EnumerateAdapters();
    if (print) {
        for (const auto& a : adapters) {
            if (a.isSoftware) continue;
            if (!gpuName.empty() && LuidIsZero(r.gpu) && a.name.find(gpuName) != std::wstring::npos) r.gpu = a.luid;
            if (!mainName.empty() && a.name.find(mainName) != std::wstring::npos) r.mainGpu = a.luid;
        }
        r.group = group;
        r.neuralModelPath = model;
        if (!model.empty()) r.neural.runtime = NeuralRuntime::Vendor;
        const CostProgress p = Run(r);
        std::printf("%ls", (csv ? CostCsv(r, p, 140.0) : CostText(r, p, 140.0)).c_str());
        std::printf("\n%.1f s, %u discarded intervals %ls\n", p.seconds, p.discardedIntervals, p.error.c_str());
        return p.error.empty() ? 0 : 1;
    }
    if (only == L"handles") { // growth of the handle count per group, for finding the source of a leak
        for (const auto& a : adapters) {
            if (a.isSoftware || (!gpuName.empty() && a.name.find(gpuName) == std::wstring::npos)) continue;
            for (const auto& g : CostGroups()) {
                CostRequest q = Request(a);
                q.group = g;
                Run(q);
                DWORD h0 = 0, h1 = 0;
                GetProcessHandleCount(GetCurrentProcess(), &h0);
                for (int i = 0; i < 4; ++i) Run(q);
                GetProcessHandleCount(GetCurrentProcess(), &h1);
                std::printf("%ls: %lu -> %lu handles in 4 runs\n", g.c_str(), h0, h1);
            }
        }
        return 0;
    }
    auto want = [&](const wchar_t* t) { return only.empty() || only == t; };
    if (want(L"units")) Units();
    for (const auto& a : adapters) {
        if (a.isSoftware || (!gpuName.empty() && a.name.find(gpuName) == std::wstring::npos)) continue;
        std::printf("\n== %ls\n", a.name.c_str());
        if (want(L"features")) Features(a, model);
        if (want(L"cancel")) Cancel(a, model);
        if (want(L"monotone")) Monotone(a);
        if (want(L"repeat")) Repeat(a);
        if (want(L"leak")) Leak(a, model);
    }
    std::printf("\n%d checks, %d failed\n", g_checks, g_failed);
    return g_failed;
}
