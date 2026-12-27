// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "compute.h"
#pragma warning(push)
#pragma warning(disable:4324) // NIS aligns the constants to a 256-byte boundary.
#include "third_party/NIS_Config.h"
#pragma warning(pop)

namespace lossless {
struct Scale final : Compute {
    Constants dims{}, filter{};
    int intermediate = empty, residual = empty;
    Ids layers[7];
    struct Anime { int first, count, channels, taps; };
    static constexpr Anime anime[] = {{113,3,1,1}, {101,3,2,1}, {105,7,1,7}, {125,7,2,7}, {117,7,3,5}};

    Scale(ID3D11Device* d, Config c) : Compute(d, c) {
        dims.v[0] = dims.v[2] = size.w;
        dims.v[1] = dims.v[3] = size.h;
        dims.v[8] = dest.w;
        dims.v[9] = dest.h;
        const Extent twice{size.w * 2, size.h * 2};
        if (c.model == LS1 || c.model == LS1Fast) {
            residual = Add(twice, DXGI_FORMAT_R16_FLOAT);
            if (c.model == LS1) { Add(size, fp); Add(size, fp); }
            // The luma pass omits the outer convolution border.
            const float zero[4]{};
            ctx->ClearUnorderedAccessViewFloat(images[residual].uav.Get(), zero);
        } else if (c.model >= AnimeS && c.model <= AnimeUL) {
            auto a = anime[c.model - AnimeS];
            for (int i = 0; i < a.count; ++i) layers[i] = Group(a.channels, size, fp);
            intermediate = Add(twice);
        } else if (c.model == Fsr || c.model == FsrFast) {
            float x = 1.f / size.w, y = 1.f / size.h;
            float sx = float(size.w) / dest.w, sy = float(size.h) / dest.h;
            const float easu[] = {sx, sy, .5f*sx-.5f, .5f*sy-.5f, x, y, x, -y,
                                  -x, 2*y, x, 2*y, 0, 4*y, 0, 0};
            memcpy(filter.v, easu, sizeof(easu));
            intermediate = Add(dest);
        } else if (c.model == Sharp) {
            int factor = std::max(1, std::min(dest.w / size.w, dest.h / size.h));
            intermediate = Add({size.w * factor, size.h * factor});
        } else if (c.model == Bicubic) {
            intermediate = Add(dest);
        } else if (c.model == Nis) {
            NISConfig params{};
            if (!NVScalerUpdateConfig(params, .5f, 0, 0, size.w, size.h, size.w, size.h,
                                      0, 0, dest.w, dest.h, dest.w, dest.h)) throw E_INVALIDARG;
            memcpy(filter.v, &params, sizeof(filter.v));
            for (auto table : {coef_scale, coef_usm}) {
                int slot = Add({2, 64}, DXGI_FORMAT_R32G32B32A32_FLOAT);
                ComPtr<ID3D11Resource> texture;
                images[slot].srv->GetResource(&texture);
                ctx->UpdateSubresource(texture.Get(), 0, nullptr, table, sizeof(float)*8, 0);
            }
        }
    }

    void Render(float, bool) override {
        auto linear = clamp.Get();
        Bind(dims);
        switch (cfg.model) {
        case LS1:
            Run(153, {source}, {1}, 16);
            Run(154, {1}, {2}, 16);
            Run(155, {2}, {residual}, 32);
            Run(146, {residual, source}, {output}, 16, linear);
            break;
        case LS1Fast:
            Run(143, {source}, {residual}, 32);
            Run(146, {residual, source}, {output}, 16, linear);
            break;
        case Fsr: case FsrFast: {
            Bind(filter);
            Run(cfg.model == Fsr ? 137 : 139, {source}, {intermediate}, 16, linear);
            Constants rcas{};
            rcas.Float(0, .5f);
            const Constants origin{};
            Bind(rcas, &origin);
            Run(247, {intermediate}, {output}, 16, linear);
            break;
        }
        case Nis: {
            Bind(filter);
            const int inputs[] = {source, 0, 1}, outputs[] = {output};
            Dispatch(243, inputs, outputs, dest.divided(32, 24), linear);
            break;
        }
        case Bicubic: {
            Constants cas{};
            cas.Float(4, -.15f);
            Bind(cas, &dims);
            Run(133, {source}, {intermediate}, 8, linear);
            Run(134, {intermediate}, {output}, 16, linear);
            break;
        }
        case Sgsr: Run(250, {source}, {output}, 8, linear); break;
        case Sharp: {
            auto mid = images[intermediate].size;
            auto first = dims, last = dims;
            first.v[8] = last.v[0] = last.v[2] = mid.w;
            first.v[9] = last.v[1] = last.v[3] = mid.h;
            Bind(first);
            Run(249, {source}, {intermediate}, 8, point.Get());
            Bind(last);
            Run(249, {intermediate}, {output}, 8, linear);
            break;
        }
        case Xbr: Run(253, {source}, {output}, 8, point.Get()); break;
        case Nearest: Run(249, {source}, {output}, 8, point.Get()); break;
        default: {
            auto a = anime[cfg.model - AnimeS];
            Ids in{source};
            for (int i = 0; i < a.count; ++i) {
                Run(a.first + i, in, layers[i]);
                in = layers[i];
            }
            in.clear();
            for (int i = a.count - a.taps; i < a.count; ++i)
                in.insert(in.end(), layers[i].begin(), layers[i].end());
            in.push_back(source);
            Run(a.first + a.count, in, {intermediate}, 16, linear);
            Run(135, {intermediate}, {output}, 16, linear);
            break;
        }
        }
    }
};
} // namespace lossless
