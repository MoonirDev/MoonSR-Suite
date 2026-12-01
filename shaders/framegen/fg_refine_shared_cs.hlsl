// Sub-block refinement of fg_refine_cs for the fast tier (gU0.z = 2, gU0.x = 9): same candidates, costs, HUD weights and
// output, but one thread group per parent block. The 16 cells of a 16x16 block share the nine parent vectors, so each
// vector is sampled once over the 18x18 px their 6x6 windows cover, as 81 sums of 2x2 px, and a window is nine of those
// sums. Equal vectors are sampled once.
// SUBPEL 1: the sub-pixel steps of fg_refine_cs. SUBPEL 2: each step is one Lucas-Kanade step with the gradients of the
// source (two window evaluations instead of five), kept only if it lowers the cost.
//   Constants and resources as in fg_refine_cs. Dispatched once per parent block and direction.
#include "framegen/fg_common.hlsli"

#ifndef SUBPEL
#define SUBPEL 2
#endif

Texture2D<float> gLumPrev : register(t0);
Texture2D<float> gLumCurr : register(t1);
Texture2DArray<float4> gField : register(t2);
Texture2D<float> gHud : register(t3);
SamplerState gLinear : register(s0);
RWTexture2DArray<float4> gOut : register(u0);

#define NT 144 // 16 cells x 9 quads of 2x2 px
#define SRCW 20 // source window: the block, the 1 px the cell windows reach beyond it and 1 px for the gradients

// Little groupshared memory = more groups in flight (26 KB was slower than fg_refine_cs on an RTX A400; this is 11 KB).
groupshared uint sSrc[SRCW * SRCW]; // luma, weight (two halves; the luma pyramid is R16F)
groupshared float2 sV[9];           // distinct candidates, the parent first
groupshared uint sCount;            // how many
groupshared uint sWeighted;         // bit per cell: the weighted sums are used
groupshared float2 sCellInfo[16];   // weight sum, source std dev
groupshared uint3 sBuf[81 * 9];     // scratch of every phase
groupshared float sCost[144];       // per candidate and cell: mean squared difference
groupshared float3 sBest[16];       // vector, mean squared difference
groupshared float2 sNew[16];

float Lum(int e) { return f16tof32(sSrc[e]); }

float4 RefQuad(uint dir, float2 p) // 2x2 px, p = centre of the first
{
    const float2 inv = 1.0 / float2(gSrcSize);
    const float2 a = p * inv, b = (p + 1.0) * inv;
    float4 r;
    [branch] if (dir == 0) {
        r.x = gLumCurr.SampleLevel(gLinear, a, 0);
        r.y = gLumCurr.SampleLevel(gLinear, float2(b.x, a.y), 0);
        r.z = gLumCurr.SampleLevel(gLinear, float2(a.x, b.y), 0);
        r.w = gLumCurr.SampleLevel(gLinear, b, 0);
    } else {
        r.x = gLumPrev.SampleLevel(gLinear, a, 0);
        r.y = gLumPrev.SampleLevel(gLinear, float2(b.x, a.y), 0);
        r.z = gLumPrev.SampleLevel(gLinear, float2(a.x, b.y), 0);
        r.w = gLumPrev.SampleLevel(gLinear, b, 0);
    }
    return r;
}

float4 SrcQuad(int2 q)
{
    const int e = (q.y + 1) * SRCW + q.x + 1;
    return f16tof32(uint4(sSrc[e], sSrc[e + 1], sSrc[e + SRCW], sSrc[e + SRCW + 1]));
}

// Weights of a quad: source weight x reference weight.
float4 Weights(int2 q, float2 p)
{
    const float2 inv = 1.0 / float2(gSrcSize);
    const float2 a = p * inv, b = (p + 1.0) * inv;
    const int e = (q.y + 1) * SRCW + q.x + 1;
    const float4 h = float4(gHud.SampleLevel(gLinear, a, 0), gHud.SampleLevel(gLinear, float2(b.x, a.y), 0),
                            gHud.SampleLevel(gLinear, float2(a.x, b.y), 0), gHud.SampleLevel(gLinear, b, 0));
    return f16tof32(uint4(sSrc[e], sSrc[e + 1], sSrc[e + SRCW], sSrc[e + SRCW + 1]) >> 16) * (1.0 - h);
}

