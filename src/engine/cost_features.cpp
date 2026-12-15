// The features of the performance test. To add one, append an entry to CostFeatureRegistry at the end of this file; the
// interface, the CSV and the smoke test pick it up. See documentation/ADDING_A_BENCHMARK.md.
#include "engine/cost_features.h"

#include "aa/aa_pass.h"
#include "cursor/cursor_overlay.h"
#include "engine/engine.h"
#include "engine/remote_stages.h"
#include "framegen/frame_generator.h"
#include "neural/neural_bridge.h"
#include "overlay/stats_overlay.h"
#include "relief/relief_pass.h"
#include "upscale/alsr_upscaler.h"
#include "upscale/scale_pass.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace moonsr {
namespace {

using Microsoft::WRL::ComPtr;

constexpr double kAutoGameFps = 60.0;       // Auto: frame rate of the game behind "how many frames can be generated"
constexpr double kMaxGeneratedPerReal = 19.0; // the engine's highest multiplier is 20x
constexpr double kNoiseMs = 0.03;           // a difference of two measurements below this is not shown as a number

bool Remote(const CostRequest& r) { return !LuidIsZero(r.mainGpu) && !LuidEqual(r.mainGpu, r.gpu); }
std::wstring Percent(float share) { return std::format(L"{:.0f}%", share * 100.0f); }
std::wstring Text(Size s) { return std::format(L"{}x{}", s.width, s.height); }

// A local generator that is fed the test picture.
struct Motion {
    std::unique_ptr<FrameGenerator> fg;
    uint64_t index = 0;
    std::wstring error;

