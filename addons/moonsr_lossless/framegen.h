// SPDX-License-Identifier: GPL-3.0-only
// Direct3D implementation. See NOTICE.md for the graph and binding references.
#pragma once
#include "compute.h"

namespace lossless {
struct Fourth final : Compute {
    std::vector<fg4::Pass> steps[2];
    size_t prepared = 0, synthesis = 0;
    int bank = 0;
    int maskHistory = empty;

    Fourth(ID3D11Device* d, Config c) : Compute(d, c) {
        Plan plan(size, cfg.flow, cfg.hud);
        constexpr DXGI_FORMAT formats[] = {rgba, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R8_UNORM};
        for (auto& i : plan.images) Add(i.size, formats[int(i.format)]);
        if (cfg.hud) maskHistory = plan.maskData[1];
        for (int i : {0, 1}) {
            plan.build(i);
            prepared = plan.prepareEnd;
            synthesis = plan.synthBegin;
            steps[i] = std::move(plan.steps);
        }
        for (auto& p : steps[0]) Load(p.id);
    }

    void Execute(size_t start, size_t end) {
        for (size_t i = start; i < end; ++i) {
            auto& p = steps[bank][i];
            Dispatch(p.id, p.in, p.out, p.groups);
        }
    }

    void Render(float t, bool pair) override {
        Constants data{};
        data.Float(4, 1.f / cfg.flow);
        if (!seeded || pair) {
            Bind(data);
            if (!seeded) {
                if (maskHistory != empty) {
                    const float zero[4]{};
                    ctx->ClearUnorderedAccessViewFloat(images[maskHistory].uav.Get(), zero);
                }
                std::swap(now, old);
                Execute(0, prepared);
                std::swap(now, old);
                seeded = true;
            }
            bank ^= 1;
            Execute(0, synthesis);
        }
        data.Float(5, t);
        Bind(data);
        Execute(synthesis, steps[bank].size());
    }
};

// LSFG 3.1. Keep features for three consecutive *real* frames. Motion refinement
// depends on the requested phase, while feature extraction and HUD analysis do not.
struct Third final : Compute {
    struct Level {
        Ids half[2], x, y, features[3];
        int motion = empty, detail = empty, mask = empty;
    } levels[7];
    Ids mips, ui;
    int bank = 0;
    bool fast;
    Constants params;

    Third(ID3D11Device* d, Config c) : Compute(d, c), fast(c.model == FG3Fast) {
        Extent e{int(std::round(size.w * c.flow)), int(std::round(size.h * c.flow))};
        for (int i = 0; i < 7; ++i, e = e.half()) {
            auto& l = levels[i];
            const auto q = e.half().half();
            mips.push_back(Add(e, DXGI_FORMAT_R8_UNORM));
            for (auto& a : l.half) a = Group(fast ? 1 : 2, e.half());
            l.x = Group(fast ? 3 : 4, q);
            l.y = Group(fast ? 2 : 4, q);
            for (auto& f : l.features) f = Group(fast ? 2 : 4, q);
            l.motion = Add(q, fp);
            if (i < 3) {
                l.detail = Add(q, fp);
                l.mask = Add(q, fp);
            }
            if (i < 6) ui.push_back(cfg.hud ? Add(q, DXGI_FORMAT_R8_UNORM) : empty);
        }
        params.Float(6, 1.f / c.flow);
        params.Float(8, .5f);
        Load(255);
        Load(256);
        for (int i = fast ? 280 : 257; i <= (fast ? 302 : 279); ++i) Load(i);
    }

    void Features() {
        Run(255, {source}, mips, 64);
        const int k = fast ? 290 : 267;
        for (int i = 0; i < 7; ++i) {
            auto& l = levels[i];
            Run(k, {mips[i]}, l.half[0]);
            Run(k+1, l.half[0], l.half[1]);
            Run(k+2, l.half[1], l.y);
            Run(k+3, l.y, l.features[bank]);
        }
    }

    void Render(float t, bool pair) override {
        const auto join = &Plan::join;
        auto& top = levels[0];
        if (!seeded || pair) {
            params.v[2] = params.v[3] = 0;
            params.Float(7, t);
            Bind(params);
            if (!seeded) {
                std::swap(now, old);
                Features();
                std::swap(now, old);
                seeded = true;
                // First HUD input repeats the previous frame until a third capture exists.
                if (cfg.hud) {
                    for (size_t i = 0; i < top.features[bank].size(); ++i) {
                        ComPtr<ID3D11Resource> a, b;
                        images[top.features[bank][i]].srv->GetResource(&a);
                        images[top.features[(bank+2)%3][i]].srv->GetResource(&b);
                        ctx->CopyResource(b.Get(), a.Get());
                    }
                }
            }
            bank = (bank + 1) % 3;
            Features();
            if (cfg.hud) {
                auto& f = top.features;
                int k = fast ? 298 : 275;
                Ids x{top.x[0], top.x[1]}, y{top.y[0], top.y[1]};
                Run(k, join(join(f[(bank+1)%3], f[(bank+2)%3]), f[bank]), x, 8, white.Get());
                Run(k+1, x, y);
                Run(k+2, y, x);
                Run(k+3, x, y);
                Run(k+4, y, ui, 32);
            }
        }
        params.Float(7, t);
        for (int i = 6; i >= 0; --i) {
            auto& l = levels[i];
            const auto inputs = join(l.features[(bank+2)%3], l.features[bank]);
            const int coarse = i == 6 ? empty : levels[i+1].motion;
            const int overlay = ui[std::min(i, 5)];
            const Ids three{l.x[0], l.x[1], l.x[2]};
            const Ids scratch = fast ? Ids{l.x[0], l.x[1]} : l.x;
            for (int detail = 0; detail <= int(i < 3); ++detail) {
                const int parent = detail && i == 2 ? empty : coarse;
                params.v[2] = parent == empty;
                params.v[3] = detail && i == 2;
                Bind(params);
                Run(fast ? 280 : 257, join(inputs, {parent}), three, 8, white.Get());
                const int k = (fast ? 282 : 259) + 4 * detail;
                Run(k, three, l.y);
                Run(k+1, l.y, scratch);
                Run(k+2, scratch, l.y);
                Run(k+3, join(l.y, {parent, overlay}), {detail ? l.detail : l.motion});
            }
            if (i >= 3) continue;
            const int k = fast ? 294 : 271;
            Ids x{l.x[0]}, y{l.y[0]};
            if (!fast) { x.push_back(l.x[1]); y.push_back(l.y[1]); }
            Run(fast ? 281 : 258, join(inputs, {i == 2 ? empty : coarse, levels[i+1].detail}), y, 8, white.Get());
            Run(k, y, x);
            Run(k+1, x, y);
            Run(k+2, y, x);
            Run(k+3, join(x, {levels[i+1].mask}), {l.mask});
        }
        Run(256, {previous, source, top.motion, top.detail, top.mask}, {output}, 16);
    }
};
} // namespace lossless