// Weighted zero-mean SSD per unit weight from (w, w d, w d^2).
float Ssd(float3 s, float wsum)
{
    if (s.x < 0.25 * wsum) return 1e8;
    return max(s.z - s.y * s.y / s.x, 0.0) / s.x;
}

int2 CellPx(uint cell) { return int2(cell & 3, cell >> 2) * kCell; }

// One of the nine quads of a cell's window, with the sums the cell uses.
float3 CellQuad(uint dir, int2 o, uint cell, uint quad, float2 v)
{
    const int2 q = CellPx(cell) + 2 * int2(quad % 3, quad / 3);
    const float2 p = float2(o + q) + 0.5 + v;
    const float4 d = SrcQuad(q) - RefQuad(dir, p);
    float4 w = 1.0;
    [branch] if ((sWeighted >> cell) & 1) w = Weights(q, p);
    return float3(dot(w, 1.0), dot(w, d), dot(w, d * d));
}

[numthreads(NT, 1, 1)]
void main(uint3 gid : SV_GroupID, uint id : SV_GroupIndex)
{
    const uint dir = gid.z;
    const int2 block = int2(gid.xy), o = block * 16 - 1;
    const float2 inv = 1.0 / float2(gSrcSize);
    uint i, k;

    // Source window (Gather at a pixel corner = exactly those four pixels), candidates, masks.
    [branch] if (id < 100) {
        const int2 q = 2 * int2(id % 10, id / 10);
        const float2 uv = float2(o + q) * inv;
        float4 g;
        [branch] if (dir == 0) g = gLumPrev.Gather(gLinear, uv);
        else g = gLumCurr.Gather(gLinear, uv);
        uint4 s = f32tof16(g.wzxy);
        [branch] if (gU1.x != 0) {
            const float2 a = (float2(o + q) - 0.5) * inv, b = (float2(o + q) + 0.5) * inv;
            const float4 hud = float4(gHud.SampleLevel(gLinear, a, 0), gHud.SampleLevel(gLinear, float2(b.x, a.y), 0),
                                      gHud.SampleLevel(gLinear, float2(a.x, b.y), 0), gHud.SampleLevel(gLinear, b, 0));
            s |= f32tof16(1.0 - hud) << 16;
        }
        const int e = q.y * SRCW + q.x;
        sSrc[e] = s.x;
        sSrc[e + 1] = s.y;
        sSrc[e + SRCW] = s.z;
        sSrc[e + SRCW + 1] = s.w;
    }
    [branch] if (id < 9) {
        // Order of fg_refine_cs: parent, then the neighbours row by row. Thread k stores candidate k if no earlier one is
        // equal (an equal one could never win); its place is the number of distinct earlier ones.
        float2 v[9] = {(float2)0, (float2)0, (float2)0, (float2)0, (float2)0, (float2)0, (float2)0, (float2)0, (float2)0};
        uint n = 0;
        [loop] for (k = 0; k <= id; ++k) {
            const int j = k == 0 ? 4 : int(k <= 4 ? k - 1 : k);
            const float2 c = gField.Load(int4(ClampI(block + Unflatten(j, 3) - 1, gFieldSize), dir, 0)).xy * 2.0;
            bool dup = false;
            [unroll] for (uint m = 0; m < 8; ++m) dup = dup || (m < n && all(v[m] == c));
            if (k == id && !dup) sV[n] = c;
            if (!dup) v[n++] = c;
        }
        if (id == 8) sCount = n;
    }
    if (id == 0) sWeighted = 0;
    GroupMemoryBarrierWithGroupSync();

    // Per cell: source statistics and whether its sums are weighted (see fg_refine_cs).
    [branch] if (id < 16) {
        const int2 c = CellPx(id);
        float m = 0.0, m2 = 0.0, w = 0.0;
        [loop] for (i = 0; i < 36; ++i) {
            const int2 q = c + Unflatten(int(i), 6);
            const uint r = sSrc[(q.y + 1) * SRCW + q.x + 1];
            const float s = f16tof32(r);
            m += s;
            m2 += s * s;
            w += gU1.x != 0 ? f16tof32(r >> 16) : 1.0;
        }
        bool weighted = gU1.x != 0;
        if (gU1.y != 0 && weighted && w > 36.0 - 0.01) {
            // Skip of fg_refine_cs: source window without mask and nothing at the corners of the displaced window.
            const float2 c0 = (float2(o + c) + sV[0]) * inv, c1 = (float2(o + c + 6) + sV[0]) * inv;
            weighted = gHud.SampleLevel(gLinear, c0, 0) + gHud.SampleLevel(gLinear, float2(c1.x, c0.y), 0) +
                       gHud.SampleLevel(gLinear, float2(c0.x, c1.y), 0) + gHud.SampleLevel(gLinear, c1, 0) > 0.0;
        }
        if (w < 9.0) {
            w = 36.0;
            weighted = false;
        }
        sCellInfo[id] = float2(w, sqrt(max(m2 / 36.0 - (m / 36.0) * (m / 36.0), 0.0)));
        if (weighted) InterlockedOr(sWeighted, 1u << id);
    }
    GroupMemoryBarrierWithGroupSync();

    const uint slabs = sCount * 81;
    const bool weigh = sWeighted != 0;
    [loop] for (i = id; i < slabs; i += NT) {
        k = i / 81;
        const uint t = i - k * 81;
        const int2 q = 2 * int2(t % 9, t / 9);
        const float2 p = float2(o + q) + 0.5 + sV[k];
        const float4 d = SrcQuad(q) - RefQuad(dir, p);
        const float2 u = float2(dot(d, 1.0), dot(d, d));
        uint3 r = uint3(asuint(u), 0);
        [branch] if (weigh) { // both sums, as halves (scaled into their range)
            const float4 w = Weights(q, p);
            const float2 x = float2(dot(w, d), dot(w, d * d));
            r = uint3(f32tof16(u.x / 16) | f32tof16(u.y / 256) << 16, f32tof16(x.x / 16) | f32tof16(x.y / 256) << 16, asuint(dot(w, 1.0)));
        }
        sBuf[i] = r;
    }
    GroupMemoryBarrierWithGroupSync();

    k = id / 16;
    [branch] if (k < sCount) {
        const uint cell = id & 15;
        const uint b = k * 81 + (cell >> 2) * 18 + (cell & 3) * 2;
        float3 s = 0.0;
        const bool mine = ((sWeighted >> cell) & 1) != 0;
        [unroll] for (i = 0; i < 9; ++i) {
            const uint3 r = sBuf[b + (i / 3) * 9 + i % 3];
            const uint h = mine ? r.y : r.x;
            s += sWeighted == 0 ? float3(4.0, asfloat(r.xy)) : float3(mine ? asfloat(r.z) : 4.0, f16tof32(h) * 16, f16tof32(h >> 16) * 256);
        }
        sCost[id] = Ssd(s, sCellInfo[cell].x);
    }
    GroupMemoryBarrierWithGroupSync();

    [branch] if (id < 16) {
        float bestCost = 1e30;
        float3 best = 0.0;
        [loop] for (k = 0; k < sCount; ++k) {
            const float ssd = sCost[k * 16 + id];
            const float c = sqrt(ssd) + gP0.x * dot(abs(sV[k] - sV[0]), 1.0);
            if (c < bestCost) {
                bestCost = c;
                best = float3(sV[k], ssd);
            }
        }
        sBest[id] = best;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint cell = id & 15, quad = id >> 4;
#if SUBPEL == 1
    float h = 0.5;
#endif
    [loop] for (uint step = 0; step < gU0.y; ++step) {
#if SUBPEL == 2
        {
            const int2 q = CellPx(cell) + 2 * int2(quad % 3, quad / 3);
            const float2 p = float2(o + q) + 0.5 + sBest[cell].xy;
            const float4 d = SrcQuad(q) - RefQuad(dir, p);
            const int e = (q.y + 1) * SRCW + q.x + 1;
            const float4 gx = 0.5 * (float4(Lum(e + 1), Lum(e + 2), Lum(e + SRCW + 1), Lum(e + SRCW + 2)) -
                                     float4(Lum(e - 1), Lum(e), Lum(e + SRCW - 1), Lum(e + SRCW)));
            const float4 gy = 0.5 * (float4(Lum(e + SRCW), Lum(e + SRCW + 1), Lum(e + 2 * SRCW), Lum(e + 2 * SRCW + 1)) -
                                     float4(Lum(e - SRCW), Lum(e - SRCW + 1), Lum(e), Lum(e + 1)));
            float4 w = 1.0;
            [branch] if ((sWeighted >> cell) & 1) w = Weights(q, p);
            const float4 wx = w * gx, wy = w * gy;
            sBuf[id] = asuint(float3(dot(wx, gx), dot(wx, gy), dot(wy, gy)));
            sBuf[144 + id] = asuint(float3(dot(wx, 1.0), dot(wy, 1.0), dot(w, 1.0)));
            sBuf[288 + id] = asuint(float3(dot(wx, d), dot(wy, d), dot(w, d)));
        }
        GroupMemoryBarrierWithGroupSync();
        [branch] if (id < 16) {
            float3 a = 0.0, b = 0.0, c = 0.0;
            [unroll] for (i = 0; i < 9; ++i) {
                a += asfloat(sBuf[i * 16 + id]);
                b += asfloat(sBuf[144 + i * 16 + id]);
                c += asfloat(sBuf[288 + i * 16 + id]);
            }
            b.xy /= max(b.z, 1e-3);
            // Zero-mean normal equations (the weight sum cancels); the diagonal term keeps flat windows still.
            a += float3(2.56, 0.0, 2.56) - b.z * float3(b.x * b.x, b.x * b.y, b.y * b.y);
            c.xy -= b.xy * c.z;
            const float det = max(a.x * a.z - a.y * a.y, 1e-4);
            sNew[id] = sBest[id].xy + clamp(float2(a.z * c.x - a.y * c.y, a.x * c.y - a.y * c.x) / det, -1.0, 1.0);
        }
#else
        [loop] for (i = id; i < 576; i += NT) {
            const uint n = i / NT;
            const float s = (n & 1) ? h : -h;
            sBuf[i] = asuint(CellQuad(dir, o, cell, quad, sBest[cell].xy + (n < 2 ? float2(s, 0) : float2(0, s))));
        }
        GroupMemoryBarrierWithGroupSync();
        [branch] if (id < 16) {
            float4 r;
            [unroll] for (uint n = 0; n < 4; ++n) {
                float3 s = 0.0;
                [unroll] for (i = 0; i < 9; ++i) s += asfloat(sBuf[n * NT + i * 16 + id]);
                r[n] = sqrt(Ssd(s, sCellInfo[id].x));
            }
            const float r0 = sqrt(sBest[id].z);
            sNew[id] = sBest[id].xy + h * float2(SubPixel(r0, r.x, r.y), SubPixel(r0, r.z, r.w));
        }
        h *= 0.5;
#endif
        GroupMemoryBarrierWithGroupSync();
        sBuf[id] = asuint(CellQuad(dir, o, cell, quad, sNew[cell]));
        GroupMemoryBarrierWithGroupSync();
        [branch] if (id < 16) {
            float3 s = 0.0;
            [unroll] for (i = 0; i < 9; ++i) s += asfloat(sBuf[i * 16 + id]);
            const float c = Ssd(s, sCellInfo[id].x);
            if (c <= sBest[id].z) sBest[id] = float3(sNew[id], c);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    [branch] if (id < 16) {
        const int2 c = block * 4 + int2(id & 3, id >> 2);
        if (all(c < gDstSize)) gOut[uint3(c, dir)] = float4(sBest[id].xy, sqrt(sBest[id].z), sCellInfo[id].y);
    }
}