    bool Create(CostRun& run, const FrameGenSettings& s) {
        fg = FrameGenerator::Create(run.Device(), error);
        if (!fg) return false;
        return Set(run, s);
    }
    // New settings restart the history: two frames make the first pair.
    bool Set(CostRun& run, const FrameGenSettings& s) {
        fg->SetSettings(s);
        const bool ok = Push(run) && Push(run);
        if (!ok) error = L"The motion analysis failed on this GPU.";
        return ok;
    }
    bool Push(CostRun& run) {
        ++index;
        return fg->PushFrame(run.Frame(index), run.FrameRect(), static_cast<int64_t>(index));
    }
};

FrameGenSettings FgSettings(const CostRequest& r) {
    FrameGenSettings s;
    s.flowScale = r.flowScale;
    return s;
}

CostTiming Plus(const CostTiming& a, const CostTiming& b) { return {a.ms + b.ms, a.p95Ms + b.p95Ms, std::min(a.samples, b.samples)}; }

// ------------------------------------------------------------------------------------------------------------ upscaling

std::wstring UpscaleUnavailable(const CostRequest& r, const AdapterInfo&) {
    if (r.from.width > r.to.width || r.from.height > r.to.height)
        return L"The game resolution is larger than the output, so there is nothing to upscale.";
    return {};
}

void RunScaler(CostRun& run, const ScalerDesc& scaler) {
    std::wstring error;
    const auto pass = ScalePass::Create(run.Device(), error);
    ID3D11RenderTargetView* rtv = run.Target(run.Request().to);
    if (!pass || !rtv) return run.AddReason(scaler.name, error.empty() ? run.Fail() : error);
    ScaleSettings s;
    s.scaler = scaler.kind;
    uint64_t i = 0;
    const auto t = run.Time({[&] { return pass->Render(run.Frame(++i), run.FrameRect(), rtv, run.Request().to, s); }});
    run.Add(scaler.name, t.empty() ? CostTiming{} : t[0]);
}

void RunTemporalScaler(CostRun& run, ScalerKind kind) {
    const std::wstring name = ScalePass::ScalerName(kind);
    std::wstring error;
    Motion motion;
    const auto alsr = AlsrUpscaler::Create(run.Device(), error);
    const RectI content = run.Content();
    const Size out{static_cast<uint32_t>(content.Width()), static_cast<uint32_t>(content.Height())};
    ID3D11RenderTargetView* rtv = run.Target(out);
    if (!alsr || !motion.Create(run, FgSettings(run.Request())) || !rtv)
        return run.AddReason(name, !alsr ? error : !motion.error.empty() ? motion.error : run.Fail());
    AlsrSettings s;
    s.v3 = kind == ScalerKind::MoonSRV3;
    const auto t = run.Time({[&] { return motion.Push(run); }, [&] { return alsr->Render(*motion.fg, rtv, out, s); }});
    if (t.empty()) return run.Add(name, {});
    run.Add(name, Plus(t[0], t[1]),
            std::format(L"Motion analysis {:.2f} ms (flow scale {}) + reconstruction {:.2f} ms. Frame generation on the same GPU shares the "
                        L"motion analysis.", t[0].ms, Percent(run.Request().flowScale), t[1].ms));
    run.Summary(std::format(L"{} takes {:.2f} ms per frame from {} to {}.", name, t[0].ms + t[1].ms, Text(run.Request().from),
                            Text(run.Request().to)));
}

void RunSharpening(CostRun& run) {
    std::wstring error;
    const auto pass = ScalePass::Create(run.Device(), error);
    ID3D11RenderTargetView* rtv = run.Target(run.Request().to);
    if (!pass || !rtv) return run.AddReason(L"Sharpening", error.empty() ? run.Fail() : error);
    ScaleSettings off, on;
    off.scaler = on.scaler = ScalerKind::Bilinear;
    on.sharpness = 0.5f;
    uint64_t i = 0;
    const auto t = run.Time({[&] { return pass->Render(run.Frame(++i), run.FrameRect(), rtv, run.Request().to, off); },
                             [&] { return pass->Render(run.Frame(i), run.FrameRect(), rtv, run.Request().to, on); }});
    if (t.empty()) return run.Add(L"Sharpening", {});
    CostTiming d = t[1];
    d.ms = std::max(0.0, t[1].ms - t[0].ms);
    d.p95Ms = std::max(d.ms, t[1].p95Ms - t[0].ms);
    run.Add(L"Sharpening", d, L"Added to the scaler when Sharpness is above 0%");
}

// ---------------------------------------------------------------------------------------------------------- anti-aliasing

void RunAa(CostRun& run, AaMode mode, const wchar_t* name) {
    std::wstring error;
    const auto pass = AaPass::Create(run.Device(), error);
    const Size out = run.Request().to;
    ID3D11RenderTargetView* rtv = run.Target(out);
    if (!pass || !rtv || !run.Scaled(0)) return run.AddReason(name, error.empty() ? run.Fail() : error);
    AaSettings s;
    s.mode = mode;
    pass->SetSettings(s);
    const RectI content = run.Content();
    const float scale = static_cast<float>(content.Width()) / static_cast<float>(run.Request().from.width);
    uint64_t i = 0;
    if (mode != AaMode::Temporal) {
        const auto t = run.Time({[&] { return pass->Apply(run.Scaled(++i), out, rtv, out, content, scale); }});
        return run.Add(name, t.empty() ? CostTiming{} : t[0], L"Balanced quality, at the output resolution");
    }
    const auto estimator = MotionEstimator::Create(run.Device(), error, false);
    if (!estimator) return run.AddReason(name, error);
    FrameGenSettings motionSettings;
    motionSettings.flowScale = 0.25f; // Matches the live Balanced AA preset.
    motionSettings.preciseMotion = true;
    estimator->SetSettings(motionSettings);
    ComPtr<ID3D11Texture2D> sources[2];
    for (uint32_t frame = 0; frame < 2; ++frame) {
        ComPtr<ID3D11Resource> resource;
        run.Scaled(frame)->GetResource(&resource);
        if (FAILED(resource.As(&sources[frame]))) return run.AddReason(name, L"Could not read the AA test texture.");
    }

    const auto t = run.Time({[&] { ++i; return estimator->PushFrame(sources[i & 1].Get(), content, static_cast<int64_t>(i)); },
                             [&] {
        const MotionFieldView field = estimator->MotionField();
        AaMotionInput in;
        in.frameSize = estimator->FrameSize();
        in.flow = field.flow;
        in.cells = field.cells;
        in.cellSizePx = field.cellSizePx;
        in.staticMask = field.staticMask;
        in.stats = field.stats;
        in.sceneCutIndex = field.sceneCutIndex;
        in.seedHistory = true;
        return pass->Apply(run.Scaled(i), out, rtv, out, content, scale, &in);
    }});
    if (t.empty()) return run.Add(name, {});
    run.Add(name, Plus(t[0], t[1]), std::format(L"AA motion analysis {:.2f} ms at quarter resolution + filter {:.2f} ms",
                                              t[0].ms, t[1].ms));
}

// --------------------------------------------------------------------------------------------------------- Smart parallax

void RunRelief(CostRun& run, ReliefTier tier, const wchar_t* name) {
    std::wstring error;
    const auto pass = ReliefPass::Create(run.Device(), error);
    const Size out = run.Request().to;
    ID3D11RenderTargetView* rtv = run.Target(out);
    if (!pass || !rtv || !run.Scaled(0)) return run.AddReason(name, error.empty() ? run.Fail() : error);
    ReliefSettings s;
    s.tier = tier;
    s.autoDisable = false; // the test picture is not a game
    pass->SetSettings(s);
    const RectI content = run.Content();
    const float scale = static_cast<float>(content.Width()) / static_cast<float>(run.Request().from.width);
    const bool needsMotion = tier == ReliefTier::MotionDepth;
    Motion motion;
    if (needsMotion && !motion.Create(run, FgSettings(run.Request()))) return run.AddReason(name, motion.error);
    uint64_t i = 0;
    std::vector<std::function<bool()>> sections;
    if (needsMotion) sections.push_back([&] { return motion.Push(run); });
    sections.push_back([&] {
        ++i;
        const MotionFieldView f = needsMotion ? motion.fg->MotionField() : MotionFieldView{};
        return pass->Analyse(run.Frame(i), run.FrameRect(), f.valid ? &f : nullptr, static_cast<int64_t>(i));
    });
    sections.push_back([&] { return pass->Apply(run.Scaled(i), out, rtv, out, content, 1.0f, scale); });
    const auto t = run.Time(sections);
    if (t.empty()) return run.Add(name, {});
    const size_t a = needsMotion ? 1 : 0;
    CostTiming total = Plus(t[a], t[a + 1]);
    std::wstring info = std::format(L"Analysis {:.2f} ms + apply {:.2f} ms", t[a].ms, t[a + 1].ms);
    if (needsMotion) {
        total = Plus(total, t[0]);
        info += std::format(L" + motion analysis {:.2f} ms (shared with frame generation on the same GPU)", t[0].ms);
    }
    run.Add(name, total, info);
}

// -------------------------------------------------------------------------------------------------------- frame generation

double AutoGenerated(double pushMs, double drawMs) {
    if (drawMs <= 0.0) return 0.0;
    return std::clamp((1000.0 - kAutoGameFps * pushMs) / drawMs, 0.0, kAutoGameFps * kMaxGeneratedPerReal);
}

std::wstring AutoInfo(double generated) {
    if (generated < 1.0) return std::format(L"Too slow for a game at {:.0f} fps on this GPU", kAutoGameFps);
    if (generated >= kAutoGameFps * kMaxGeneratedPerReal)
        return std::format(L"Reaches the limit of 20x in a game at {:.0f} fps: {:.0f} generated frames per second", kAutoGameFps, generated);
    return std::format(L"Calculated: up to about {:.0f} generated frames per second in a game at {:.0f} fps", generated, kAutoGameFps);
}

void RunFrameGenLocal(CostRun& run) {
    const CostRequest& r = run.Request();
    ID3D11RenderTargetView* rtv = run.Target(r.from);
    Motion motion;
    if (!rtv || !motion.Create(run, FgSettings(r))) return run.AddReason(L"Frame generation", rtv ? motion.error : run.Fail());
    const auto t = run.Time({[&] { return motion.Push(run); }, [&] { return motion.fg->Interpolate(0.5f, rtv); }});
    if (t.empty()) return run.Add(L"Frame generation", {});
    run.Add(L"Motion analysis", t[0], L"Once per real frame. Share shown for 2x.", 0.5);
    run.Add(L"One generated frame", t[1], L"For each generated frame. Share shown for 2x.", 0.5);
    const auto pair = [&] { return motion.Push(run) && motion.fg->Interpolate(0.5f, rtv); };
    CostTiming s2 = run.Sustained(run.Device(), pair);
    // Back to back it takes about as long as the two parts. Much longer means that another program is using the GPU.
    auto disturbed = [&] { return s2 && s2.ms > 1.35 * (t[0].ms + t[1].ms) + 0.1; };
    if (disturbed())
        if (const CostTiming again = run.Sustained(run.Device(), pair); again && again.ms < s2.ms) s2 = again;
    if (!s2) return run.Add(L"2x, as fast as possible", {});
    const double fps = 1000.0 / s2.ms;
    if (disturbed()) run.Summary(L"Another program seems to be using this GPU, so the results are lower than normal.");
    run.Add(L"2x, as fast as possible", s2,
            std::format(L"Up to about {:.0f} generated frames per second", fps), 0.5, fps);
    if (!Remote(r))
        run.Summary(std::format(L"This GPU can generate about {:.0f} frames per second at {} flow (2x, {}) when nothing else uses it.", fps,
                                Percent(r.flowScale), Text(r.from)));

    FrameGenSettings precise = FgSettings(r);
    precise.preciseMotion = true;
    if (!motion.Set(run, precise)) return run.AddReason(L"Auto and 3x or more (precise motion)", motion.error);
    const auto p = run.Time({[&] { return motion.Push(run); }, [&] { return motion.fg->Interpolate(0.35f, rtv); }});
    if (p.empty()) return run.Add(L"Auto and 3x or more", {});
    const double generated = AutoGenerated(p[0].ms, p[1].ms);
    run.Add(L"Auto and 3x or more (precise motion)", Plus(p[0], p[1]), AutoInfo(generated), 0.5, generated);
    if (!Remote(r) && generated >= 1.0)
        run.Summary(std::format(L"In Auto, from a game at {:.0f} fps, it can generate up to about {:.0f} frames per second.", kAutoGameFps, generated));
}

std::wstring RemoteUnavailable(const CostRequest& r, const AdapterInfo&) {
    return Remote(r) ? std::wstring() : std::wstring(L"The tested GPU is also the Upscaling GPU, so no frames have to be copied.");
}

struct RemoteFg {
    std::unique_ptr<FrameGenerator> fg;
    ID3D11RenderTargetView* rtv = nullptr;
    uint64_t index = 0;
    std::wstring error;

