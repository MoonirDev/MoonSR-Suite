// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "compute.h"

namespace lossless {
// Earlier networks have discrete phases. LSFG 2 has separate networks for
// halves, thirds and quarters. Reverse the input pair for the later phases.
struct Legacy final : Compute {
    struct Layer {
        int a, b, flow, mask;
        Ids half, tmp, x, y;
    } levels[7]{};
    Ids frames[2];
    bool first;
    Constants params;
    Legacy(ID3D11Device* d, Config c) : Compute(d, c), first(c.model == FG1) {
        const float scale = first ? 1.f : c.flow;
        params.Float(2, 1.f / size.w);
        params.Float(3, 1.f / size.h);
        params.Float(9, 1.f / scale);
        Extent e{int(std::round(size.w * scale)), int(std::round(size.h * scale))};
        for (auto& l : levels) {
            for (auto& f : frames) f.push_back(Add(e, DXGI_FORMAT_R8_UNORM));
            l.a = Add(e, DXGI_FORMAT_R8_UNORM);
            l.b = Add(e, DXGI_FORMAT_R8_UNORM);
            auto h = e.half(), q = h.half();
            l.flow = Add(q, fp);
            l.mask = Add(q, fp);
            // LSFG 2 uses UNORM saturation as the activation between convolutions.
            const bool fast = c.model == FG2Fast;
            l.half = Group(first || fast ? 2 : 3, h, first ? fp : rgba);
            if (!first) l.tmp = Group(fast ? 2 : 3, h);
            l.x = Group(first ? 2 : fast ? 3 : 6, q, first ? fp : rgba);
            l.y = Group(first ? 2 : fast ? 3 : 6, q, first ? fp : rgba);
            e = h;
        }
    }

    void Render(float t, bool pair) override {
        const float phase = std::min(t, 1.f-t);
        const int network = phase < .29f ? 40 : phase < .42f ? 20 : 0;
        const int offset = network + (cfg.model == FG2Fast ? 9 : 0);
        auto run = [&](int id, const Ids& in, const Ids& out, int block = 8) {
            auto sampler = id == 242 || id == 181 + network || id == 162 ? clamp.Get() : black.Get();
            if (id == 163 || id == 164) {
                // Both stages internally max-pool a 2x2 region per output.
                Dispatch(id, in, out, images[in[0]].size.divided(8, 8), sampler);
            } else Run(id, in, out, block, sampler);
        };
        Bind(params);
        if (!seeded || pair) {
            if (!seeded) run(242, {previous}, frames[0], 64);
            else frames[0].swap(frames[1]);
            run(242, {source}, frames[1], 64);
            seeded = true;
        }
        int flow = empty, mask = empty;
        int top = 6;
        while (top && std::min(images[frames[0][top]].size.w, images[frames[0][top]].size.h) < 16) --top;
        for (int i = top; i >= 0; --i) {
            auto& l = levels[i];
            const auto e = images[frames[0][i]].size;
            params.Float(4, 1.f / e.w);
            params.Float(5, 1.f / e.h);
            params.v[6] = i == top;
            Bind(params);
            int a = frames[t > .5f][i], b = frames[t <= .5f][i];
            if (i < top) {
                run(first ? 171 : 200 + network, {a, b, flow}, {l.a, l.b}, 16);
                a = l.a;
                b = l.b;
            }
            run(first ? 163 : 182 + offset, {a, b, mask}, l.half);
            if (first) {
                run(164, l.half, l.x);
                run(165, l.x, l.y);
            } else {
                run(183 + offset, l.half, l.tmp);
                run(184 + offset, l.tmp, l.x);
                for (int k = 185; k <= 189; ++k)
                    run(k + offset, k % 2 ? l.x : l.y, k % 2 ? l.y : l.x);
            }
            run(first ? 166 : 190 + offset, Plan::join(l.y, {flow, mask, empty}), {l.flow, l.mask});
            flow = l.flow;
            mask = l.mask;
        }
        if (t > .5f) std::swap(now, old);
        run(first ? 162 : 181 + network, {previous, source, flow, mask}, {output}, 16);
    }
};
} // namespace lossless