    bool Create(CostRun& run, const FrameGenSettings& s) {
        rtv = run.Target(run.Request().from, true);
        fg = CreateRemoteFrameGenerator(*run.MainDevice(), run.Device(), false, error);
        if (!rtv && error.empty()) error = run.Fail();
        if (!fg || !rtv) return false;
        return Set(run, s);
    }
    bool Set(CostRun& run, const FrameGenSettings& s) {
        fg->SetSettings(s);
        const bool ok = Step(run, 0) && Step(run, 0);
        if (!ok) error = L"Frame generation on the other GPU failed.";
        return ok;
    }
    bool Step(CostRun& run, uint32_t generated) {
        ++index;
        bool ok = fg->PushFrame(run.MainFrame(index), run.FrameRect(), static_cast<int64_t>(index));
                for (uint32_t k = 1; ok && k <= generated; ++k) ok = fg->Interpolate(static_cast<float>(k) / static_cast<float>(generated + 1), rtv);
        return ok;
    }
    CostTiming Measure(CostRun& run, uint32_t generated) {
        return run.Sustained(*run.MainDevice(), [&] { return Step(run, generated); });
    }
};

void RunFrameGenRemote(CostRun& run) {
    const CostRequest& r = run.Request();
    const std::wstring other = run.MainDevice()->Info().name;
    const std::wstring name = L"2x, with copies to and from " + other;
    RemoteFg g;
    if (!g.Create(run, FgSettings(r))) return run.AddReason(name, g.error);
    const CostTiming t = g.Measure(run, 1);
    if (!t) return run.Add(name, {});
    const double fps = 1000.0 / t.ms;
    run.Add(name, t, std::format(L"Up to about {:.0f} generated frames per second. Copies included.", fps), 0.5, fps);
    run.Summary(std::format(L"With {} showing the picture, this GPU can generate about {:.0f} frames per second at {} flow (2x, {}) when "
                            L"nothing else uses either GPU.", other, fps, Percent(r.flowScale), Text(r.from)));
    FrameGenSettings precise = FgSettings(r);
    precise.preciseMotion = true;
    if (!g.Set(run, precise)) return run.AddReason(L"Auto and 3x or more", g.error);
    const CostTiming p1 = g.Measure(run, 1);
    const CostTiming p4 = p1 ? g.Measure(run, 4) : CostTiming{};
    const std::wstring autoName = L"Auto and 3x or more, with copies to and from " + other;
    if (!p1 || !p4) return run.Add(autoName, {});
    const double draw = std::max(0.01, (p4.ms - p1.ms) / 3.0);
    const double generated = AutoGenerated(std::max(0.0, p1.ms - draw), draw);
    run.Add(autoName, p1, AutoInfo(generated), 0.5, generated);
    if (generated >= 1.0)
        run.Summary(std::format(L"In Auto, from a game at {:.0f} fps, it can generate up to about {:.0f} frames per second, copies included.",
                                kAutoGameFps, generated));
}

std::wstring HardwareUnavailable(const CostRequest&, const AdapterInfo& gpu) {
    return MatrixHardwareOf(gpu.vendor) == FrameGenAcceleration::None
               ? std::wstring(L"No tensor, matrix or XMX cores are known for this GPU.") : std::wstring();
}

void RunHardware(CostRun& run) {
    const std::wstring name = L"2x with hardware acceleration";
    FrameGenSettings off = FgSettings(run.Request()), on = off;
    on.hardwareAcceleration = true;
    // Frames in flight, so that the hand-over between Direct3D and the matrix hardware is included.
    std::function<CostTiming()> measure;
    std::function<bool(const FrameGenSettings&)> set;
    Motion motion;
    RemoteFg remote;
    FrameGenerator* fg = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    if (Remote(run.Request())) {
        if (!remote.Create(run, off)) return run.AddReason(name, remote.error);
        fg = remote.fg.get();
        set = [&](const FrameGenSettings& s) { return remote.Set(run, s); };
        measure = [&] { return remote.Measure(run, 1); };
    } else {
        rtv = run.Target(run.Request().from);
        if (!rtv || !motion.Create(run, off)) return run.AddReason(name, rtv ? motion.error : run.Fail());
        fg = motion.fg.get();
        set = [&](const FrameGenSettings& s) { return motion.Set(run, s); };
        measure = [&] { return run.Sustained(run.Device(), [&] { return motion.Push(run) && motion.fg->Interpolate(0.5f, rtv); }); };
    }
    const CostTiming shaders = measure();
    if (!shaders) return run.Add(name, {});
    if (!set(on)) return run.AddReason(name, L"The motion analysis failed on this GPU.");
    const CostTiming matrix = measure();
    if (!matrix) return run.Add(name, {});
    if (fg->Acceleration() == FrameGenAcceleration::None)
        return run.AddReason(name, L"This GPU or its driver offers no usable matrix hardware at these settings, so MoonSR uses ordinary shaders.");
    const double fps = 1000.0 / matrix.ms;
    run.Add(name, matrix, std::format(L"Up to about {:.0f} generated frames per second; {:.0f} without it{}", fps, 1000.0 / shaders.ms,
                                      Remote(run.Request()) ? L". Copies included." : L""), 0.5, fps);
}

// -------------------------------------------------------------------------------------------------------- neural rendering

std::wstring NeuralUnavailable(const CostRequest& r, const AdapterInfo& gpu) {
    if (r.neural.runtime == NeuralRuntime::Shader) return {};
    switch (gpu.vendor) {
    case Vendor::Nvidia:
        if (r.neuralModelPath.empty()) return L"No model is installed. Add one on the Neural rendering page.";
        return {};
    case Vendor::Amd:
        return NeuralBridge::AmdRuntimePath().empty() ? std::wstring(L"The AMD runtime is not installed. Add it on the Neural rendering page.")
                                                      : std::wstring();
    case Vendor::Intel:
        return NeuralBridge::IntelRuntimePath().empty() ? std::wstring(L"The Intel runtime is not installed. Add it on the Neural rendering page.")
                                                        : std::wstring();
    default: return L"Neural rendering does not support this GPU.";
    }
}

void RunNeural(CostRun& run) {
    const CostRequest& r = run.Request();
    GpuDevice& gpu = run.Device();
    const Vendor vendor = gpu.Info().vendor;
    NeuralSettings s = r.neural;
    const bool shader = s.runtime == NeuralRuntime::Shader;
    const uint32_t most = shader || vendor == Vendor::Nvidia ? 20u : vendor == Vendor::Amd ? 3u : 1u;
    const uint32_t passes = std::clamp<uint32_t>(r.neural.passes, 1, most);
    s.passes = 1;
    std::wstring error;
    // NVIDIA always in the helper process: it works on every GPU whatever devices this process has, and the runtime cannot
    // take the interface down with it.
    auto create = [&] {
        if (shader) return NeuralBridge::CreateShader(gpu, s, error);
        return vendor == Vendor::Nvidia ? CreateHostedNeuralBridge(gpu, gpu, r.neuralModelPath, s, error)
                                        : NeuralBridge::Create(gpu, {}, s, error);
    };
    auto bridge = create();
    if (!bridge) return run.AddReason(L"Neural rendering", error.empty() ? L"The runtime could not be started." : error);
    PictureSettings picture;
    uint64_t sequence = 0;
    bool reset = true;
    auto step = [&] {
        ID3D11Texture2D* out = nullptr;
        RectI rect{};
        ++sequence;
        const bool ok = bridge->Process(run.Frame(sequence), run.FrameRect(), QpcNow(), sequence, reset, picture, out, rect, error);
        reset = false;
        // Read the result, so that the frame only counts as finished when it exists.
        if (ok && out) {
            const D3D11_BOX box{0, 0, 0, 16, 16, 1};
            ComPtr<ID3D11Resource> target;
            if (ID3D11RenderTargetView* rtv = run.Target(r.from)) {
                rtv->GetResource(&target);
                D3D11_TEXTURE2D_DESC d{};
                out->GetDesc(&d);
                if (d.Format == DXGI_FORMAT_B8G8R8A8_UNORM) gpu.Context()->CopySubresourceRegion(target.Get(), 0, 0, 0, 0, out, 0, &box);
            }
        }
        return ok;
    };
    CostTiming one, before;
    for (uint32_t p = 1; p <= passes && !run.Cancelled(); ++p) {
        if (p > 1) {
            s.passes = p;
            bool ok = bridge->SupportsLiveSettings() && bridge->UpdateSettings(s, error);
            if (!ok) {
                bridge.reset();
                bridge = create();
                reset = true;
                ok = bridge != nullptr;
            }
            if (!ok) return run.AddReason(std::format(L"Pass {}", p), error);
        }
        error.clear();
        const std::wstring name = std::format(L"Pass {}", p);
        const CostTiming t = run.Sustained(gpu, step);
        if (!t) {
            if (!error.empty())
                run.AddReason(name, !shader && vendor == Vendor::Nvidia ? L"The installed model does not run on this GPU. RTX 20, 30 and 40 series cards need the "
                                                               L"FP16 version. (" + error + L")" : error);
            else run.Add(name, {});
            return;
        }
        if (p == 1) {
            one = t;
            run.Add(name, t, std::format(L"{} at {}% working resolution, including copies and picture processing", Text(r.from),
                                         s.resolutionPercent));
            run.Summary(std::format(L"One {} pass takes {:.3f} ms per frame ({} at {}% working resolution).",
                                    shader ? L"MoonNR" : L"DLSS 5", t.ms, Text(r.from), s.resolutionPercent));
        } else {
            CostTiming added = t;
            added.ms = std::max(0.0, t.ms - before.ms);
            added.p95Ms = std::max(added.ms, t.p95Ms - before.ms);
            run.Add(name, added, std::format(L"Added by this pass. {} passes together take {:.2f} ms.", p, t.ms));
        }
        before = t;
    }
    if (run.Cancelled() || !one || vendor == Vendor::Intel) return;
    // Picture adjustments are part of the neural rendering work: measured as the difference at one pass.
    const std::wstring name = L"Picture adjustments";
    if (passes > 1) {
        s.passes = 1;
        if (!bridge->SupportsLiveSettings() || !bridge->UpdateSettings(s, error)) return run.AddReason(name, L"Not measured.");
    }
    const CostTiming plain = run.Sustained(gpu, step);
    picture.enabled = true;
    picture.exposure = picture.contrast = picture.shadows = 25;
    picture.saturation = 130;
    picture.sharpen = 100;
    const CostTiming adjusted = plain ? run.Sustained(gpu, step) : CostTiming{};
    if (!plain || !adjusted) return run.Add(name, {});
    CostTiming d = adjusted;
    d.ms = adjusted.ms - plain.ms;
    d.p95Ms = std::max(d.ms, adjusted.p95Ms - plain.ms);
    if (d.ms < kNoiseMs) return run.AddReason(name, L"Too small to tell apart from the neural rendering itself.");
    run.Add(name, d, L"Added to neural rendering when adjustments are on");
}

// ----------------------------------------------------------------------------------------------------------------- overlay

void RunCounter(CostRun& run) {
    std::wstring error;
    const auto overlay = StatsOverlay::Create(run.Device(), error);
    ID3D11RenderTargetView* rtv = run.Target(run.Request().to);
    if (!overlay || !rtv) return run.AddReason(L"Frame counter", error.empty() ? run.Fail() : error);
    const auto t = run.Time({[&] { return overlay->Draw(rtv, run.Request().to, 60, 120); }});
    run.Add(L"Frame counter", t.empty() ? CostTiming{} : t[0]);
}

void RunCursor(CostRun& run) {
    const wchar_t* name = L"Mouse cursor in the scaled image";
    std::wstring error;
    const auto cursor = CursorOverlay::Create(run.Device(), error); // only Draw is used: the system cursor is not touched
    ID3D11RenderTargetView* rtv = run.Target(run.Request().to);
    if (!cursor || !rtv) return run.AddReason(name, error.empty() ? run.Fail() : error);
    CursorState state;
    state.visible = true;
    state.screenPos = {200, 200};
    state.shape = LoadCursorW(nullptr, IDC_ARROW);
    const HWND desktop = GetDesktopWindow();
    const auto t = run.Time({[&] { return cursor->Draw(state, desktop, rtv, run.Request().to, run.Content()); }});
    run.Add(name, t.empty() ? CostTiming{} : t[0]);
}

std::vector<CostFeature> Build() {
    std::vector<CostFeature> v;
    auto add = [&](std::wstring id, std::wstring name, const wchar_t* group, std::function<void(CostRun&)> run,
                   std::function<std::wstring(const CostRequest&, const AdapterInfo&)> unavailable = {}) {
        v.push_back({{std::move(id), std::move(name), group}, std::move(unavailable), std::move(run)});
    };

    const wchar_t* up = L"Upscaling";
    for (const ScalerDesc& d : Engine::ListScalers()) { // every scaler of the build, also future ones
        if (!d.available) continue;
        const std::wstring id = std::format(L"upscale.{}", static_cast<uint32_t>(d.kind));
        if (IsTemporalScaler(d.kind)) add(id, d.name, up, [d](CostRun& run) { RunTemporalScaler(run, d.kind); }, UpscaleUnavailable);
        else add(id, d.name, up, [d](CostRun& run) { RunScaler(run, d); }, UpscaleUnavailable);
    }
    add(L"upscale.sharpen", L"Sharpening", up, RunSharpening, UpscaleUnavailable);

    const wchar_t* fg = L"Frame generation";
    add(L"framegen.local", L"Frame generation on this GPU", fg, RunFrameGenLocal);
    add(L"framegen.remote", L"Frame generation with copies between GPUs", fg, RunFrameGenRemote, RemoteUnavailable);
    add(L"framegen.hardware", L"Hardware acceleration", fg, RunHardware, HardwareUnavailable);

    const wchar_t* nr = L"Neural rendering";
    add(L"neural", L"Neural rendering", nr, RunNeural, NeuralUnavailable);

    const wchar_t* aa = L"Anti-aliasing";
    add(L"aa.spatial", L"Spatial", aa, [](CostRun& run) { RunAa(run, AaMode::Spatial, L"Spatial"); });
    add(L"aa.directional", L"Directional", aa, [](CostRun& run) { RunAa(run, AaMode::Directional, L"Directional"); });
    add(L"aa.temporal", L"Temporal", aa, [](CostRun& run) { RunAa(run, AaMode::Temporal, L"Temporal"); });

    const wchar_t* relief = L"Smart parallax";
    add(L"relief.shading", L"Shading", relief, [](CostRun& run) { RunRelief(run, ReliefTier::Shading, L"Shading"); });
    add(L"relief.parallax", L"Parallax", relief, [](CostRun& run) { RunRelief(run, ReliefTier::Parallax, L"Parallax"); });
    add(L"relief.motion", L"Motion depth", relief, [](CostRun& run) { RunRelief(run, ReliefTier::MotionDepth, L"Motion depth"); });

    const wchar_t* overlay = L"Overlays";
    add(L"overlay.counter", L"Frame counter", overlay, RunCounter);
    add(L"overlay.cursor", L"Mouse cursor", overlay, RunCursor);
    return v;
}

} // namespace

const std::vector<CostFeature>& CostFeatureRegistry() {
    static const std::vector<CostFeature> registry = Build();
    return registry;
}

} // namespace moonsr
