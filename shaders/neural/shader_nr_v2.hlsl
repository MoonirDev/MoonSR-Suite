// Keep the v1 entry points and constants unchanged. The shared helpers all
// sample relative to the capture crop, including when the first pass is inset.
#include "shader_nr.hlsl"
#include "shader_nr_surface.hlsli"
#include "shader_nr_texture.hlsli"
#include "shader_nr_radiance.hlsli"
#include "shader_nr_gloss.hlsli"
#include "shader_nr_visibility.hlsli"
#include "shader_nr_facet.hlsli"
#include "shader_nr_sheen.hlsli"
#include "shader_nr_detail.hlsli"
#include "shader_nr_transfer.hlsli"

cbuffer SurfaceParams : register(b1) {
    float2 GuideScale, InverseFrame;
    uint HasHistory, HasMotion, HasDepth, CutIndex;
};

// During analysis t3 is the previous estimate. During inference it is the
// new estimate, held constant across all enhancement passes.
Texture2D<float4> Surface : register(t3);
Texture2DArray<float4> Motion : register(t4);
Texture2D<float4> RelativeDepth : register(t5);
Buffer<uint> Stats : register(t6);
// In the optional native texture resolve t7 holds the original light grid.
Texture2D<float4> Surround : register(t7);
Texture2D<float4> Projected : register(t8);
Texture2D<float4> Irradiance : register(t9);
Texture2D<float4> Radiance : register(t10);
Texture2D<float2> PriorTone : register(t11);
Texture2D<float4> Ambient : register(t12);
Texture2D<float4> GlossProfile : register(t13);
Texture2D<float4> Incident : register(t14);
Texture2D<float4> Occlusion : register(t15);
Texture2D<float4> Sheen : register(t16);
Texture2D<float4> Transfer : register(t17);
Texture2D<float4> Exchange : register(t18);
Texture2D<float4> Modulation : register(t19);

float3 DisplayColor(float2 p) {
    float3 rgb = SampleColor(p);
    if (Hdr) rgb = sqrt(saturate(rgb / (1 + max(rgb, 0))));
    return saturate(rgb);
}

float4 Ring(float2 p, float radius, out float3 mean) {
    float3 l = DisplayColor(p - float2(radius, 0));
    float3 r = DisplayColor(p + float2(radius, 0));
    float3 u = DisplayColor(p - float2(0, radius));
    float3 d = DisplayColor(p + float2(0, radius));
    mean = (l + r + u + d) * .25;
    return float4(dot(l, LumaWeights), dot(r, LumaWeights), dot(u, LumaWeights), dot(d, LumaWeights));
}

// Opposing samples distinguish a bright lobe from a single material edge.
// Pool the angles so the network can recognize a streak at any orientation.
void GlossRing(float2 p, float radius, float3 center, out float4 moment, out float4 shape, out float2 slope, out float extent,
               out float4 drop, out float4 taper) {
    drop = taper = 0;
    extent = 0;
    slope = 0;
    float mean = 0, variation = 0, low = 1, high = -1;
    float ridge = 1, trough = -1, across = 0, hue = 0;
    [unroll] for (int i = 0; i < 4; ++i) {
        float2 d = float2(cos(.7853981634 * i), sin(.7853981634 * i)) * radius;
        float3 a = DisplayColor(p + d) - center;
        float3 b = DisplayColor(p - d) - center;
        float x = dot(a, LumaWeights), y = dot(b, LumaWeights);
        drop[i] = -.5*(x+y);
        taper[i] = -max(x,y);
        slope += .25 * (x - y) * (d / radius);
        // A silhouette has contrast on one side but almost none on
        // the other. Clip the per-axis evidence so single hard edges
        // cannot masquerade as a receiver for directional light.
        extent += .25 * min(.036, min(abs(x), abs(y)));
        mean += x + y;
        variation += abs(x) + abs(y);
        low = min(low, min(x, y));
        high = max(high, max(x, y));
        ridge = min(ridge, max(x, y));
        trough = max(trough, min(x, y));
        across += abs(x - y);
        hue += dot(abs(a - x) + abs(b - y), 1);
    }
    moment = float4(.125 * mean, .125 * variation, low, high);
    shape = float4(ridge, trough, .25 * across, .125 * hue);
}

float4 MeasureGloss(float2 p, float3 rgb, float y, out float4 sheen) {
    float step = clamp(min(Extent.x, Extent.y) / 180, 1.5, 10);
    float4 a,b,c,d,e,f;
    float2 inner, middle, outer;
    float narrow, medium, broad;
    float4 nearDrop,midDrop,farDrop,wideDrop,nearTaper,midTaper,farTaper,wideTaper;
    GlossRing(p, step, rgb, a,b, inner, narrow, nearDrop, nearTaper);
    GlossRing(p, 2.2 * step, rgb, c,d, middle, medium, midDrop, midTaper);
    GlossRing(p, 4.6 * step, rgb, e,f, outer, broad, farDrop, farTaper);
    float low = min(rgb.r,min(rgb.g,rgb.b));
    float high = max(rgb.r,max(rgb.g,rgb.b));
    float3 power = float3(dot(inner,inner), dot(middle,middle), dot(outer,outer));
    float3 aligned = float3(dot(inner,middle), dot(middle,outer), dot(inner,outer))
                   * rsqrt(.0004 + power.xyx + power.yzz);
    float3 pred = PredictGloss(float4(y, high-low, low, high),a,b,c,d,e,f,
                 float4(sqrt(power),aligned.x), float4(aligned.yz,length(inner-middle),length(middle-outer)));
    float activity = smoothstep(.004, .024, a.y + .45 * c.y);
    float boundary = 1 - smoothstep(.07, .205, a.y);
    // Require a ridge wider than the texture band. A glint on a polished
    // surface can be elongated but still tapers on both sides of an axis.
    float peak = max(-d.x, -f.x);
    float lobe = smoothstep(.009, .061, peak) * (1 - smoothstep(.014, .096, d.y));
    float balance = 1 - smoothstep(.041, .183, b.z);
    // Compact highlights roll off across both axes. A bright decal usually
    // has a flat interior and the same steep jump at every larger radius.
    float peak2D = smoothstep(.058, .172, -e.x) * (1 - smoothstep(.002, .079, e.w));
    float curve = smoothstep(.030, .147, a.x - e.x) * smoothstep(.010, .070, -c.x);
    float core = peak2D * curve * smoothstep(.22, .52, y) * (1 - smoothstep(.059, .143, a.y));
    core *= smoothstep(.18, .62, pred.y) * (1 - smoothstep(.048, .138, b.z));
// A rough specular lobe can be wider than the three rings used by
    // the gloss predictor. Measure one further annulus and require an
    // actual convex center with opposite sides falling away. Keep a smooth
    // painted surface, a step and a thin bright line out of the estimate.
    float4 g,h;
    float2 wideSlope;
    float wideExtent;
    GlossRing(p,9.2 * step,rgb,g,h,wideSlope, wideExtent, wideDrop, wideTaper);
    // Use the original, unenhanced light profile across all passes.
    // A pigmented surface can have a narrow, nearly neutral reflection.
    // Predict its missing radiance separately from the broad diffuse tone.
    float2 luster = PredictSheen(a,b,c,d,e,f, float4(y,high-low,sqrt(power.xy)),
                                float4(narrow,medium,broad,sqrt(power.z)),float4(g.xy,h.x,h.w));
    // For each direction, require two declining shoulders on the same
    // axis. The peak itself can be a short plateau after tone mapping.
    float4 rise = smoothstep(.013,.064,midDrop - nearDrop*.65);
    float4 returnLight = smoothstep(.038,.113,max(farTaper,midTaper));
    float4 curveArc = rise * returnLight * (1-smoothstep(.62,1.01,nearDrop/max(midDrop,.019)));
    float4 shapeArc = curveArc * smoothstep(.013,.086,max(midDrop,farDrop));
    // A bright, flat patch between two dark seams can match the outer
    // shoulders of a glint. Check the inner slope on the same axis and
    // suppress shapes that still get much steeper at the outer radius.
    float4 crestRadius = smoothstep(.002,.025,nearDrop) * smoothstep(.002,.052,midTaper);
    float4 beyond = max(0,farDrop - 1.42*midDrop);
    float4 finiteLobe = 1 - smoothstep(.025,.113,beyond);
    shapeArc *= crestRadius * finiteLobe;
    float ridgeSupport = max(max(shapeArc.x,shapeArc.y),max(shapeArc.z,shapeArc.w));
    float achromatic = 1 - smoothstep(.011,.037,.41*b.w+.59*d.w);
    float tintContinuity = 1 - smoothstep(.023,.12,f.w);
    float bandReturn = smoothstep(.022,.052,c.y) * (1-smoothstep(.093,.182,a.y));
    float sizeFit = smoothstep(.001,.010,a.y) * (1-smoothstep(.077,.177,b.z));
    // Verify the same chromatic response on both sides. The narrow
    // reflection is largely additive even across a colored material.
    float innerTint = 1-smoothstep(.008,.022,b.w);
    float midTint = 1-smoothstep(.012,.032,d.w);
    float pigmentFit = achromatic * (.09+.91*innerTint*midTint) * (.37+.63*tintContinuity);
    // A coherent specular ridge falls away slowly along its tangent.
    // Penalize simultaneous high-frequency variation in every direction.
    float4 along = abs(nearDrop) + max(0,nearDrop-nearTaper);
    float quietAlong = min(min(along.x,along.y),min(along.z,along.w));
    pigmentFit *= 1-smoothstep(.008,.033,quietAlong);
    float convincing = smoothstep(.17,.84,luster.y);
    float visible = ridgeSupport * bandReturn * sizeFit * pigmentFit *
                    smoothstep(.32,.45,y) * (1-smoothstep(.72,.92,y)) * (.72+.28*convincing);
    float falloff = max(max(midDrop.x,midDrop.y),max(midDrop.z,midDrop.w));
    float extra = max(.74*falloff,.90*peak);
    float excess = min(.228,lerp(extra,luster.x,.35*convincing)) * visible;
    // Weight the color and luminance by confidence before bilinear interpolation.
    sheen = float4(y,rgb.r-y,1,rgb.b-y) * excess;
    float dome = smoothstep(.011,.046,-e.x) * smoothstep(.038,.146,-g.x);
    float center = smoothstep(.0012,.012,-c.x) * smoothstep(.004,.039,c.x-e.x);
    float surround = smoothstep(.006,.061,-h.x) * (1 - smoothstep(.004,.055,h.y));
    float smoothLobe = (1 - smoothstep(.010,.039,a.y)) * (1 - smoothstep(.028,.104,c.y));
    float spread = smoothstep(.003,.054,e.x-g.x);
    float specSupport = dome * center * surround * smoothLobe * spread;
    specSupport *= (1 - smoothstep(.065,.169,high-low)) * smoothstep(.168,.38,y);
    specSupport *= 1 - smoothstep(.073,.228,h.w);
    // Polish produces a compact crest. Look for a smooth slope into
    // that crest, an expanding aperture and a darker surround across
    // several opposing directions. Preserve a bright diffuse plane.
    float compact = smoothstep(.023,.094,-c.x) * smoothstep(.080,.223,-e.x)
                  * smoothstep(.017,.087,-f.x) * smoothstep(.036,.156,a.x-e.x)
                  * (1 - smoothstep(.019,.155,f.y)) * (1 - smoothstep(.065,.193,a.y));
    compact *= smoothstep(.21,.44,y) * (1 - smoothstep(.105,.24,high-low));
    float darkBase = 1 - smoothstep(.217,.398,y + g.x);
    float clear = 1 - smoothstep(.045,.146,b.z);
    float shaped = smoothstep(.007,.042,c.x-g.x) * (1 - smoothstep(.028,.095,g.w));
    // Smooth confidence across the top of a moving highlight.
    float profile = max(compact * clear,specSupport) * darkBase * (.39 + .61*shaped);
    profile = smoothstep(.025,.79,profile);
    // Near the crest of a smooth highlight the mean falloff is
    // approximately quadratic in radius. A flat decal can have very
    // similar support on the outer rings but a discontinuous onset.
    float curvatureRatio = -a.x / max(.012,-c.x);
    float quadratic = smoothstep(.064,.181,curvatureRatio)
                    * (1 - smoothstep(.38,.81,curvatureRatio));
    float slopeRatio = a.y / max(.012,c.y);
    float gradual = smoothstep(.15,.36,slopeRatio) * (1 - smoothstep(.86,1.48,slopeRatio));
    float finish = smoothstep(.025,.079,h.w) * smoothstep(.009,.033,f.w);
    float continuous = quadratic * gradual * finish;
    core = max(core,profile * continuous);
    // Only take a negative correction if the independently estimated
    // falloff agrees and a consistent slope leads back to a bright center.
    float shoulder = smoothstep(.006, .038, pred.z) * smoothstep(.009, .043, aligned.x);
    float correction = max(pred.x, 0) + min(pred.x, 0) * shoulder;
    float support = max(lobe * balance, shoulder * (1 - smoothstep(.02, .1, b.w)));
    // Require support in the innermost ring as well. Samples from
    // a distant surface can otherwise leak across a silhouette.
    float receiver = smoothstep(.005, .017, narrow)
                   * smoothstep(.006, .018, .60*medium + .40*broad);
    return float4(correction, pred.y * activity * boundary * support, core, receiver);
}

// One low-resolution estimate of the incident light and material per frame.
// Only material estimates are accumulated. Never reproject display pixels.
float4 SurveySurface(float4 position : SV_Position, float2 uv : TEXCOORD0,
                     out float4 profile : SV_Target1, out float4 sheen : SV_Target2) : SV_Target0 {
    float2 p = uv * Extent;
    float3 rgb = DisplayColor(p), a, b, d;
    float y = dot(rgb, LumaWeights);
    profile = MeasureGloss(p, rgb, y, sheen);
    float radius = clamp(min(Extent.x, Extent.y) / 96, 1, 7);
    float4 inner = Ring(p, radius * 1.5, a);
    float4 middle = Ring(p, radius * 5, b);
    float4 outer = Ring(p, radius * 12, d);
    float3 avg = float3(dot(a, LumaWeights), dot(b, LumaWeights), dot(d, LumaWeights));
    float3 dev = float3(dot(abs(inner - avg.x), .25), dot(abs(middle - avg.y), .25),
                        dot(abs(outer - avg.z), .25));
    float4 pred = PredictSurface(float4(2 * y - 1, 4 * (rgb - y)), 3 * (inner - y),
                                 3 * (middle - y), 3 * (outer - y), 3 * float4(b - rgb, dev.x),
                                 3 * float4(dev.yz, d.r - d.g, d.b - d.g));
    // All training pairs are ordinary display-referred colors. Taper the
    // prediction in saturated highlights and at poorly resolved boundaries.
    float reliability = (1 - smoothstep(.55, .88, y)) * (1 - smoothstep(.075, .26, dev.x));
    float bounce = clamp(dot(pred.rgb, LumaWeights), -.028, .028) * reliability;
    float tint = clamp((pred.r - pred.b) * .5, -.014, .014) * reliability;
    float gloss = saturate(pred.a * 24) * reliability;
    float2 g = uv * GuideScale;
    float2 previous = uv;
    float weight = .36;
    bool cut = false;
    [branch] if (HasMotion) {
        cut = Stats[CutIndex] != 0;
        float4 flow = Motion.SampleLevel(LinearClamp, float3(g, 1), 0);
        previous += flow.xy * InverseFrame;
        weight = .62 * saturate(flow.z) * (1 - smoothstep(.12, .6, flow.w));
    }
    // Relative inverse depth is only a cue for occlusion. Reject independent
    // motion and occlusion boundaries before using any temporal evidence.
    [branch] if (HasDepth && !cut) {
        float4 z = RelativeDepth.SampleLevel(LinearClamp, g, 0);
        float2 delta = radius * 3 * GuideScale / Extent;
        float confidence = saturate(z.y) * (1 - saturate(z.z));
        float contact = 0;
        [unroll] for (int i = 0; i < 4; ++i) {
            float2 side = (i < 2 ? float2(delta.x, 0) : float2(0, delta.y)) * (i % 2 ? -1 : 1);
            float4 tap = RelativeDepth.SampleLevel(LinearClamp, g + side, 0);
            float trust = saturate(tap.y) * (1 - saturate(tap.z));
            contact = max(contact, (tap.x - z.x) * trust);
        }
        bounce -= .024 * confidence * smoothstep(.025, .23, contact);
        // Shared depth stores parallax's near-surface weight in w.
        // Reconstruct distance attenuation from signed inverse depth.
        float distant = saturate(z.y) * smoothstep(.02, .10, -z.x);
        gloss *= 1 - .45 * confidence * distant;
        weight *= (1 - saturate(z.z)) * (1 - saturate(5 * abs(contact)));
    }

    // Bright ridges bounded on both sides are a stronger specular cue than
    // isolated edges. Broaden only when the surrounding surface is smooth.
    float ridge = max(y - max(middle.x, middle.y), y - max(middle.z, middle.w));
    float peak = saturate(7 * ridge) * smoothstep(.28, .68, y);
    gloss = max(gloss, peak * (1 - smoothstep(.05, .21, dev.x)));
    // One bright outer tap must not stamp a second image of the light onto a
    // smooth wall. Require nearby variation, especially for chromatic bounce.
    float variation = dot(abs(inner - y), .25);
    float fit = smoothstep(.002, .019, variation + min(dev.y, .02) * .3);
    float4 estimate = float4(y, bounce * fit, gloss * fit, tint * fit);
    [branch] if (HasHistory && !cut && all(previous >= 0) && all(previous <= 1)) {
        float4 prior = Surface.SampleLevel(LinearClamp, previous, 0);
        float4 diff = prior - estimate;
        // Without shared flow, only reuse a nearly stationary, matching patch.
        weight *= 1 - smoothstep(.004, HasMotion ? .069 : .022, abs(diff.x));
        weight *= 1 - smoothstep(.10, .36, abs(diff.z));
        weight *= 1 - smoothstep(.005, .022, abs(diff.y));
        weight *= 1 - smoothstep(.002, .010, abs(diff.w));
        float3 limit = float3(.006, .115, .004);
        estimate.yzw += weight * clamp(diff.yzw, -limit, limit);
    }
    return estimate;
}

// A dense, low resolution estimate of the incident color and local variation.
// At 1080p each bilinear tap covers 2x2 source pixels. Subtract a common
// center before accumulating variance to retain precision on smooth skies.
float4 GatherLight(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float2 step = Extent * float2(ddx(uv.x), ddy(uv.y)) / 6;
    float2 p = uv * Extent;
    float3 sum = 0;
    float origin = dot(DisplayColor(p), LumaWeights);
    float square = 0;
    float2 slope = 0;
    [unroll] for (int y = 0; y < 6; ++y) {
        [unroll] for (int x = 0; x < 6; ++x) {
            float2 offset = float2(x, y) - 2.5;
            float3 s = DisplayColor(p + offset * step);
            float d = dot(s, LumaWeights) - origin;
            sum += s;
            square += d * d;
            slope += d * offset;
        }
    }
    float3 mean = sum / 36;
    float d = dot(mean, LumaWeights) - origin;
    // Discount the best-fit plane to distinguish a smooth sky from texture.
    // Keep a small response to a strong ramp at the coarsest sampling scale.
    // The sum of squared offsets per axis over this 6x6 footprint is 105.
    float variation = (square - .80 * dot(slope, slope) / 105) / 36 - d * d;
    return float4(mean, sqrt(max(0, variation)));
}

float4 GatherLightAndTexture(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    // Estimate three signed inverse-filter coefficients on the original
    // source. Each cell sees native pixels, independent of render scale.
    // Even footprints are centered between native pixel centers.
    int2 start = int2(position.xy)-3;
    float samples[64];
    float dc=0, squares=0;
    [unroll] for (int k=0; k<64; ++k) {
        int2 local=clamp(start+int2(k%8,k/8),0,int2(Extent)-1);
        float v=Luma(Source.Load(int3(int2(Origin)+local,0)).rgb);
        samples[k]=v;
        dc+=v;
        squares+=v*v;
    }
    float2 energy=0;
    float anisotropy=0;
    float third=0, fourth=0, flatness=0, variation=0, turning=0, correlated=0;
    float3 tensor=0;
    float plateaus=0,lattice=0;
    [unroll] for (int y=1; y<=6; ++y) {
        [unroll] for (int x=1; x<=6; ++x) {
            int i=y*8+x;
            float4 v=float4(samples[i-1],samples[i+1],samples[i-8],samples[i+8])-samples[i];
            float2 curve=v.xz+v.yw;
            float2 gradient=v.yw-v.xz;
            energy.x+=.5*dot(v,v);
            anisotropy+=dot(v.xy,v.xy)-dot(v.zw,v.zw);
            energy.y+=dot(curve,curve);
            tensor+=gradient.xxy*gradient.xyy;
            flatness+=dot(saturate(1-abs(v)*255),1);
            // Coincident slopes and flat runs are common after block
            // coding. Require evidence over the footprint, not one edge.
            float2 second=abs(curve)*255;
            plateaus+=dot(saturate(1-11*second),1);
            float twist=samples[i+9]-samples[i+8]-samples[i+1]+samples[i];
            lattice+=saturate(1-11*255*abs(twist));
            variation+=dot(abs(v),1);
            turning+=dot(abs(curve),1);
            if (x<6) {
                correlated+=gradient.y*(samples[i+9]-samples[i-7]);
                float d3=samples[i+2]-samples[i-1]-3*(samples[i+1]-samples[i]);
                third+=d3*d3;
            }
            if (y<6) {
                correlated+=gradient.x*(samples[i+9]-samples[i+7]);
                float d3=samples[i+16]-samples[i-8]-3*(samples[i+8]-samples[i]);
                third+=d3*d3;
            }
            if (x<5) {
                float d4=samples[i-1]+samples[i+3]+6*samples[i+1]-4*(samples[i]+samples[i+2]);
                fourth+=d4*d4;
            }
            if (y<5) {
                float d4=samples[i-8]+samples[i+24]+6*samples[i+8]-4*(samples[i]+samples[i+16]);
                fourth+=d4*d4;
            }
        }
    }
    // Undo the footprint sums before applying training normalization.
    energy/=72;
    float rms=sqrt(energy.x);
    float trace=tensor.x+tensor.z+.0001;
    float coherence=length(float2(tensor.x-tensor.z,2*tensor.y))/trace;
    float frequency=energy.y/(energy.x+.000005);
    float cutoff=(third/60)/(energy.y+.0000035);
    float endBand=(fourth/48)/(third/60+.000004);
    float total=max(.000001,energy.x);
    float sd=sqrt(max(0,squares/64-(dc/64)*(dc/64)));
    float4 g=PredictDetail(float4(rms,frequency,cutoff,endBand),
                 float4(coherence,abs(2*tensor.y)/trace,abs(anisotropy)/(144*(energy.x+.000001)),flatness/144),
                 float4(variation/(144*sqrt(total)),turning/(72*sqrt(energy.y+.000002)),
                        (energy.x-.5*energy.y)/total,1.2*correlated/trace),
                 float4(min(.7,sd),min(3,rms/(sd+.002)),dc/64,min(3,sqrt(energy.y)/(.003+rms))));
    float quantized=smoothstep(.12,.44,lattice/36+.56*plateaus/72);
    float broadband=smoothstep(2.18,2.96,endBand);
    float ambiguous=quantized*lerp(.48,1,broadband);
    float flats=smoothstep(.39,.76,flatness/144);
    float uncertain=max(ambiguous,flats);
    float cleanRoll=1-smoothstep(2.3,2.8,endBand);
    float repeated=cleanRoll*(1-smoothstep(.25,.54,lattice/36))*
                   smoothstep(.004,.015,rms)*(1-smoothstep(.54,.89,coherence));
    // A monochrome scan and genuine repeating weave can also contain
    // identical neighbours. Preserve supported peaks in that case.
    g.a*=1-.96*uncertain*(1-.86*repeated);
    // The predicted filter is unreliable when a change by one input
    // code is comparable to the energy of the neighbourhood itself.
    // Measure variation across the entire support before applying a
    // correction, including to a weak pixel on a stronger ridge.
    float rangeEvidence=smoothstep(.0031,.0071,sd);
    float textureEvidence=smoothstep(.0025,.0042,rms);
    g.a*=sqrt(rangeEvidence*textureEvidence);
    // Repeating ridges lose their upper harmonics first. On material
    // with more than one orientation, a second difference at an offset
    // rejects the underlying illumination slope. Leave sharp steps alone.
    float crossing=1-smoothstep(.42,.78,coherence);
    float high=smoothstep(.98,1.41,frequency)*(1-smoothstep(1.71,2.20,frequency));
    float tail=(1-smoothstep(2.26,2.70,cutoff))*(1-smoothstep(2.54,2.89,endBand));
    float peaks=smoothstep(.008,.016,rms)*(1-smoothstep(.033,.060,rms));
    float textile=peaks*crossing*high*tail*(1-smoothstep(.09,.26,flatness/144));
    float separated=smoothstep(.34,.79,g.a)*(1-smoothstep(.09,.39,uncertain));
    // A pure alternating pattern can have a similar mean frequency
    // without any missing upper band. Require both a widened spectrum
    // and evidence of a missing shoulder from the learned kernel.
    float shoulder=smoothstep(.11,.65,cutoff-frequency);
    float fitted=smoothstep(.26,.51,g.r)*(1-smoothstep(.32,.67,g.b));
    float ridge=separated*textile*max(shoulder,fitted);
    g.r=saturate(g.r+ridge*.33);
    g.b=saturate(g.b-ridge*.29);
    g.a=lerp(g.a,1,textile*(1-uncertain)*max(.23,max(shoulder,fitted)));
    return g;
}

// Reduce the original light grid, already in crop coordinates, to a broad
// estimate of incident color and lighting contrast. Use the near samples
// for lights and color, and a wider field to separate direct sunlight
// from a warm material in a dim room.
float4 GatherSurround(float4 position : SV_Position, float2 uv : TEXCOORD0,
                      out float4 ambient : SV_Target1) : SV_Target0 {
    uint w, h;
    Source.GetDimensions(w, h);
    float2 step = 2.0 / float2(w, h);
    float3 sum = 0;
    float square = 0;
    float luminous = 0;
    float2 moments = 0;
    float daylight = 0;
    float4 field = 0;
    float origin = dot(Source.SampleLevel(LinearClamp, uv, 0).rgb, LumaWeights);
    [loop] for (int y = 0; y < 8; ++y) {
        [unroll] for (int x = 0; x < 8; ++x) {
            float2 offset = (float2(x, y) - 3.5) * step;
            float3 s = Source.SampleLevel(LinearClamp, uv + offset, 0).rgb;
            float3 distant = Source.SampleLevel(LinearClamp, uv + 2.5 * offset, 0).rgb;
            // Estimate the prevailing cast and the prevalence of diffuse
            // planes. Clamp chroma per sample so a sign is not a room light.
            float4 far = Source.SampleLevel(LinearClamp, uv + .075 * (float2(x, y) - 3.5), 0);
            float yellow = smoothstep(.071, .171, min(far.r, far.g) - far.b)
                         * smoothstep(.12, .284, far.g)
                         * (1 - smoothstep(.044, .098, far.r - far.g));
            field += float4(clamp(far.rg - far.gb, -.32, .32),
                            1 - smoothstep(.009, .036, far.a), yellow);
            float wide = dot(distant, LumaWeights) - origin;
            daylight += smoothstep(.48, .72, wide + origin) * smoothstep(-.025, .067, distant.r - distant.b);
            moments += float2(wide, wide * wide);
            float ySample = dot(s, LumaWeights);
            float d = ySample - origin;
            luminous += smoothstep(.79, .931, ySample) * smoothstep(.001, .030, s.b - s.r);
            sum += s;
            square += d * d;
        }
    }
    float3 mean = sum / 64;
    ambient = field / 64;
    float d = dot(mean, LumaWeights) - origin;
    moments /= 64;
    float nearDev = sqrt(max(0, square / 64 - d * d));
    float wideDev = sqrt(max(0, moments.y - moments.x * moments.x));
    // Cool lamps alone can raise the variance in a dim room. Test for
    // other bright surfaces before interpreting it as direct illumination.
    float exposure = lerp(.59, 1.12, smoothstep(.001, .045, daylight / 64));
    return float4(mean.r - mean.g, origin + lerp(d, moments.x, .18), luminous / 64,
                  lerp(nearDev, wideDev, .75) * exposure);
}

// The depth guide stores signed inverse depth relative to the fitted motion
// plane, confidence, independent-motion evidence and near-surface weight.
float DepthTrust(float4 z) {
    return saturate(z.y) * (1 - saturate(z.z));
}

// Wide emitters contribute directional light even beyond the short depth
// trace. Use the original coarse light map with a fixed sample pattern.
// The directional component vanishes in uniform illumination.
float3 IncidentDirection(float2 uv, float2 grid) {
    float2 moment = 0;
    float3 angularArea = 0;
    float lowFlux = 1;
    float power = 0;
    [loop] for (int j = 0; j < 9; ++j) {
        [unroll] for (int i = 0; i < 16; ++i) {
            float2 q = (float2(i, j) + .5) / float2(16, 9);
            float4 s = Residual.SampleLevel(LinearClamp, q, 0);
            float2 d = (q - uv) * grid / grid.y;
            float r2 = dot(d, d);
            float intensity = .66 * s.z + .12 * smoothstep(.54, .83, s.y);
            lowFlux = min(lowFlux,intensity);
            float flux = intensity * rcp(1 + 8 * r2);
            angularArea += float3(d * rsqrt(.007+r2),1) * rcp(1 + 8 * r2);
            power += flux;
            moment += d * rsqrt(.007 + r2) * flux;
        }
    }
    // Remove the inward directional bias of a finite rectangular
    // aperture even when the receiver is near a screen edge.
    // Remove only light seen from every direction. Subtracting
    // the mean would understate a single isolated local emitter.
    moment -= angularArea.xy * lowFlux;
    return float3(moment / max(.025+power,length(moment)),power);
}

// Estimate a diffuse receiver from nearby samples with similar chromaticity.
// A large difference in brightness alone need not imply a change of material.
// Sample the original light grid once, including on the first frame of a cut.
// Estimate gradual transitions on the captured lighting grid. The sign of
// the radial slope is measured relative to the preceding, smaller ring.
void VisibilityRing(float2 uv, float2 stepUV, float y, float2 hue, bool inner,
                    inout float2 prior, out float4 stats, out float4 surface) {
    float2 sums = 0, direction = 0;
    float2 extrema = float2(1,-1);
    float agreement = 0, hueError = 0, related = 0;
    [unroll] for (int j = 0; j < 4; ++j) {
        float2 axis = float2(cos(.7853981634*j), sin(.7853981634*j));
        float3 a = Source.SampleLevel(LinearClamp,uv + axis*stepUV,0).rgb;
        float3 b = Source.SampleLevel(LinearClamp,uv - axis*stepUV,0).rgb;
        float2 l = float2(dot(a,LumaWeights),dot(b,LumaWeights));
        float2 delta = clamp((l-y)/(.10+y),-.68,.94);
        float2 ca = (a.rb - l.x)/(.08+l.x)-hue;
        float2 cb = (b.rb - l.y)/(.08+l.y)-hue;
        float2 shift = float2(dot(ca,ca),dot(cb,cb));
        hueError += dot(min(.45,sqrt(shift)),1);
        related += dot(delta,rcp(1+42*shift));
        sums += float2(delta.x+delta.y,abs(delta.x)+abs(delta.y));
        extrema.x = min(extrema.x,min(delta.x,delta.y));
        extrema.y = max(extrema.y,max(delta.x,delta.y));
        agreement += min(abs(delta.x),abs(delta.y));
        direction += .25 * axis * (delta.x - delta.y);
    }
    float slope = inner ? length(direction) : dot(direction,prior) * rsqrt(.001+dot(prior,prior));
    prior = direction;
    stats = float4(.125*sums,extrema);
    surface = float4(.25*agreement,slope,.125*hueError,.125*related);
}

float4 EstimateVisibility(float2 uv, float2 stepUV, float3 rgb, float y) {
    float2 hue = (rgb.rb - y)/(.08+y);
    float span = max(rgb.r,max(rgb.g,rgb.b))-min(rgb.r,min(rgb.g,rgb.b));
    float2 prior = 0;
    float4 a,b,c,d,e,f,g,h,i,j;
    VisibilityRing(uv,stepUV,y,hue,true,prior,a,b);
    VisibilityRing(uv,2*stepUV,y,hue,false,prior,c,d);
    VisibilityRing(uv,4*stepUV,y,hue,false,prior,e,f);
    VisibilityRing(uv,8*stepUV,y,hue,false,prior,g,h);
    VisibilityRing(uv,14*stepUV,y,hue,false,prior,i,j);
    float4 v = PredictVisibility(float4(y,span,hue),a,b,c,d,e,f,g,h,i,j);
    // The network uses nonnegative outputs for the two opposing changes.
    // Suppress responses at a hard material edge or over a uniform field.
    float support = smoothstep(.004,.069,a.y + c.y) * (1 - smoothstep(.12,.54,a.y));
    return float4(v.xy * support,v.z,y);
}

// Search the original low-frequency light field for a soft visibility
// transition along a continuous receiver. A ray ends at a reliable depth
// break, a change of pigment, or a hard edge. It cannot jump a blocker.
float4 TraceTransfer(float2 uv, float2 cell, float4 surface, float4 z) {
    float y=dot(surface.rgb,LumaWeights);
    float2 pigment=(surface.rb-y)/(.10+y);
    float sum=0, weight=0;
    float2 moment=0;
    float depth=DepthTrust(z);
    [loop] for(int j=0;j<16;++j) {
        float2 axis=float2(cos(j*.3926990817),sin(j*.3926990817));
        float v[12];
        float prior=0, steepest=0, scale=.026, energy=0, travel=0;
        float active=1, lengthInCells=0;
        float previousSlope=0, endSlope=0, endVariation=0;
        float3 directCenter=0;
        float2 color=0;
        [unroll] for(int i=0;i<12;++i) {
            float2 q=uv+axis*cell*((i+1)*1.53);
            float4 tap=Source.SampleLevel(LinearClamp,q,0);
            float l=dot(tap.rgb,LumaWeights);
            float2 dh=(tap.rb-l)/(.10+l)-pigment;
            float diff=(l-y)/(.10+y);
            float barrier=smoothstep(.029,.082,length(dh));
            barrier=max(barrier,smoothstep(.014,.045,tap.a));
            barrier=max(barrier,smoothstep(.090,.185,abs(diff-prior)));
            if ((i%3)==2 && depth>.01) {
                float4 other=RelativeDepth.SampleLevel(LinearClamp,q*GuideScale,0);
                float split=depth*DepthTrust(other)*smoothstep(.025,.135,abs(z.x-other.x));
                barrier=max(barrier,split);
            }
            active*=1-barrier;
            active*=all(q>=0)&&all(q<=1)?1:0;
            // The plateau must be measured on the same surface. A
            // ramp simply cut short by an unrelated object is not a shadow.
            float slopeNow=abs(diff-prior);
            endSlope=lerp(endSlope,.5*(slopeNow+previousSlope),active);
            previousSlope=slopeNow;
            endVariation=lerp(endVariation,tap.a,active);
            float next=lerp(prior,diff,active);
            float g=next-prior;
            color=lerp(color,dh,active);
            lengthInCells+=active;
            directCenter+=max(0,g)*float3(i+1,1,tap.a);
            travel+=abs(g);
            steepest=max(steepest,g);
            energy+=g*g;
            scale=max(scale,abs(next));
            prior=next;
            v[i]=next;
        }
        float level=(.25*v[9]+.35*v[10]+.40*v[11]);
        float ramp=smoothstep(.021,.071,level)*(1-smoothstep(.33,.61,level));
        float span=smoothstep(3,7,lengthInCells);
        float continuous=1-smoothstep(.68,.96,steepest/scale);
        float settled=1-smoothstep(.32,.77,endSlope/max(.008,steepest));
        float density=1-smoothstep(.005,.018,max(endVariation,surface.a));
        float profile=1-smoothstep(.006,.021,directCenter.z/max(.001,directCenter.y));
        float supported=ramp*span*continuous*(1-smoothstep(.011,.040,length(color)));
        supported*=settled*density*profile*smoothstep(.083,.169,steepest/scale);
        [branch] if (supported>.001) {
            float4 a=float4(v[0],v[1],v[2],v[3])/scale;
            float4 b=float4(v[4],v[5],v[6],v[7])/scale;
            float4 c=float4(v[8],v[9],v[10],v[11])/scale;
            float4 d=float4(steepest/scale,energy/(scale*scale),travel/scale,scale);
            float confidence=TransferConfidence(a,b,c,d);
            float w=supported*smoothstep(.38,.91,confidence);
            // On a broad penumbra the light level half way up the ramp
            // continues across neighboring points of the same material.
            float2 mid=uv+axis*cell*(1.53*directCenter.x/max(.001,directCenter.y));
            float2 normal=float2(-axis.y,axis.x)*cell*1.21;
            float4 p0=Source.SampleLevel(LinearClamp,mid-normal,0);
            float4 p1=Source.SampleLevel(LinearClamp,mid+normal,0);
            float2 side=float2(dot(p0.rgb,LumaWeights),dot(p1.rgb,LumaWeights));
            float halfY=y+.5*level*(.10+y);
            float deviation=max(abs(side.x-halfY),abs(side.y-halfY));
            w*=1-smoothstep(.023,.055,deviation);
            w*=1-smoothstep(.008,.021,max(p0.a,p1.a));
            sum+=w*min(.14,level*(.10+y));
            weight+=w;
            moment+=w*axis;
        }
    }
    float direction=length(moment)/max(.01,weight);
    float selection=smoothstep(.016,.32,weight)*smoothstep(.45,.88,direction);
    float valid=(1-smoothstep(.008,.030,surface.a))*selection;
    float2 orientation=moment*rsqrt(.0001+dot(moment,moment));
    return float4(sum/max(.046,weight),y,orientation*valid);
}

float4 GatherIrradiance(float4 position : SV_Position, float2 uv : TEXCOORD0,
                        out float4 history : SV_Target1, out float4 incident : SV_Target2,
                        out float4 occlusion : SV_Target3, out float4 transfer : SV_Target4,
                        out float4 exchange : SV_Target5) : SV_Target0 {
    uint w, h;
    Source.GetDimensions(w, h);
    float3 base = Source.Load(int3(int2(position.xy), 0)).rgb;
    float y = dot(base, LumaWeights);
    occlusion = EstimateVisibility(uv, 1.0 / float2(w,h), base, y);
    float4 prediction = PredictRadiance(Source, LinearClamp, uv, 1.0 / float2(w, h));
    float bounce = dot(prediction.rgb, LumaWeights);
    history = float4(y, bounce + prediction.a, prediction.rb - bounce);
    float2 hue = (base.rb - y) / (.18 + y);
    float4 z = 0;
    [branch] if (HasDepth && Stats[CutIndex] == 0)
        z = RelativeDepth.SampleLevel(LinearClamp, uv * GuideScale, 0);
    transfer=TraceTransfer(uv,1.0/float2(w,h),Source.Load(int3(int2(position.xy),0)),z);
    float sum = 0;
    float light = 0;
    float sky = 0;
    float density = 0;
    float darkFraction = 0;
    float2 colorMoments = 0;
    float concavity = 0;
    float2 normal = 0;
    float2 materialCenter = 0;
    float materialSupport = 0;
    float3 direction = IncidentDirection(uv, float2(w,h));
    float2 reflectionEvidence = 0;
    float3 receiverEvidence = 0;
    float2 spreadLight = 0;
    float4 fieldMoments = 0;
    float2 brightSide = 0;
    float3 footprintVotes = 0;
    float4 energySum=0;
    float2 exchangeDir=0;
    float skyVotes=0, roughCoverage=0;
    [loop] for (int j = -3; j <= 3; ++j) {
        [unroll] for (int i = -3; i <= 3; ++i) {
            float2 offset = float2(i, j);
            float2 q = uv + 1.65 * offset / float2(w, h);
            float4 tap = Source.SampleLevel(LinearClamp, q, 0);
            float l = dot(tap.rgb, LumaWeights);
            float2 dh = (tap.rb - l) / (.18 + l) - hue;
            float irradianceWeight = rcp(1 + .32 * dot(offset,offset));
            float weight = rcp(1 + 85 * dot(dh, dh) + 12 * (l-y) * (l-y) + .07 * dot(offset, offset));
            float commonDepth = 1;
            [branch] if (DepthTrust(z) > .02) {
                float4 d = RelativeDepth.SampleLevel(LinearClamp, q * GuideScale, 0);
                float dz = d.x - z.x;
                float confidence = DepthTrust(z) * DepthTrust(d);
                commonDepth = 1 - confidence * smoothstep(.025, .16, abs(dz));
                weight *= commonDepth;
                concavity += confidence * smoothstep(.025, .17, dz) / (1 + dot(offset, offset));
            }
            // Use the aligned texture and color on both sides of a
            // possible shadow. Hard object boundaries contribute little.
            float plane = commonDepth * (1 - smoothstep(.066,.265,length(dh))) *
                          (1 - smoothstep(.009,.034,tap.a));
            // A local bounce must have support on this receiver. Normalize
            // by the full aperture so isolated samples cannot light a seam.
            float link = commonDepth * (1 - smoothstep(.042,.187,length(dh))) *
                         (1 - .77 * smoothstep(.013,.058,tap.a));
            spreadLight += irradianceWeight * float2(l * smoothstep(.27,.83,l) * link,1);
            float relative = (l-y) / (.032+y);
            float neighbor = plane * smoothstep(.14,.49,relative);
            float quietTap = commonDepth * (1 - smoothstep(.008,.032,tap.a));
            float inRange = 1 - smoothstep(.94,1.93,relative);
            float rises = smoothstep(.18,.57,relative) * inRange;
            float connected = 1 - smoothstep(.036,.16,length(dh));
            float glow = (1 - smoothstep(.12,.28,length(dh))) * quietTap;
            footprintVotes += float3(rises * glow, rises * quietTap * connected,
                                      (1 - smoothstep(.014,.048,tap.a)) * inRange);
            receiverEvidence += float3(plane, neighbor, min(.068,tap.a));
            brightSide += neighbor * offset * rsqrt(1 + dot(offset,offset));
            float diff = clamp(l - y, -.23, .23);
            // Toward the edge of a curved surface the center of its
            // visible neighborhood shifts away from the outward normal.
            float related = rcp(1 + 63 * dot(dh, dh) + 16 * diff * diff);
            float side = smoothstep(-.17, -.025, diff) * related;
            side = lerp(side, weight, DepthTrust(z) * .45);
            normal -= side * offset * rsqrt(1 + dot(offset,offset));
            float3 farColor = Source.SampleLevel(LinearClamp, uv + 2.7 * offset / float2(w,h), 0).rgb;
            float farY = dot(farColor, LumaWeights);
            float2 farHue = (farColor.rb - farY) / (.18 + farY);
            // Exchange diffuse light between parts of a continuous receiver.
            // Use two radii. The near sample checks for an intervening edge
            // and the distant one estimates the extent of the other light.
            float jump=farY-y;
            float span=abs(jump);
            float meanY=.5*(farY+y);
            float difference=span/(.047+meanY);
            float matched=1-smoothstep(.044,.141,length(farHue-hue));
            float continuous=commonDepth*(1-smoothstep(.052,.155,length(dh)));
            float between=abs(l-clamp(l,min(farY,y),max(farY,y)));
            continuous*=1-smoothstep(.02,.083,between);
            float surfaceFit=matched*continuous*(1-smoothstep(.018,.060,tap.a));
            float energy=smoothstep(.077,.17,span)*(1-smoothstep(.57,.90,difference));
            energy*=smoothstep(.096,.234,min(farY,y))*(1-smoothstep(.58,.83,max(farY,y)));
            float votes=surfaceFit*energy;
            float2 spectrum=(farHue-hue)*sign(jump);
            float warmth=spectrum.x-spectrum.y;
            float daylight=smoothstep(.011,.051,warmth);
            float coolShade=(jump>0? hue.y-hue.x:farHue.y-farHue.x);
            // Red attenuation alone also arises on green pigment.
            // Check for an actual blue component of the sky return.
            float blueReturn=jump>0?hue.y:farHue.y;
            float skylight=daylight*smoothstep(.021,.103,coolShade)
                         *smoothstep(-.014,.061,blueReturn);
            skyVotes+=votes*skylight;
            // Distinguish sustained diffuse structure from isolated
            // discontinuities at silhouettes on a smooth material.
            float rough=smoothstep(.013,.038,tap.a);
            float sameBody=1-smoothstep(.064,.19,length(dh));
            roughCoverage+=rough*sameBody*(1-smoothstep(.136,.328,abs(l-y)));
            // Integrate the positive and negative lobes independently.
            // A local glint or crack has little projected area.
            energySum+=float4(votes*jump,votes,surfaceFit,continuous);
            exchangeDir+=votes*offset*rsqrt(1+dot(offset,offset))*sign(jump);
            // A reoriented facet can vary in saturation while retaining
            // its pigment. Integrate a wider centroid across that material.
            float pigment = saturate(dot(farHue, hue) * rsqrt(.00008 + dot(hue,hue)));
            float relatedFace = smoothstep(.040, .19, pigment) * smoothstep(.064, .24, farY);
            materialCenter += relatedFace * offset;
            materialSupport += relatedFace;
            // A material which reflects a neutral lamp often loses some
            // of its tint near the peak. Collect both the brighter return
            // and the colored body of the surface before applying a turn.
            float white = min(tap.r, min(tap.g, tap.b));
            float highlight = smoothstep(.365, .658, white)
                            * (1 - smoothstep(.07, .25, max(tap.r,max(tap.g,tap.b))-white));
            float colored = smoothstep(.041, .15, max(tap.r,max(tap.g,tap.b))-white);
            reflectionEvidence += float2(highlight, colored) / (1 + .054 * dot(offset,offset));
            light += weight * diff;
            float4 distant = Residual.SampleLevel(LinearClamp, uv + .095 * offset, 0);
            sky += smoothstep(.402, .75, distant.y);
            fieldMoments += float4(distant.xy, distant.xy * distant.xy);
            sum += weight;
            density += min(tap.a, .082);
            darkFraction += 1 - smoothstep(.084, .139, l);
            float redGreen = tap.r - tap.g;
            colorMoments += float2(redGreen, redGreen * redGreen);
        }
    }
    float supported=smoothstep(2.4,10.5,energySum.y)*smoothstep(21,39,energySum.z);
    supported*=smoothstep(1.45,6.6,length(exchangeDir));
    float irradianceStep=energySum.x/max(3,energySum.y);
    float coverage=skyVotes/max(3,energySum.y);
    float skyLight=smoothstep(.275,.74,coverage);
    supported*=skyLight;
    float reflected=clamp(.13*irradianceStep,-.031,.026);
    float sunlit=1-smoothstep(-.057,.02,irradianceStep);
    supported=lerp(supported,max(supported,.95*skyLight*smoothstep(1,6,energySum.y)),sunlit);
    // A large change in apparent depth or material reduces the available
    // solid angle. Use the original receiver even on subsequent passes.
    float filteredSupport=smoothstep(16,31,energySum.z)*smoothstep(17,31,energySum.w);
    exchange=float4(y,base.r-base.b,roughCoverage/49,reflected*supported*filteredSupport);
    float planeSupport = smoothstep(8,26,receiverEvidence.x);
    float continuity = 1 - smoothstep(.010,.032,receiverEvidence.z / 49);
    float skyBlock = 1 - smoothstep(.008,.18,sky / 49);
    // Average the color cast and brightness over a large footprint.
    // Fine variations on a single, evenly lit surface otherwise look
    // like a field of small lights as the camera pans across it.
    fieldMoments /= 49;
    float2 fieldSpread = sqrt(max(0, fieldMoments.zw - fieldMoments.xy * fieldMoments.xy));
    float fieldConfidence = max(smoothstep(.009,.031,fieldSpread.x),
                                smoothstep(.024,.070,fieldSpread.y));
    float directionSupport = smoothstep(.36,2.32,length(brightSide));
    float sameLight = smoothstep(1.3,6.6,receiverEvidence.y);
    float sameGround = smoothstep(.7,4.3,footprintVotes.y) *
                       smoothstep(2.4,8.4,footprintVotes.x) * smoothstep(21,35,footprintVotes.z);
    occlusion.x *= sameGround * skyBlock * max(directionSupport, sameLight);
    // An illuminated, continuous receiver reflects some light from
    // its surroundings even when the main source is outside the view.
    // Apply to gentle gradients without occlusion or hard material edges.
    float scatter = smoothstep(.00048,.0021,receiverEvidence.z / 49) *
                    (1 - smoothstep(.010,.023,receiverEvidence.z / 49));
    float uniformPlane = smoothstep(32,46,receiverEvidence.x) * scatter;
    float indirectEnergy = .035 * min(y, .32) * uniformPlane * (1 - saturate(.52 * concavity));
    occlusion.y = max(occlusion.y * planeSupport * continuity, indirectEnergy) * skyBlock;
    occlusion.xy *= fieldConfidence;
    occlusion.w = spreadLight.x / max(1,spreadLight.y);
    light /= max(1, sum);
    float2 slope = normal / 12;
    float2 away = -materialCenter / (3 + materialSupport);
    slope += away * smoothstep(1.6, 7, materialSupport);
    slope *= rsqrt(.22 + dot(slope,slope));
    float ndl = dot(slope, direction.xy);
    float reflectance = smoothstep(.28, 1.93, reflectionEvidence.x) *
                        smoothstep(1.1, 5.5, reflectionEvidence.y);
    // Require nearby shaded samples before lowering the base tone. A
    // bright diffuse surface tilted away from one light can still receive
    // substantial illumination from the rest of the environment.
    float shaded = smoothstep(.012,.094,darkFraction / 49);
    float direct = smoothstep(.048,.36,ndl);
    float localOcclusion = max(shaded, smoothstep(.10,.65,concavity));
    reflectance *= lerp(localOcclusion, 1, direct);
    incident = float4(ndl, length(direction.xy), direction.z, reflectance);
    // A large population at the black floor means the material has
    // already lost its shadow detail. Do not deepen it a second time.
    float floorSupport = 1 - smoothstep(.022, .184, darkFraction / 49);
    colorMoments /= 49;
    float finish = sqrt(max(0, colorMoments.y - colorMoments.x * colorMoments.x));
    float roughness = smoothstep(.009, .032, finish) * (1 - smoothstep(.043, .078, finish));
    float4 receiver = float4(y + light, sky / 49, density / 49 * floorSupport * roughness, saturate(.4 * concavity));
    // The low resolution surface estimate is safe to reproject only in
    // confident interior regions. Never feed enhanced pixels to this model.
    [branch] if (HasHistory && HasMotion && Stats[CutIndex] == 0) {
        float4 flow = Motion.SampleLevel(LinearClamp, float3(uv * GuideScale, 1), 0);
        float2 previous = uv + flow.xy * InverseFrame;
        float4 prior = Surface.SampleLevel(LinearClamp, previous, 0);
        float4 diff = prior - history;
        float weight = .64 * saturate(flow.z) * (1 - smoothstep(.08, .46, flow.w));
        weight *= 1 - smoothstep(.006, .052, abs(diff.x));
        weight *= 1 - smoothstep(.004, .019, abs(diff.y));
        weight *= 1 - smoothstep(.002, .010, max(abs(diff.z), abs(diff.w)));
        weight *= (1 - saturate(z.z)) * (1 - saturate(concavity));
        if (all(previous >= 0) && all(previous <= 1)) {
            history.yzw += weight * clamp(diff.yzw, -.006, .006);
            float3 change = Irradiance.SampleLevel(LinearClamp, previous, 0).xyz - receiver.xyz;
            float consistent = 1 - smoothstep(.009, .048, abs(change.x));
            consistent *= 1 - smoothstep(.056, .19, abs(change.y));
            consistent *= 1 - smoothstep(.009, .028, abs(change.z));
            float3 limit = float3(.009, .034, .005);
            receiver.xyz += (weight * consistent) * clamp(change, -limit, limit);
        }
    }
    return receiver;
}

float LightBlocker(float2 uv, float rayDepth, float receiverDepth) {
    float4 z = RelativeDepth.SampleLevel(LinearClamp, uv * GuideScale, 0);
    float distinct = smoothstep(.010, .047, abs(z.x - receiverDepth));
    return DepthTrust(z) * distinct * smoothstep(.035, .16, z.x - rayDepth);
}

// One gather per light-grid cell. Each emitter keeps its own depth. Averaging
// the depths of a distant window and a nearby lamp would place a fictitious
// light between them. RGB carries incident color and A carries rejected light.
// Spread evidence of a lit endpoint on the lighting grid. Weight by the
// receiving material, not just its location. Preserve the source color in
// the history so new shadows, moving objects and disocclusions can replace it.
float4 ResolveTransfer(float2 uv) {
    uint w,h;
    Source.GetDimensions(w,h);
    float2 cell=1.0/float2(w,h);
    float4 base=Source.SampleLevel(LinearClamp,uv,0);
    float y=dot(base.rgb,LumaWeights);
    float2 pigment=(base.rb-y)/(.128+y);
    float estimate=0;
    bool guided=HasDepth && Stats[CutIndex]==0;
    float4 z=0;
    [branch] if (guided) z=RelativeDepth.SampleLevel(LinearClamp,uv*GuideScale,0);
    [branch] if (y>.105 && y<.890 && base.a<.026) {
        float2 weighted=0, moment=0;
        float support=0;
        // A single bright point on a smooth dark plane can produce a
        // plausible ray profile. Look for the transition over a wide
        // region, including claims outside the color-filtered support.
        float2 fieldDirection=0;
        // Decide whether a moving light has stable receiver support.
        // Compare only the local guide, never another displayed frame.
        bool temporalGuide=HasHistory && HasMotion && Stats[CutIndex]==0;
        float2 shift=0;
        [branch] if (temporalGuide) {
            float4 flow=Motion.SampleLevel(LinearClamp,float3(uv*GuideScale,1),0);
            shift=flow.xy*InverseFrame*saturate(flow.z);
        }
        float2 motionChange=0;
        float extentSupport=0;
        float4 rangeMoments=0;
        float localSupport=0;
        float area=0;
        [loop] for(int j=-4;j<=4;++j) {
            [loop] for(int i=-4;i<=4;++i) {
                float2 d=float2(i,j);
                float2 q=uv+d*cell;
                float4 local=Source.SampleLevel(LinearClamp,q,0);
                float4 p=Residual.SampleLevel(LinearClamp,q,0);
                float2 color=(local.rb-p.y)/(.128+p.y);
                float diff=abs(y-p.y);
                float hue=length(pigment-color);
                float link=(1-smoothstep(.015,.047,diff))*(1-smoothstep(.012,.047,hue));
                link*=(1-smoothstep(.010,.035,local.a))*rcp(1+.055*dot(d,d));
                if (guided && DepthTrust(z)>.04) {
                    float4 tap=RelativeDepth.SampleLevel(LinearClamp,q*GuideScale,0);
                    link*=1-DepthTrust(z)*DepthTrust(tap)*smoothstep(.032,.148,abs(tap.x-z.x));
                }
                // Reject a point beyond a differently colored or textured strip.
                float4 mid=Source.SampleLevel(LinearClamp,uv+d*cell*.5,0);
                link*=1-smoothstep(.023,.072,length(mid.rgb-lerp(base.rgb,local.rgb,.5)));
                link*=1-smoothstep(.013,.037,mid.a);
                link*=all(q>=0)&&all(q<=1)?1:0;
                support+=link;
                float strength=length(p.zw);
                if (((i|j)&1)==0) {
                    float2 visible=uv+1.5*d*cell;
                    float4 candidate=Residual.SampleLevel(LinearClamp,visible,0);
                    extentSupport+=length(candidate.zw)*(all(visible>=0)&&all(visible<=1)?1:0);
                    [branch] if (temporalGuide) {
                        float3 now=Source.SampleLevel(LinearClamp,visible,0).rgb;
                        float3 then=Surface.SampleLevel(LinearClamp,visible,0).rgb;
                        float3 aligned=Surface.SampleLevel(LinearClamp,visible+shift,0).rgb;
                        motionChange+=min(.12,float2(length(now-then),length(now-aligned))*.69);
                    }
                }
                if (abs(i)<=3 && abs(j)<=3 && all(q>=0) && all(q<=1)) {
                    area+=strength;
                    // Same material on the two sides of a penumbra should
                    // return a consistent intensity in full light. Curved
                    // shading or blurred texture rarely shares that endpoint.
                    float fit=strength*(1-smoothstep(.036,.084,hue))*(1-smoothstep(.048,.13,diff));
                    float2 signal=float2(p.x+p.y-y,p.y-y);
                    rangeMoments+=fit*float4(signal,signal*signal);
                    localSupport+=fit;
                    fieldDirection+=p.zw;
                }
                float active=link*strength;
                weighted+=active*float2(p.x+p.y,1);
                moment+=link*p.zw;
            }
        }
        float agreement=length(moment)/max(.05,weighted.y);
        float density=weighted.y/max(17,support);
        float confidence=smoothstep(.52,.78,agreement)*smoothstep(.024,.176,density);
        confidence*=smoothstep(1.35,5.2,weighted.y)*(1-smoothstep(.008,.026,base.a));
        float deficit=max(0,weighted.x/max(.01,weighted.y)-y);
        // A planar ramp continues through the sample with a constant slope.
        // A penumbra has a changing slope or texture on its receiving plane.
        float2 ax=float2(cell.x,0),ay=float2(0,cell.y);
        float4 across=float4(dot(Source.SampleLevel(LinearClamp,uv-ax,0).rgb,LumaWeights),
                             dot(Source.SampleLevel(LinearClamp,uv+ax,0).rgb,LumaWeights),
                             dot(Source.SampleLevel(LinearClamp,uv-ay,0).rgb,LumaWeights),
                             dot(Source.SampleLevel(LinearClamp,uv+ay,0).rgb,LumaWeights));
        float2 slope=abs(across.xz-across.yw);
        float2 curvature=abs(across.xz+across.yw-2*y);
        float linearity=smoothstep(.007,.020,max(slope.x,slope.y))*(1-smoothstep(.0008,.004,length(curvature)));
        confidence*=1-linearity;
        float coverage=smoothstep(.137,.419,area/49);
        float coherence=smoothstep(.52,.90,length(fieldDirection)/max(.1,area));
        rangeMoments/=max(.05,localSupport);
        float2 dev=sqrt(max(0,rangeMoments.zw-rangeMoments.xy*rangeMoments.xy));
        float uniformLight=1-smoothstep(.0052,.0144,dev.x);
        float uniformShade=1-smoothstep(.0061,.0163,dev.y);
        float neighborsValid=smoothstep(2.8,9.2,localSupport);
        float consistent=uniformLight*lerp(.33,1,uniformShade);
        float broadSupport=smoothstep(.130,.438,extentSupport/25);
        float motionDelta=min(motionChange.x,motionChange.y)/25;
        float stable=temporalGuide?1-smoothstep(.024,.051,motionDelta):0;
        float textureFit=smoothstep(.0021,.0068,base.a)*smoothstep(.22,.48,area/49);
        float wide=(1-smoothstep(.0076,.0194,dev.x))*smoothstep(.13,.40,extentSupport/25);
        consistent=lerp(consistent,max(consistent,wide),textureFit*stable);
        float direct=lerp(.12,.99,consistent);
        float unconfirmed=broadSupport*consistent;
        float confirmed=lerp(unconfirmed*unconfirmed,1,stable);
        float weightAtRest=smoothstep(.42,.92,broadSupport);
        direct=lerp(direct,max(.86,direct),weightAtRest*max(.60,stable));
        confidence*=.022+.978*confirmed;
        [branch] if (temporalGuide) confidence*=1-.83*smoothstep(.046,.081,motionDelta);
        confidence*=direct*max(coverage,max(broadSupport,.93*neighborsValid*consistent));
        confidence*=lerp(.67,1,coherence);
        confidence*=1-smoothstep(.103,.255,max(0,rangeMoments.x)/(.1+y))*(1-uniformShade);
        estimate=confidence*min(.12,deficit)*smoothstep(.011,.037,deficit);
    }
    [branch] if (HasHistory && HasMotion && Stats[CutIndex]==0) {
        float4 flow=Motion.SampleLevel(LinearClamp,float3(uv*GuideScale,1),0);
        float2 prev=uv+flow.xy*InverseFrame;
        float4 prior=Surface.SampleLevel(LinearClamp,prev,0);
        float dy=abs(dot(prior.rgb,LumaWeights)-y);
        float quality=saturate(flow.z)*(1-smoothstep(.055,.37,flow.w));
        quality*=(1-saturate(z.z))*(1-smoothstep(.005,.027,dy));
        quality*=1-smoothstep(.017,.043,length(prior.rgb-base.rgb));
        if (all(prev>=0) && all(prev<=1)) {
            float correction=clamp(prior.w-estimate,-.059,.059);
            estimate+=.87*quality*correction;
        }
        // A moving penumbra can change the illumination faster than
        // the camera moves over the material. Look for a local loss
        // of direct light on a stationary patch, with other points on
        // that plane retaining their exposure. Never store display RGB.
        float4 priorCenter=Surface.SampleLevel(LinearClamp,uv,0);
        float thenY=dot(priorCenter.rgb,LumaWeights);
        float stepY=thenY-y;
        float2 dc=(priorCenter.rb-thenY)/(.10+thenY)-pigment;
        float sameBody=1-smoothstep(.017,.042,length(dc));
        float depthFit=1-saturate(z.z);
        float matte=(1-smoothstep(.014,.032,base.a))*smoothstep(.001,.0038,base.a);
        float accept=matte*sameBody*(1-smoothstep(.072,.119,abs(stepY)));
        accept*=smoothstep(.176,.348,y)*(1-smoothstep(.64,.83,y))*depthFit;
        [branch] if (accept>.005 && (stepY>.002 || priorCenter.w>.004)) {
            float steady=0, dimmed=0, moving=0, outliers=0;
            float2 endpoints=0;
            [loop] for (int row=-2;row<=2;++row) {
                [unroll] for (int col=-2;col<=2;++col) {
                    float2 q=uv+float2(col,row)*cell*1.63;
                    float4 now=Source.SampleLevel(LinearClamp,q,0);
                    float4 old=Surface.SampleLevel(LinearClamp,q,0);
                    float l=dot(now.rgb,LumaWeights);
                    float last=dot(old.rgb,LumaWeights);
                    float drop=last-l;
                    float2 hue=(now.rb-l)/(.1+l);
                    float2 chroma=(old.rb-last)/(.1+last);
                    float identity=1-smoothstep(.012,.036,length(hue-chroma));
                    float fit=1-smoothstep(.016,.049,length(hue-pigment));
                    float quality=(1-smoothstep(.011,.030,now.a))*identity*fit;
                    float settled=1-smoothstep(.002,.006,abs(drop));
                    steady+=settled*quality;
                    moving+=1-settled;
                    float valid=smoothstep(.004,.024,drop)*(1-smoothstep(.070,.112,drop));
                    dimmed+=quality*valid;
                    outliers+=1-identity;
                    float support=smoothstep(.002,.011,last-y)*(1-smoothstep(.083,.132,last-y))*quality;
                    endpoints+=float2(last-y,1)*support;
                }
            }
            float shape=smoothstep(1.4,4.7,steady)*smoothstep(1.9,4.9,dimmed);
            float spatial=smoothstep(.009,.032,endpoints.x/max(1,endpoints.y))*smoothstep(2,6,endpoints.y);
            float consistency=(1-smoothstep(6,13,outliers))*(1-smoothstep(16,23,moving));
            float incident=shape*consistency*spatial;
            float activity=smoothstep(.002,.009,stepY);
            float still=1-smoothstep(.004,.014,abs(stepY));
            float persistent=still*smoothstep(3,9,steady)*smoothstep(.005,.018,priorCenter.w);
            float transported=min(.094,max(0,priorCenter.w+stepY));
            float evidence=max(activity*incident,persistent);
            estimate+=accept*evidence*max(0,transported-estimate)*.97;
            // When direct light returns, clear the previous deficit
            // instead of letting it hang over the revealed material.
            float release=smoothstep(.007,.030,-stepY)*smoothstep(2.6,8.7,steady);
            estimate-=accept*release*max(0,estimate-transported);
        }
    }
    return float4(base.rgb,estimate);
}

// Spatial prior for a dim, continuous receiver under mixed lighting.
// Find representative lit and shaded samples of the same pigment.
// Project the local chromaticity on that segment. A point that departs
// from the segment is probably different paint, not a light return.
float3 DiffusePrior(float2 uv,float3 receiver,float y) {
    if (y<.054 || y>.46) return 0;
    uint w,h;
    Source.GetDimensions(w,h);
    float3 nearSum=0;
    float coverage=0, reliefSum=0;
    [loop] for(int j=-2;j<=2;++j) {
        [loop] for(int i=-2;i<=2;++i) {
            float4 a=Source.SampleLevel(LinearClamp,uv+float2(i,j)/float2(w,h),0);
            float weight=(1-smoothstep(.065,.149,length(a.rgb-receiver)))
                         *(1-smoothstep(.034,.09,a.a));
            coverage+=weight;
            nearSum+=a.rgb*weight;
            reliefSum+=min(.012,a.a)*weight;
        }
    }
    if (coverage<13) return 0;
    // A change in flat pigment is ambiguous. Require local material
    // evidence or a real time-varying response on these surfaces.
    float reliefSupport=smoothstep(.0024,.0043,reliefSum/coverage);
    if (reliefSupport<=0) return 0;
    float3 center=nearSum/coverage;
    float mean=dot(center,LumaWeights);
    float3 hue=(center-mean)/(mean+.055);
    float4 low=0,high=0;
    float2 support=0;
    [loop] for(int row=0;row<6;++row) {
        [loop] for(int column=0;column<9;++column) {
            float2 q=float2(column+.5,row+.5)/float2(9,6);
            float4 a=Source.SampleLevel(LinearClamp,q,0);
            float z=dot(a.rgb,LumaWeights);
            float3 hueTap=(a.rgb-z)/(.055+z);
            float delta=(z-mean)/(.055+mean);
            float gap=length(hueTap-hue);
            float pigment=1-smoothstep(.085,.202,gap);
            pigment*=1-smoothstep(.031,.091,a.a);
            float shade=pigment*(1-smoothstep(-.035,.185,delta));
            float direct=pigment*smoothstep(.18,.44,delta)*(1-smoothstep(.92,1.82,delta));
            low+=shade*float4(hueTap,z);
            high+=direct*float4(hueTap,z);
            support+=float2(shade,direct);
        }
    }
    if (support.x<5 || support.y<2) return 0;
    low/=support.x;high/=support.y;
    float3 axis=high.rgb-low.rgb;
    float extent=length(axis);
    float3 d=hue-low.rgb;
    float fraction=dot(d,axis)/max(.001,dot(axis,axis));
    float distance=length(d-axis*fraction);
    float agreement=1-smoothstep(.014,.044,distance);
    float local=smoothstep(15,23,coverage)*(1-smoothstep(.012,.045,abs(mean-y)));
    float span=smoothstep(.042,.093,extent)*(1-smoothstep(.171,.258,extent));
    float samePlane=smoothstep(15,32,support.x)*smoothstep(2,6,support.y);
    float transition=smoothstep(.056,.30,fraction)*(1-smoothstep(.55,.88,fraction));
    // Directly lit areas and patches darker than the diffuse baseline
    // supply no evidence for a second light.
    transition*=1-smoothstep(.26,.53,(mean-low.a)/max(.028,high.a-low.a));
    float strength=local*agreement*span*samePlane*transition;
    // Use the change in local exposure for the strength of the return.
    float amount=min(.217*mean,.353*max(0,high.a-low.a))*strength;
    float3 color=max(.12,1+hue+.77*axis/max(.036,extent));
    float3 initial=color*(amount/max(.5,dot(color,LumaWeights)));
    // A second source can be cooler than the dominant illuminant. Look
    // for a return that shifts a dim part of the same material away
    // from the direct spectrum, with many lit and shaded observations.
    float3 direction=axis/max(.045,extent);
    // Estimate weak, differently colored incident light over a wider
    // patch. Pigment and radiance discontinuities bound the footprint.
    float3 broadSum=0;
    float broadArea=0;
    [loop] for(int dy=-3;dy<=3;++dy) {
        [loop] for(int dx=-3;dx<=3;++dx) {
            float2 q=uv+float2(dx,dy)*1.87/float2(w,h);
            float4 sampleColor=Source.SampleLevel(LinearClamp,q,0);
            float z1=dot(sampleColor.rgb,LumaWeights);
            float3 h1=(sampleColor.rgb-z1)/(z1+.055);
            float label=1-smoothstep(.052,.133,length(h1-hue));
            float same=1-smoothstep(.034,.083,abs(z1-mean));
            float weight=label*same*(1-smoothstep(.024,.069,sampleColor.a));
            broadArea+=weight;
            broadSum+=weight*sampleColor.rgb;
        }
    }
    float3 wide=broadSum/max(1,broadArea);
    float wideY=dot(wide,LumaWeights);
    float3 wideHue=(wide-wideY)/(wideY+.055);
    float trust=smoothstep(17,32,broadArea);
    d=lerp(d,wideHue-low.rgb,.85*trust);
    float reverse=max(0,-dot(d,direction));
    float threshold=smoothstep(.007,.036,reverse);
    float opposite=smoothstep(.002,.015,reverse)*(1-smoothstep(.095,.158,reverse));
    float zone=1-smoothstep(.006,.052,mean-low.a);
    float consistency=1-smoothstep(.013,.054,distance);
    float aperture=smoothstep(.017,.049,extent)*(1-smoothstep(.13,.213,extent));
    float linked=smoothstep(5,12,support.x)*smoothstep(3,8,support.y);
    float continuous=linked*smoothstep(19,31,support.x+support.y);
    float gap2=length(d+reverse*direction);
    float smoothArea=smoothstep(.3,.91,trust)*smoothstep(13,20,coverage);
    float secondFit=1-smoothstep(.015,.047,gap2);
    float secondary=smoothArea*secondFit*aperture*continuous*zone*opposite;
    float3 tint=max(.1,1-.91*direction);
    float secondaryPower=min(.32*mean,1.52*reverse+.018*threshold);
    return reliefSupport*(initial+tint*(secondary*secondaryPower/max(.5,dot(tint,LumaWeights))));
}

// Infer a changing, tinted diffuse component from the weak change it
// causes on a shaded receiver when a stronger visible light varies.
// No color is emitted for constant illumination, a cut or invalid history.
float4 ModulatedReturn(float2 uv) {
    if (Hdr) return 0;
    float3 receiver=Source.SampleLevel(LinearClamp,uv,0).rgb;
    float y=dot(receiver,LumaWeights);
    if (y<.04 || y>.53) return 0;
    float4 initial=float4(DiffusePrior(uv,receiver,y),0);
    if (!HasHistory || !HasMotion) return initial;
    if (Stats[CutIndex]!=0) return initial;
    float4 flow=Motion.SampleLevel(LinearClamp,float3(uv*GuideScale,1),0);
    float2 delta=flow.xy*InverseFrame*saturate(flow.z);
    if (any(uv+delta<=0) || any(uv+delta>=1)) return initial;
    float3 previous=Surface.SampleLevel(LinearClamp,uv+delta,0).rgb;
    float4 prior=Surround.SampleLevel(LinearClamp,uv+delta,0);
    float carry=1-smoothstep(.008,.029,length(previous-receiver));
    carry*=1-smoothstep(.09,.46,flow.w);
    if (HasDepth) carry*=1-saturate(RelativeDepth.SampleLevel(LinearClamp,uv*GuideScale,0).z);
    // The visible source is a poor temporal guide when the change
    // in color points away from that source. Compare local reflectance
    // ratios along the motion-compensated strip instead.
    float tintContrast=dot(initial.rgb*(receiver-y),float3(1,1,1));
    float oldContrast=dot(prior.rgb*(receiver-y),float3(1,1,1));
    if (tintContrast<-.00004 || (oldContrast<-.00013 && carry>.24 && tintContrast<=0)) {
        uint width,height;
        Source.GetDimensions(width,height);
        float3 now=0,then=0;
        float support=0;
        [loop] for(int b=-2;b<=2;++b) {
            [loop] for(int a=-2;a<=2;++a) {
                float2 q=uv+float2(a,b)/float2(width,height);
                float3 src=Source.SampleLevel(LinearClamp,q,0).rgb;
                float3 old=Surface.SampleLevel(LinearClamp,q+delta,0).rgb;
                float link=(1-smoothstep(.048,.11,length(src-receiver)))
                           *(1-smoothstep(.035,.085,length(src-old)));
                support+=link;
                now+=link*src;
                then+=link*old;
            }
        }
        now/=max(1,support);
        then/=max(1,support);
        float changeY=dot(now-then,LumaWeights);
        float m=dot(now,LumaWeights);
        float3 diff=(now-m)/(.055+m)-(then-(m-changeY))/(.055+m-changeY);
        float3 basis=initial.rgb+.55*prior.rgb;
        float3 unit=basis-dot(basis,LumaWeights);
        float shift=dot(diff,unit)*rsqrt(.00002+dot(unit,unit));
        float reliable=smoothstep(8,20,support)*carry;
        float prevY=dot(prior.rgb,LumaWeights);
        float estimated=dot(initial.rgb,LumaWeights);
        float power=clamp(prevY+.84*shift,0,.083);
        float agree=1-smoothstep(.014,.05,abs(shift));
        float blend=reliable*agree*smoothstep(.004,.019,prevY);
        float3 predicted=prior.rgb*min(1.34,power/max(.003,prevY));
        float observed=smoothstep(.001,.01,estimated);
        initial.rgb=lerp(initial.rgb,predicted,blend*lerp(.77,.89,observed));
        return initial;
    }
    float3 driven=0;
    float evidence=0;
    float blocked=0;
    float3 variation=0;
    float moving=0;
    // Stratify the source and its original predecessor over the same
    // area. Reject a translation, mixed directions or an exposure cut.
    [loop] for(int j=0;j<6;++j) {
        [loop] for(int i=0;i<9;++i) {
            float2 q=(float2(i+.5,j+.5))/float2(9,6);
            float3 a=Source.SampleLevel(LinearClamp,q,0).rgb;
            float3 b=Surface.SampleLevel(LinearClamp,q,0).rgb;
            float p=dot(a-b,LumaWeights);
            float scale=dot(.5*(a+b),LumaWeights)+.055;
            float d=p/scale;
            float w=smoothstep(.0015,.007,abs(p))*(1-smoothstep(.12,.22,abs(d)));
            w*=smoothstep(.095,.195,scale);
            variation+=float3(w*d,w*abs(d),w*d*d);
            moving+=smoothstep(.084,.19,abs(d));
        }
    }
    float ratio=abs(variation.x)/max(.001,variation.y);
    float direct=variation.z/max(.001,variation.y);
    float confidence=smoothstep(.72,.965,ratio)*smoothstep(.025,.098,variation.y);
    confidence*=(1-smoothstep(.077,.195,direct))*(1-smoothstep(1,6,moving));
    float stepChange=direct*sign(variation.x);
    [branch] if (confidence>.025 && direct>.005) {
        uint w,h;
        Source.GetDimensions(w,h);
        float3 local=0,energy=0;
        float area=0;
        float2 change=0;
        [loop] for(int j=-2;j<=2;++j) {
            [loop] for(int i=-2;i<=2;++i) {
                float2 q=uv+float2(i,j)/float2(w,h);
                float3 a=Source.SampleLevel(LinearClamp,q,0).rgb;
                float3 b=Surface.SampleLevel(LinearClamp,q+delta,0).rgb;
                float3 d=(a-b)*sign(variation.x);
                float dist=length(a-receiver);
                float fit=(1-smoothstep(.046,.15,dist))*(1-smoothstep(.022,.054,length(d)));
                float v=dot(d,LumaWeights);
                change+=fit*float2(v,abs(v));
                local+=d*fit;
                energy+=a*fit;
                area+=fit;
            }
        }
        float3 mean=energy/max(1,area);
        float3 estimate=local/max(.025,area*direct);
        float part=dot(estimate,LumaWeights)/(.055+dot(mean,LumaWeights));
        // Direct lighting, exposure adjustments and changing pigment have
        // similar fractional modulation on every channel. A diffuse
        // return through a tinted reflector has a different spectrum.
        float3 tint=estimate/(mean+.055);
        float chroma=max(tint.r,max(tint.g,tint.b))-min(tint.r,min(tint.g,tint.b));
        float coherence=saturate(change.x/max(.0002,change.y));
        float diffuse=smoothstep(.018,.079,part)*(1-smoothstep(.235,.505,part));
        float supported=smoothstep(7,19,area)*smoothstep(.49,.86,coherence);
        evidence=confidence*supported*diffuse*smoothstep(.027,.105,chroma);
        evidence*=1-smoothstep(.31,.485,y);
        // An unresponsive region beneath a changing source is evidence
        // of a blocked path, even if its color suggested some fill.
        blocked=confidence*(1-smoothstep(.006,.039,abs(part)))*smoothstep(11,22,area);
        float limit=min(.059,.31*y);
        driven=max(0,estimate)*min(1.23,limit/max(.001,dot(max(0,estimate),LumaWeights)));
    }
    // Changes in encoded values underestimate the change in linear
    // light. Propagate the coefficient proportionally to the measured
    // light until current evidence is stronger than the prior.
    float past=carry*prior.a;
    float current=confidence*smoothstep(.006,.023,direct);
    float memory=smoothstep(.12,.73,past)*lerp(.978,.93,current);
    // Reuse a spatial observation while the first temporal estimate
    // converges. Never borrow across a cut or an unreliable warp.
    float observed=smoothstep(.003,.023,dot(prior.rgb,LumaWeights));
    float starting=carry*observed*(1-smoothstep(.0,.35,prior.a));
    memory=max(memory,.891*starting);
    float3 predicted=prior.rgb*clamp(1+3.12*stepChange*confidence,.68,1.40);
    float3 result=lerp(.82*evidence*driven,predicted,memory);
    result=min(result,.50*receiver);
    float strength=max(evidence,past*lerp(.85,.86,current));
    initial.rgb*=1-.53*blocked;
    if (strength<.025) return initial;
    result=lerp(initial.rgb,result,smoothstep(.025,.42,strength));
    return float4(clamp(result,0,.15),strength);
}

// Use only the light grid here, before the first display pass. Resolve
// broad diffuse transport without adding another frame to the history.
// RGB contains the reflected component. Alpha measures evidence for a
// continuous surface with an extended, directly illuminated region.
float4 FilterDiffuse(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    if (Hdr) return 0;
    float4 base=Source.SampleLevel(LinearClamp,uv,0);
    float y=dot(base.rgb,LumaWeights);
    float4 raw=Residual.SampleLevel(LinearClamp,uv,0);
    if (y<.047 || y>.585 || base.a>.072) return float4(raw.rgb,0);
    float3 hue=(base.rgb-y)/(.055+y);
    uint w,h;
    Source.GetDimensions(w,h);
    float2 stepUV=1.7/float2(w,h);
    float4 z=0;
    bool guided=HasDepth && Stats[CutIndex]==0;
    [branch] if (guided) z=RelativeDepth.SampleLevel(LinearClamp,uv*GuideScale,0);
    float3 flux=0;
    float weight=0, occupied=0, roughness=0;
    [loop] for(int j=-4;j<=4;++j) {
        [loop] for(int i=-4;i<=4;++i) {
            float2 delta=float2(i,j);
            float2 q=uv+delta*stepUV;
            if (any(q<0)||any(q>1)) continue;
            float4 a=Source.SampleLevel(LinearClamp,q,0);
            float4 bounce=Residual.SampleLevel(LinearClamp,q,0);
            float l=dot(a.rgb,LumaWeights);
            float3 tone=(a.rgb-l)/(.055+l);
            float r2=dot(delta,delta);
            float k=rcp(1+.082*r2);
            k*=1-smoothstep(.036,.099,length(tone-hue));
            k*=1-smoothstep(.039,.093,abs(l-y));
            k*=1-smoothstep(.022,.055,a.a);
            [branch] if (guided && k>.001) {
                float4 other=RelativeDepth.SampleLevel(LinearClamp,q*GuideScale,0);
                k*=1-DepthTrust(z)*DepthTrust(other)*smoothstep(.017,.089,abs(z.x-other.x));
            }
            float strength=dot(bounce.rgb,LumaWeights);
            float factor=clamp((y+.055)/(l+.055),.76,1.23);
            flux+=k*bounce.rgb*factor;
            weight+=k;
            occupied+=k*smoothstep(.0015,.014,strength);
            roughness+=k*min(.015,a.a);
        }
    }
    float inv=rcp(max(1,weight));
    float relief=smoothstep(.0016,.0041,roughness*inv);
    float support=smoothstep(5,15,weight);
    float confidence=smoothstep(.058,.34,occupied*inv);
    float3 smoothFlux=flux*inv*confidence;
    float3 hueShift=smoothFlux-dot(smoothFlux,LumaWeights);
    // Opposing bands indicate two distinct illuminants. Compensate
    // for a reduced color signal on a diffuse receiver of mixed light.
    float opposition=smoothstep(.002,.012,-dot(hue,hueShift));
    smoothFlux*=1+.134*opposition;
    float reliable=lerp(.08,1,relief);
    float3 resolved=lerp(raw.rgb,smoothFlux,.81*support*(1-.78*saturate(raw.w)));
    resolved*=lerp(reliable,1,saturate(1.4*raw.w));

    // A continuous shaded-to-lit color ramp on a single textured surface
    // is already shaded by the key. Avoid stacking another exposure curve.
    float3 shaded=0;
    float2 area=0;
    float energy=0;
    [loop] for(int v=0;v<6;++v) {
        [loop] for(int u=0;u<9;++u) {
            float2 p=float2(u+.5,v+.5)/float2(9,6);
            float4 a=Source.SampleLevel(LinearClamp,p,0);
            float l=dot(a.rgb,LumaWeights);
            float3 pigment=(a.rgb-l)/(l+.055);
            float same=1-smoothstep(.078,.18,length(pigment-hue));
            same*=1-smoothstep(.018,.046,a.a);
            float low=same*smoothstep(.095,.307,(y-l)/(.055+y));
            shaded+=low*pigment;
            energy+=low*l;
            area+=float2(low,same);
        }
    }
    float3 localTint=hue-shaded/max(1,area.x);
    float spectral=length(localTint);
    float saturation=smoothstep(.086,.212,length(hue));
    float consistency=smoothstep(5,13,area.x)*smoothstep(19,32,area.y);
    float ramp=smoothstep(.024,.09,y-energy/max(1,area.x));
    float continuum=1-smoothstep(.095,.155,spectral);
    float extended=smoothstep(.0011,.0032,roughness*inv);
    float direct=consistency*ramp*continuum*saturation*extended*smoothstep(3,12,weight);
    return float4(resolved,direct);
}

float4 ProjectLights(float4 position : SV_Position, float2 uv : TEXCOORD0,
                     out float4 resolved : SV_Target1, out float4 response : SV_Target2) : SV_Target0 {
    resolved=ResolveTransfer(uv);
    response=ModulatedReturn(uv);
    if (!HasDepth) return 0;
    if (Stats[CutIndex] != 0) return 0;
    float4 receiver = RelativeDepth.SampleLevel(LinearClamp, uv * GuideScale, 0);
    float trust = DepthTrust(receiver);
    [branch] if (trust <= .01) return 0;
    uint w, h;
    Source.GetDimensions(w, h);
    float base = dot(Source.Load(int3(int2(position.xy), 0)).rgb, LumaWeights);
    float4 flux = 0;
    float sum = 0;
    [loop] for (int y = -3; y <= 3; ++y) {
        [unroll] for (int x = -3; x <= 3; ++x) {
            float2 offset = float2(x, y);
            float2 q = uv + 2 * offset / float2(w, h);
            if (any(q <= 0) || any(q >= 1)) continue;
            float3 light = Source.SampleLevel(LinearClamp, q, 0).rgb;
            float intensity = dot(light, LumaWeights);
            float power = smoothstep(.51, .85, intensity) * smoothstep(.10, .32, intensity - base);
            [branch] if (power > .001) {
                // A sky edge can be just as bright as a lamp. Follow the
                // direction of the candidate and require a falloff beyond it.
                float2 beyond = q + 3 * offset * rsqrt(max(1, dot(offset, offset))) / float2(w, h);
                float background = dot(Source.SampleLevel(LinearClamp, beyond, 0).rgb, LumaWeights);
                power *= smoothstep(.04, .24, intensity - background);
                float4 emitter = RelativeDepth.SampleLevel(LinearClamp, q * GuideScale, 0);
                // A closer surface between the endpoints interrupts the light.
                // Depth is relative, so combine a soft depth range with screen
                // distance instead of inferring world units or a light radius.
                // Only geometry in front of the ray can cast a shadow.
                // Compare inverse depths at each sample and bias the receiver
                // to avoid self-shadowing its own plane on a receding ray.
                float dz = emitter.x - receiver.x;
                float occlusion = LightBlocker(lerp(uv,q,.25), receiver.x + .25 * dz, receiver.x);
                occlusion = max(occlusion, LightBlocker(lerp(uv,q,.50), receiver.x + .50 * dz, receiver.x));
                occlusion = max(occlusion, LightBlocker(lerp(uv,q,.75), receiver.x + .75 * dz, receiver.x));
                // An unobstructed distant light delivers less energy, but
                // none of that falloff is missing because of a blocker.
                float attenuation = rcp(1 + 64 * dz * dz);
                float weight = power / (1 + .62 * dot(offset, offset));
                float energy = weight * DepthTrust(emitter) * attenuation;
                flux += energy * float4((1 - occlusion) * light, occlusion);
                sum += weight;
            }
        }
    }
    return flux * (trust / (1.4 + sum));
}

// During inference t1 holds the unmodified light grid. Composition rebinds
// this slot to the per-pass residual. Four bilinear taps cover nine cells.
float4 Neighborhood(float2 uv) {
    uint w, h;
    Residual.GetDimensions(w, h);
    float2 d = (2.0 / 3.0) / float2(w, h);
    return .25 * (Residual.SampleLevel(LinearClamp, uv + d, 0) +
                  Residual.SampleLevel(LinearClamp, uv - d, 0) +
                  Residual.SampleLevel(LinearClamp, uv + float2(d.x, -d.y), 0) +
                  Residual.SampleLevel(LinearClamp, uv + float2(-d.x, d.y), 0));
}

// Reconstruct bounce from light cells belonging to the visible surface.
// Keep the broad sky separate. The shadow boundary may cross one material,
// while a different object or a depth edge should not transport local fill.
float4 ResolveBounce(float2 uv, float3 color, float y) {
    uint w, h;
    Occlusion.GetDimensions(w,h);
    float2 grid = float2(w,h);
    float2 p = uv * grid - .5;
    float2 f = frac(p);
    float2 pigment = (color.rb - y) / (.18 + y);
    float4 z = 0;
    [branch] if (HasDepth && Stats[CutIndex] == 0)
        z = RelativeDepth.SampleLevel(LinearClamp,uv * GuideScale,0);
    float4 estimates = 0;
    [unroll] for (int i = 0; i < 4; ++i) {
        int2 ij = int2(i % 2, i / 2);
        int2 id = clamp(int2(floor(p)) + ij, 0, int2(w,h)-1);
        float4 sampleColor = Residual.Load(int3(id,0));
        float level = dot(sampleColor.rgb,LumaWeights);
        float2 tint = (sampleColor.rb - level) / (.18 + level);
        float2 a = 1 - abs(f - ij);
        float weight = a.x * a.y * (1 - smoothstep(.018,.116,length(tint-pigment)))
                     * (1 - smoothstep(.032,.122,abs(level-y)));
        [branch] if (DepthTrust(z) > .02) {
            float4 d = RelativeDepth.SampleLevel(LinearClamp, ((id + .5) / grid) * GuideScale, 0);
            weight *= 1 - DepthTrust(z) * DepthTrust(d) * smoothstep(.018,.115,abs(z.x-d.x));
        }
        float energy = Occlusion.Load(int3(id,0)).w;
        float smoothSurface = 1 - smoothstep(.012,.061,sampleColor.a);
        estimates += weight * float4(energy, level, smoothSurface, 1);
    }
    // The fraction of the footprint on this receiver measures support.
    // Do not darken the level twice as a silhouette crosses a light cell.
    return float4(estimates.xyz / max(1e-5,estimates.w), saturate(estimates.w));
}

float4 InferSurface(float2 uv, float3 color, float c, float displayY, float4 n, float spread,
                    bool accumulate, out float2 estimate) {
    float2 p = uv * Extent;
    float4 m = Cross(p, 4.5);
    float a = dot(n, .25), b = dot(m, .25);
    float4 shape = float4(2*c - 1, 8*(c-a), 6*(a-b), 2*spread);
    float4 gradient = abs(float4(n.xz - n.yw, m.xz - m.yw));
    float2 local = PredictResidual(shape, gradient * float4(4, 4, 3, 3));
    float4 material = Surface.SampleLevel(LinearClamp, uv, 0);
    float match = 1 - smoothstep(.025, .16, abs(material.x - displayY));
    float edge = EdgeWeight(spread);
    float2 paired = min(abs(m.xz - c), abs(m.yw - c));
    float activity = smoothstep(.004, .025, paired.x + paired.y + spread);
    float soft = 1 - smoothstep(.03, .16, spread);
    float field = lerp(a, b, .25);
    float face = Protection.SampleLevel(LinearClamp, uv, 0);
    float4 light = Neighborhood(uv);
    float level = dot(light.rgb, LumaWeights);
    float4 surround = Surround.SampleLevel(LinearClamp, uv, 0);
    float4 scene = Ambient.SampleLevel(LinearClamp, uv, 0);
    float4 illumination = Irradiance.SampleLevel(LinearClamp, uv, 0);
    float4 radiance = Radiance.SampleLevel(LinearClamp, uv, 0);
    // A missing depth guide binds a null projection, which samples as zero.
    float4 projected = Projected.SampleLevel(LinearClamp, uv, 0);
    float received = dot(projected.rgb, LumaWeights);
    float key = surround.y;
    float cast = max(light.r, max(light.g, light.b)) - min(light.r, min(light.g, light.b));
    // Scattered skin-colored patches on sunlit walls or foliage should not
    // receive the same contour shading as a sustained face detection.
    float2 region = clamp(min(Extent.x, Extent.y) * .035, 8, 40) / Extent;
    float coverage = .25 * (Protection.SampleLevel(LinearClamp, uv + region, 0) +
                            Protection.SampleLevel(LinearClamp, uv - region, 0) +
                            Protection.SampleLevel(LinearClamp, uv + float2(region.x, -region.y), 0) +
                            Protection.SampleLevel(LinearClamp, uv + float2(-region.x, region.y), 0));
    float portrait = saturate(1.32 * face) * smoothstep(.23, .76, coverage) *
                     smoothstep(.005, .046, light.r - light.b);
    float warmth = saturate(16 * (color.r - color.g - .008)) * saturate(1.3 - 5 * abs(color.g - color.b))
                 * saturate(1.6 - 5 * abs(color.r - color.b));
    float skin = face * (.26 + .74 * warmth);
    // On skin a nearly constant patch can be surrounded by a broad gradient.
    // Avoid turning individual quantization steps into spots on the forehead.
    float broad = saturate(175 * (paired.x + paired.y + spread));
    activity = lerp(activity, broad, max(face, .68 * warmth));
    float lit = smoothstep(.15, .62, field);
    float3 farColor;
    float4 wide = Ring(p, clamp(min(Extent.x, Extent.y) * .012, 8, 25), farColor);
    // Winsorize isolated samples so a bright sign cannot cast a displaced
    // shadow on the flat background one ring radius away.
    float ambient = dot(clamp(wide, field - .19, field + .19), .25);
    float mid = clamp(a - b, -.05, .05);
    float form = clamp(b - ambient, -.09, .09);
    // Shape cheek and brow transitions using the existing surface. No warp,
    // face replacement, or texture sampled from other frames.
    float contour = skin * soft * (.46 * mid + .20 * form) * smoothstep(.08, .38, c);
    float rolloff = lit * saturate((.98 - field) * 4);
    float diffuse = material.y * match * 1.58;
    float fill = saturate((.31 - field) * 5) * saturate((field - .04) * 9);
    float contact = saturate(9 * (b - a)) * saturate(9 * (ambient - a));
    float indirect = .010 * fill + .014 * clamp((ambient - field) * 3, -.45, 1)
                   - .018 * contact * soft;
    float shoulder = smoothstep(.42, .89, field) * saturate((1 - field) * 5);
    float tone = diffuse + indirect + contour - (.019 * warmth + .081 * skin) * rolloff
               - .021 * shoulder;

    // The local brightness gradient approximates a projected surface slope.
    // Sample toward the visible light source and broaden the response as
    // confidence falls. Limit reflection energy by existing local contrast.
    float gloss = material.z * match * (1 - .74 * skin);
    float3 reflected = 0;
    float specularTone = 0;
    [branch] if (gloss > .015) {
        float2 slope = (m.yw - m.xz) + .5 * (wide.yw - wide.xz);
        float2 ray = slope * rsqrt(.003 + dot(slope, slope));
        float reach = clamp(.014 * min(Extent.x, Extent.y), 4, 36);
        float3 incident = lerp(farColor, DisplayColor(p + reach * ray), .55);
        float incoming = dot(incident, LumaWeights);
        float energy = min(.065, .016 + .25 * abs(ambient - field));
        float response = saturate((.78 - field) * 3);
        specularTone = gloss * (energy * response + .055 * clamp(incoming - field, -.13, .23)
                      - .046 * smoothstep(.55, .84, field) * soft);
        tone += specularTone;
        reflected = gloss * clamp((incident - incoming) * .08, -.012, .012);
    }
    float highlight = smoothstep(.43, .82, field) * saturate((field - dot(wide, .25)) * 4);
    tone -= .068 * highlight * soft * shoulder;
    float detail = .46 * local.x + .14 * mid * soft;
    float support = max(max(activity, face * saturate(145 * abs(field - ambient))),
                        saturate(4 * highlight));
    // Neutral surfaces in shade pick up diffuse fill. Attenuate colored
    // direct light over the larger region without crushing its fine texture.
    float3 paint = lerp(light.rgb, color, .20);
    float chromatic = max(paint.r, max(paint.g, paint.b)) - min(paint.r, min(paint.g, paint.b));
    float neutral = 1 - smoothstep(.018, .083, chromatic);
    float shade = smoothstep(.025, .118, level) * (1 - smoothstep(.265, .46, level));
    float red = smoothstep(.000, .035, paint.r - paint.g);
    float gold = smoothstep(.044, .15, paint.r - paint.b) * smoothstep(.012, .085, paint.g - paint.b);
    float direct = smoothstep(.166, .486, level) * (1 - smoothstep(.73, .97, level));
    float structure = smoothstep(.0018, .016, light.a);
    float room = (.003 + .021 * neutral + .004 * neutral * neutral * neutral) * shade;
    float warm = .063 * gold * direct;
    float air = smoothstep(.14, .40, level) * (1 - smoothstep(.44, .74, level));
    warm += .013 * air * smoothstep(.045, .17, chromatic);
    // Warm, shaded materials need depth even when the surrounding region
    // contains bright specular highlights. Avoid treating foliage as metal.
    float warmShade = red * smoothstep(.045, .105, paint.r - paint.b);
    warm += (.012 * warmShade + .058 * gold * smoothstep(.07, .16, paint.g - paint.b)) * shade;
    // A bright source and a dark occluder can share a footprint. Shade the
    // brighter material, without painting its color onto the occluder.
    float mixed = smoothstep(.048, .138, light.a);
    float lowKey = 1 - smoothstep(.25, .45, key);
    float contrast = smoothstep(.074, .158, surround.a);
    float warmKey = smoothstep(.012, .055, surround.x);
    float warmPaint = smoothstep(.022, .085, color.r - color.b) * smoothstep(.008, .059, color.r - color.g);
    float sun = contrast * smoothstep(.015, .061, light.g - light.b)
              * (1 - smoothstep(.295, .442, key));
    float backlit = smoothstep(.00, .115, field - level);
    // Low-contrast, muted paint is poor evidence for a glossy surface.
    // Preserve the response on strongly colored materials and lit ridges.
    float textured = smoothstep(.014, .063, light.a);
    float sheen = smoothstep(.245, .406, field);
    float richness = smoothstep(.155, .235, chromatic);
    warm *= lerp(.36, 1, max(richness, max(textured, sheen)));
    room -= warm * lerp(.37, 1, red) * lerp(1, smoothstep(-.15, .21, field - level), mixed)
            * (1 - .98 * sun);
    float lift = smoothstep(.015, .09, field) * (1 - smoothstep(.67, .97, field));
    float environment = room * lift * structure;
    float cavity = clamp(level - field, -.15, .15);
    environment += .048 * cavity * smoothstep(.015, .13, light.a) * lift;
    // Separate a neutral surface in reflected light from a warmer material
    // in the same footprint. Only compress highlights above the local base.
    float shadeY = smoothstep(.123, .207, field) * (1 - smoothstep(.259, .414, field));
    float range = max(color.r, max(color.g, color.b)) - min(color.r, min(color.g, color.b));
    float gray = 1 - smoothstep(.014, .062, range);
    float bounce = shadeY * gray * (.019 + .038 * smoothstep(.015, .094, level - field));
    float yellow = smoothstep(-.005, .048, 2 * color.g - color.r - color.b);
    float brass = warmPaint * smoothstep(.183, .355, (color.g - color.b) / max(displayY, .15)) * yellow;
    float panel = smoothstep(.16, .30, level) * (1 - smoothstep(.50, .70, level));
    float compression = panel * clamp((level - field) * .72, -.078, .054);
    float reflectedLight = .039 * warmPaint * shadeY * warmKey;
    float ambientCast = smoothstep(.002, .030, max(surround.x, light.g - light.b));
    float trim = .192 * brass * max(sheen, richness) * smoothstep(-.021, .09, field - level);
    float sheltered = lowKey * (1 - .91 * contrast);
    float energy = sheltered * (1 - .30 * mixed) * lerp(.32, 1, ambientCast);
    // Diffuse fill in dappled shade and small specular peaks in sunlight.
    float exposed = smoothstep(.025, .095, surround.a) * (1 - warmKey);
    float skyFill = smoothstep(.145, .25, key) * smoothstep(.012, .037, light.g - light.b)
                  * (1 - smoothstep(.005, .029, abs(surround.x)));
    float dapple = .078 * skyFill * smoothstep(.132, .204, field) * (1 - smoothstep(.17, .246, level));
    float glint = (.035 * sun + .019 * exposed) * backlit * (1 - smoothstep(.271, .49, level));
    glint += .022 * sun * sheen * (1 - smoothstep(.31, .55, level));
    float brightWarm = (1 - yellow) * warmPaint * smoothstep(.20, .42, field);
    glint += .042 * brightWarm * (1 - smoothstep(.278, .43, key)) * backlit;
    // Tone compression uses the current surface light level as its pivot.
    float depthShading = energy * (compression - reflectedLight) - trim * sheltered;
    float reliefMask = panel * smoothstep(.014, .05, light.g - light.b) * (1 - smoothstep(.38, .50, key));
    depthShading += .44 * reliefMask * (compression - .04 * brass) * (1 - .92 * contrast);
    depthShading *= max(max(gray, richness), max(sheen, textured * (.38 + .62 * sheen)));
    // Absorbing surfaces retain deep folds in warm indirect light. Favor
    // a neutral sheen on the lit ridges, preserving strongly tinted trim.
    float fabric = warmKey * warmPaint * smoothstep(.019, .050, paint.g - paint.b)
                 * smoothstep(.023, .065, light.a) * (1 - smoothstep(.003, .035, 2 * paint.g - paint.r - paint.b));
    float fold = smoothstep(.045, .113, field) * (1 - smoothstep(.231, .34, field));
    float ridge = backlit * (1 - yellow) * smoothstep(.27, .56, field);
    environment += sheltered * structure * (.102 * ridge * warmKey - .052 * fold * fabric * (1 - face));
    float accent = bounce * ambientCast * (1 - .93 * contrast) + dapple * (1 - .35 * contrast)
                 + glint + depthShading;
    float materialEvidence = structure * lift * smoothstep(.127, .195, field) * smoothstep(.095, .224, key);
    // Reduce spill from distant lights, then add the diffuse contribution
    // of visible sources. The high-frequency pass still owns surface detail.
    environment += accent * materialEvidence * (1 - .55 * projected.a);
    float receiver = structure * lift * (1 - smoothstep(.34, .72, field)) * soft
                   * (1 - smoothstep(.40, .69, key));
    // A surface already high on the tone curve has less room for fill.
    // Restore shadow detail where a foreground object screens the light.
    float litSurface = smoothstep(.115, .37, field);
    float fillLight = .060 * received * (1 - .94 * litSurface);
    float shadow = projected.a * lerp(.012, .044, litSurface);
    environment += (fillLight - shadow) * receiver;
    // Saturated near-black colors and emissive thin strokes carry little
    // diffuse light. Leave their original black point and contrast intact.
    float black = smoothstep(.025, .105, c) * smoothstep(.024, .107, level);
    float deepColor = smoothstep(.38, .85, cast / max(.05, level)) * (1 - smoothstep(.10, .22, level));
    float visibility = black * (1 - deepColor);
    // Wide lighting must not bleed over an edge onto an adjacent flat area.
    float separate = smoothstep(.029, .145, abs(field - level)) * (1 - smoothstep(.005, .055, spread));
    environment *= visibility * (1 - separate);
    float relief = soft * clamp(a - b, -.06, .06);
    // Scale back the pointwise signal at material boundaries. Keep specular
    // peaks on a smooth shoulder while allowing a pale sky to remain bright.
    float localTone = .48 * (diffuse + indirect) + .09 * relief + .55 * specularTone
                    - .052 * highlight * soft * shoulder - .009 * shoulder * gold
                    - (.005 * warmth + .006 * skin) * rolloff;
    // Separate fine cavities on textured surfaces from broad, softly lit
    // planes. A low albedo material retains its relief even at a similar
    // brightness to the neutral patch in its shadow.
    float granularity = smoothstep(.006, .031, illumination.z);
    float diffusePlane = 1 - smoothstep(.017, .043, light.a);
    float overcast = smoothstep(.21, .59, illumination.y);
    float sceneTone = environment + localTone * support * visibility;
    // A bright, low-chroma surround is a diffuse source of fill. Taper
    // local darkening on pale surfaces lit by the same source.
    float haze = smoothstep(.38, .68, key) * (1 - smoothstep(.017, .050, abs(surround.x)));
    sceneTone *= 1 - .77 * haze * smoothstep(.39, .69, field);
    float facialTone = tone * support;
    float specular = max(highlight, gloss) * smoothstep(.33, .64, level);
    // Fade the material response into existing, smooth shading on broad
    // gradients and specular surfaces that already have a soft highlight.
    // Keep some indirect light in deep green shadows.
    sceneTone -= .009 * deepColor * smoothstep(.022, .064, c) * smoothstep(.0005, .006, light.a) * soft
               * (1 - 1.30 * smoothstep(.008, .050, light.g - light.b));
    float smoothSurface = (1 - smoothstep(.010, .038, light.a)) *
                          smoothstep(.25, .375, level) * (1 - smoothstep(.45, .63, level));
    float blend = 1 - max(max(portrait, specular * (1 - .69 * haze)), smoothSurface);
    tone = lerp(facialTone, sceneTone, blend);
    // Tinted diffuse reflectance on a rough, well-lit surface is
    // not evidence for absorption under a dim indoor illuminant.
    // Preserve the signed relief and lift of local highlights.
    float4 indirectField=Exchange.SampleLevel(LinearClamp,uv,0);
    float textureArea=smoothstep(.21,.56,indirectField.z);
    float roughPlane=smoothstep(.012,.037,light.a)*(1-smoothstep(.105,.187,light.a))*textureArea;
    float roughTint=smoothstep(.043,.125,cast)*(1-smoothstep(.195,.355,cast));
    float diffuseDaylight=smoothstep(.22,.424,level)*smoothstep(.19,.389,key)*(Hdr?0:1);
    float grain=roughPlane*roughTint*diffuseDaylight*(1-portrait)*smoothstep(200,475,min(Extent.x,Extent.y));
    float neutralReturn=clamp(.095*(field-level),-.019,.019);
    tone+=.94*grain*max(0,neutralReturn-tone);
    float baseTone = tone;
    // A light-grid sample has at least a six-pixel footprint. On a small
    // input a single ring can span most of a subject. Fade the wide-field
    // corrections when the grid is too sparse for the training footprint.
    float screenSupport = smoothstep(.22, .96, min(Extent.x, Extent.y) / 540.0);
    // The moving boundary of a distant object can change light-grid
    // coverage on a still, bright sky. Do not project that motion onto
    // pixels which carry no evidence of local surface detail.
    float skyPlane = smoothstep(.595, .77, field) * (1 - smoothstep(.006, .044, spread));
    float resolved = screenSupport * (1 - skyPlane);
    float surfaceMask = visibility * (1 - portrait) * (1 - separate) * soft;
    float darkSurface = smoothstep(.055, .119, field) * (1 - smoothstep(.228, .36, field));
    float absorption = smoothstep(.008, .029, paint.r - paint.g) * smoothstep(.022, .065, paint.r - paint.b);
    float occluded = (1 - smoothstep(.235, .311, illumination.x)) * (1 - contrast);
    float formMask = max(structure, .55 * support);
    float recess = clamp(field - illumination.x, -.103, .126);
    float folded = granularity * occluded * darkSurface * smoothstep(.006, .030, surround.x)
                 * smoothstep(.089, .162, illumination.x) * (1 - smoothstep(.096, .155, cast))
                 * (1 - smoothstep(.048, .089, light.g - light.b)) * (1 - overcast);
    float darkening = folded * (.12 - .61 * recess) * lerp(.80, 1, absorption);
    float softFill = .018 * gray * diffusePlane * shadeY * structure * ambientCast * (1 - contrast);
    float upper = smoothstep(.327, .621, field) * (1 - smoothstep(.74, .94, field));
    float hot = smoothstep(.063, .16, chromatic) * (1 - smoothstep(.45, .77, key));
    float roll = .042 * upper * hot * (1 - overcast) * smoothstep(.128, .275, key);
    float softSky = overcast * (1 - smoothstep(.023, .075, abs(surround.x)));
    float visibilityFalloff = smoothstep(.008, .09, light.g - light.r);
    float skyShade = .021 * smoothstep(.029, .127, field) * (1 - smoothstep(.105, .175, field))
                   - .046 * visibilityFalloff;
    float skylight = softSky * (skyShade + .028 * upper * (1 - visibilityFalloff));
    float diffuseLight = smoothstep(.22, .44, field) * (1 - smoothstep(.71, .92, field));
    float daylight = overcast * smoothstep(.007, .04, paint.r - paint.g);
    float underLight = (1 - smoothstep(.079, .189, key)) * smoothstep(.09, .25, chromatic);
    float shadowWeight = 1 - max(underLight, .82 * daylight * diffuseLight);
    tone *= lerp(1, shadowWeight, surfaceMask * (1 - smoothstep(-.042, .001, tone)));
    float colorDensity = smoothstep(.051, .143, chromatic) * (1 - smoothstep(.132, .24, key));
    tone *= 1 - .65 * colorDensity * (1 - portrait) * (1 - smoothstep(.22, .366, field));
    tone += surfaceMask * (softFill + (skylight - roll - .013 * illumination.w) * formMask
                           - darkening * lerp(.55, 1, formMask));
    // Rebalance direct and scattered light relative to the receiver,
    // preserving the source slope on continuous gradients.
    float shelter = (1 - overcast) * (1 - smoothstep(.27, .47, key)) * (1 - contrast);
    float scatter = shelter * smoothstep(.009, .058, light.a) * (1 - portrait) * warmKey;
    float surfaceLight = clamp(.68 * level + .32 * illumination.x - field, -.141, .12);
    float materialFit = 1 - smoothstep(.045, .184, abs(field - level));
    float scattering = scatter * (1 - granularity) * lerp(.39, 1, materialFit) *
                       smoothstep(.11, .235, key);
    float peakLight = smoothstep(.047, .174, field - level) * smoothstep(.26, .54, field);
    float reflectedFill = smoothstep(.064, .163, level) * (1 - smoothstep(.10, .23, field));
    float nearBlack = smoothstep(.015, .054, field) * reflectedFill;
    float transfer = .16 * surfaceLight - .045 * peakLight + .017 * nearBlack;
    tone += scattering * transfer * (1 - deepColor) * soft * smoothstep(.007, .036, field);
    float amberMetal = brass * smoothstep(.207, .41, field) * smoothstep(.02, .093, light.a);
    tone -= .063 * amberMetal * shelter * surfaceMask * smoothstep(.064, .186, key);
    float reliable = (1 - smoothstep(.018, .113, abs(field - radiance.x)))
                   * (1 - smoothstep(.067, .152, light.a)) * formMask * surfaceMask;
    float overlap = (1 - .78 * gray * shadeY) * (1 - .73 * folded) * (1 - .77 * brass);
    float confidence = smoothstep(.002, .016, abs(radiance.y));
    float correction = clamp(radiance.y - .39 * tone, -.048, .048);
    float veil = (1 - overcast) * smoothstep(.017, .066, light.a) * (1 - contrast);
    tone += reliable * overlap * lerp(.61, .98, confidence) * correction * (1 - .68 * veil);
    // Chroma adaptation on surfaces that are warm across several tiles
    // should not cancel their attenuation under warm direct light.
    float tinted = warmKey * smoothstep(.063, .155, light.r - light.b) * red;
    tone -= .015 * tinted * surfaceMask * direct * structure * (1 - overcast);
    // Keep dim, highly chromatic bounce from crushing already deep colors.
    float absorptionLimit = (1 - smoothstep(.11, .215, key)) * (1 - smoothstep(.144, .30, level));
    tone *= 1 - .42 * absorptionLimit * (1 - smoothstep(.17, .32, field)) * (1 - portrait);
    // In diffuse yellow light the blue deficit can be shared by the whole
    // surface, including its highlights. Separate that cast from a specular
    // response. Keep the locally lit relief and contact shadow.
    float sharedCast = smoothstep(.045, .141, min(light.r, light.g) - light.b)
                     * smoothstep(.084, .235, scene.w)
                     * smoothstep(.076, .215, key) * (1 - portrait);
    float diffuseTone = .13 * clamp(field - illumination.x, -.096, .096)
                      + .085 * cavity + .24 * localTone * support - shadow * receiver;
    tone = lerp(tone, diffuseTone * visibility * soft, sharedCast);
    // Nearby facets return some incident light to each other. Estimate
    // their common light level across two radii, limiting the change at
    // a silhouette. Apply this transfer to lighting, before fine detail.
    float scatterMask = (1 - overcast) * (1 - sharedCast) * (1 - portrait)
                      * (1 - smoothstep(.32, .55, key)) * smoothstep(.07, .22, key);
    float baseLight = .58 * level + .42 * illumination.x;
    float multiscale = .46 * (b - a) + .28 * (ambient - a) + .26 * (baseLight - a);
    float returnLight = clamp(multiscale, -.081, .081);
    float edgeFade = (1 - smoothstep(.067, .168, abs(field - baseLight))) * (1 - separate);
    float transferMask = scatterMask * edgeFade * smoothstep(.009, .047, light.a) * soft;
    float reflector = max(gray * (1 - contrast), smoothstep(.38, .61, level) * warmKey)
                    * smoothstep(.145, .278, key);
    tone += .45 * transferMask * returnLight * visibility * reflector;
    float metallic = brass * smoothstep(.028, .084, light.a) * smoothstep(.24, .42, field);
    tone -= .082 * metallic * scatterMask * visibility * smoothstep(.038, .113, field - key);
    // Localized, strongly colored highlights against an achromatic surround
    // can be too bright to fit the ordinary low-key specular response.
    float isolated = smoothstep(.128, .237, min(light.r, light.g) - light.b)
                   * (1 - smoothstep(.04, .17, scene.w)) * (1 - portrait)
                   * smoothstep(.026, .136, 2 * light.g - light.r - light.b);
    tone -= .088 * isolated * smoothstep(.29, .435, key) * direct * soft * structure;
    // Reflected light reaches the darker side of a shaded surface. Keep
    // the fill out of near-black crevices and above the shadow terminator.
    float indirectWarm = smoothstep(.041, .084, light.g - light.b) * warmKey
                       * (1 - smoothstep(.093, .17, light.r - light.g));
    float softShadow = smoothstep(.054, .137, field) * (1 - smoothstep(.198, .321, field))
                     * (1 - smoothstep(.165, .287, key)) * (1 - overcast);
    tone += .025 * indirectWarm * softShadow * (1 - granularity) * formMask * surfaceMask;
    // If direct and scattered light share the same strong cast, separate
    // their luminance from material color. Give dark diffuse surfaces a
    // small fill while allowing saturated highlights to roll off.
    float coolVeil = smoothstep(.026, .070, -scene.y) * smoothstep(.025, .072, light.b - light.g);
    float redVeil = smoothstep(.115, .227, scene.x) * smoothstep(.13, .33, light.r - light.g);
    float diffuseMask = soft * (1 - portrait) * (1 - separate);
    float veiled = saturate(coolVeil + redVeil) * diffuseMask;
    float lowFill = .009 * smoothstep(.19, .36, level) * (1 - smoothstep(.36, .635, level));
    float redFloor = (1 - smoothstep(.26, .45, field)) * smoothstep(.095, .193, level);
    float colorLight = (coolVeil * lowFill + redVeil * (.016 * air - .021 * redFloor)) * max(structure, support);
    tone = lerp(tone, colorLight - .052 * shoulder * support, veiled);
    // Under a bright diffuse sky, open ground gets a broad cool fill.
    // Cavities and contact points still darken below the surface mean.
    tone = lerp(baseTone, tone, resolved);
    float outside = smoothstep(.40, .73, scene.z) * overcast * smoothstep(.37, .59, key) * (1 - sharedCast);
    float localShade = clamp(field - level, -.092, .092);
    float openness = smoothstep(.003, .076, light.g - light.r);
    float contourLight = smoothstep(.006, .056, light.a);
    float horizon = smoothstep(.016, .094, surround.a);
    float skyBounce = .037 * openness * (1 - .93 * contourLight) - .031 * red * contourLight;
    float outdoorTone = skyBounce * horizon + .18 * localShade - .020 * illumination.w;
    float skyMask = soft * visibility * (1 - separate) * (1 - .72 * portrait)
                  * smoothstep(.037, .109, chromatic);
    tone = lerp(tone, outdoorTone, outside * skyMask);
    // Haze can cover the entire light field. In that case the light
    // color is shared by distant objects and their shadows. Separate
    // the incident cast from albedo before applying local contrast.
    float broadPlanes = smoothstep(.53, .84, scene.z) * smoothstep(.15, .74, screenSupport);
    float amberAir = smoothstep(.012, .038, scene.x) * smoothstep(.014, .049, scene.y)
                   * (1 - smoothstep(.094, .148, scene.x)) * smoothstep(.081, .21, key);
    float blueAir = smoothstep(.017, .051, -scene.y) * smoothstep(.27, .51, key);
    float airMask = broadPlanes * saturate(amberAir + blueAir) * soft * visibility
                  * (1 - smoothstep(.022, .064, light.a));
    float scattered = .006 * blueAir * smoothstep(.031, .137, light.b - light.r)
                    + amberAir * (.005 - .016 * smoothstep(.255, .623, field));
    float distanceTone = scattered * max(horizon, structure) + .17 * clamp(illumination.x - field, -.046, .046)
                       + .17 * diffuse * support - .023 * illumination.w;
    tone = lerp(tone, distanceTone, airMask);
    float greenCast = smoothstep(.012, .075, light.g - light.r)
                    * smoothstep(-.053, .016, light.g - light.b);
    float filteredSun = broadPlanes * greenCast * (1 - overcast) * soft * visibility;
    float reflectedSky = .009 * smoothstep(.13, .295, level) * (1 - contourLight) * horizon;
    tone = lerp(tone, reflectedSky - .022 * illumination.w, filteredSun);
    // A camera pan can move a tree across the wide light samples while
    // a patch of sky or ground has stayed the same color. On a smooth
    // diffuse surface, favor the incident color at the pixel. Require a
    // measurable color difference from the environment or a nearby light.
    float2 localHue = color.rg - color.gb;
    float nonuniform = max(smoothstep(.003, .024, surround.a),
                           smoothstep(.009, .034, length(localHue - scene.xy)));
    float quiet = (1 - smoothstep(.004, .029, spread)) * smoothstep(.51, .763, scene.z)
                * screenSupport * (1 - .90 * portrait) * visibility
                * (1 - max(max(blueAir, coolVeil), smoothstep(.075, .142, scene.x)));
    float openGreen = smoothstep(.009, .067, -localHue.x);
    float warmEdge = smoothstep(.036, .128, localHue.x) * smoothstep(.015, .070, localHue.y);
    float highSun = smoothstep(.32, .66, displayY);
    float fieldFill = openGreen * (.008 + .023 * highSun) * smoothstep(-.076, -.014, scene.y)
                    - warmEdge * (.029 - .019 * highSun) * (1 - amberAir);
    float diffuseRegion = max(openGreen, warmEdge) * smoothstep(.087, .25, key);
    tone = lerp(tone, fieldFill * nonuniform, quiet * diffuseRegion * (1 - sharedCast));
    // A broad near-white strip has a bright core and a dimmer, scattered
    // shoulder. Avoid applying that response to a white sky or isolated text.
    float emitter = smoothstep(.011, .077, surround.z) * smoothstep(.39, .604, level)
                  * (1 - smoothstep(.66, .84, key)) * soft * smoothstep(.001, .009, light.a);
    emitter *= 1 - projected.a;
    float core = smoothstep(.82, .94, c) * (1 - smoothstep(.065, .18, chromatic));
    float lightTone = .040 * core - .110 * smoothstep(.32, .54, c) * (1 - smoothstep(.68, .825, c));
    tone = lerp(tone, lightTone, emitter * (1 - portrait));
    // Coarse irradiance cannot place a shadow on a blank surface. Keep
    // smooth receivers on a continuous exposure curve until the source
    // supplies a local slope, a visible light or a confident blocker.
    // Ignore the far side of a silhouette. It can be several stops
    // brighter than the visible side while the receiving plane is blank.
    float reliefSignal = .5 * (paired.x + paired.y) + .74 * spread;
    float plane = (1 - smoothstep(.002, .0078, reliefSignal)) * screenSupport;
    float diffuseExposure = smoothstep(.20, .66, illumination.y) * (1 - deepColor);
    float whitePoint = smoothstep(.68, .84, displayY) * (1 - smoothstep(.052, .165, range));
    float shoulderFill = .28 * displayY * (1 - displayY) * (.73 - displayY);
    float openAir = smoothstep(.52, .83, scene.z) * smoothstep(.10, .25, key)
                  * (1 - max(max(blueAir, coolVeil), smoothstep(.075, .142, scene.x)));
    float planeTone = diffuseExposure * (1 - whitePoint) * shoulderFill;
    planeTone = lerp(planeTone, fieldFill, openAir * max(openGreen, warmEdge) * (1 - sharedCast));
    planeTone += (fillLight - shadow) * receiver;
    float skySupport = 1 - whitePoint;
    plane *= (1 - emitter) * smoothstep(.50, .76, scene.z) * skySupport;
    plane *= lerp(.44, .97, max(smoothstep(.14, .34, key), broadPlanes));
    tone = lerp(tone, planeTone, plane);
    // A bright environment becomes a broad source of indirect light.
    // Compress toward its white point on diffuse surfaces. Preserve an
    // actual contact shadow, and roll off toward the display ceiling.
    float softBox = diffuseExposure * smoothstep(.43, .65, key) * screenSupport
                  * smoothstep(.041, .116, surround.a) * soft * (1 - .88 * portrait)
                  * (1 - emitter) * (1 - openGreen) * visibility * skySupport;
    float diffuseReturn = shoulderFill
                        - .029 * smoothstep(.07, .29, range) * smoothstep(.48, .73, displayY)
                        - .019 * illumination.w;
    tone = lerp(tone, diffuseReturn, softBox);
    detail *= lerp(1, visibility, blend);
    // Separate medium-scale material relief from the fine texture band.
    // Require local texture on the receiver and agreement of two broader
    // brightness estimates. Avoid turning a single step into a second edge.
    // Frame::Padding.x carries textureRelief on the first v2 pass only.
    // Keeping the original frame layout preserves the v1 shader interface.
    if (Padding.x > 0) {
        float nearBase = .45 * b + .55 * ambient;
        float farBase = .74 * level + .26 * illumination.x;
        float baseAgreement = 1 - smoothstep(.027, .122, abs(nearBase - farBase));
        float slope = dot(abs(m - c), .25);
        float evidence = smoothstep(.004, .033, slope);
        float shapeWeight = evidence * smoothstep(.018, .071, light.a) * visibility
                          * (1 - .82 * portrait) * screenSupport * (1 - separate);
        float reliefBase = .79 * farBase + .21 * nearBase;
        float reliefContrast = clamp(.51 * field + .49 * b - reliefBase, -.118, .118);
        // A lit ridge stays on the same side of the local mean across
        // radii. A narrow alternating pattern reverses sign. Leave that
        // pattern to the native-resolution directional filter.
        float aligned = (field - reliefBase) * (b - reliefBase);
        float confidence = smoothstep(-.00008, .00062, aligned);
        detail += 1.04 * reliefContrast * shapeWeight * baseAgreement * confidence;
    }
    float tint = material.w * match * (1 - .7 * face);
    // Do not introduce a false hue on a neutral gradient or a white caption.
    float chroma = saturate(dot(abs(color - displayY), 7));
    tint *= chroma;
    reflected *= chroma;
    float2 colorShift = float2(tint + reflected.r, -tint + reflected.b) * support;
    colorShift += reliable * clamp(radiance.zw, -.014, .014) * chroma * resolved;
    colorShift += .047 * (projected.rb - received) * receiver * blend * visibility * (1 - separate);
    colorShift += (displayY - color.rb) * (.21 * brass * sheltered * materialEvidence * blend + .38 * core * emitter);
    colorShift += float2(.36, -.44) * bounce * materialEvidence * blend * chroma * (1 - contrast);
    float adapt = smoothstep(.13, .38, field) * (1 - smoothstep(.63, .91, field));
    float3 localCast = color - displayY;
    colorShift += resolved * surfaceMask * formMask * (.085 + .111 * adapt) *
                  clamp(-localCast.rb, -.13, .13) * (1 - deepColor) * (1 - .72 * gold);
    colorShift += resolved * surfaceMask * formMask * softSky * float2(-.013, .020)
                * smoothstep(.012, .037, light.g - light.b) * (1 - smoothstep(.33, .61, field));
    colorShift *= 1 - plane;
    // Recover the core and falloff of an existing reflected light from
    // the original input once per frame. Later passes share this profile.
    float4 spec = GlossProfile.SampleLevel(LinearClamp, uv, 0);
    // A broad highlight needs a well resolved profile. A lone sharp
    // pulse on top of a textured surface is likely an albedo change.
    float specShape = smoothstep(.03, .34, spec.z);
    // On a tinted surface under a diffuse sky, an albedo change is
    // much more common than a lamp reflection. Reserve the broad lobe
    // for a low-chroma return or a highlight with a resolved center.
    float specBase = (1 - smoothstep(.086, .19, chromatic)) *
                     (1 - smoothstep(.16, .49, illumination.y)) *
                     (1 - smoothstep(.032, .078, surround.a));
    float specMask = smoothstep(.36, .81, spec.y) * match * soft * visibility
                   * (1 - portrait) * (1 - emitter) * screenSupport
                   * smoothstep(.14, .34, field)
                   * lerp(1 - smoothstep(.014, .047, light.a), 1, specShape)
                   * lerp(specBase, 1, specShape)
                   * (1 - smoothstep(.68, .93, displayY));
    float specCorrection = clamp(1.33 * spec.x - .31 * max(0, tone), -.085, .128);
    tone += specMask * specCorrection;
    float curved = smoothstep(.041,.176,spec.w);
    float contrastSupport = (1 - smoothstep(.232,.414,key)) * smoothstep(.041,.154,displayY - key) * curved;
    float headroom = spec.z * lerp(.10 * smoothstep(.23,.57,material.x),
                                     .191 * smoothstep(.16,.438,max(material.x,field)),contrastSupport);
    float coreMask = soft * (1 - portrait) * (1 - emitter) * visibility * screenSupport
                   * (1 - smoothstep(.17, .50, illumination.y))
                   * (1 - smoothstep(.04, .14, abs(material.x - field))) * (1 - smoothstep(.81, .96, displayY));
    coreMask *= smoothstep(.075,.33,spec.y + (.32+.32*contrastSupport)*spec.z);
    // Localize the positive correction to the native crest. Do not
    // boost the skirt where the incoming light is already spread out.
    float crown = smoothstep(.055,.282,displayY - key) * smoothstep(.081,.49,spec.z);
    float crest = crown * contrastSupport * screenSupport * (1 - portrait) * visibility
                * (1 - smoothstep(.042,.125,spread)) * (1 - smoothstep(.17,.47,illumination.y))
                * (1 - smoothstep(.11,.24,range)) * (1 - smoothstep(.74,.925,displayY));
    tone += max(coreMask * smoothstep(.053,.36,spec.z),crest) * max(0,headroom - max(0,tone));
    colorShift -= .54 * specMask * specCorrection * clamp(localCast.rb, -.18, .18);
    float4 incomingLight = Incident.SampleLevel(LinearClamp, uv, 0);
    // Average the neighboring support rather than sharply switching
    // directional illumination at a single noisy pixel.
    float2 footprint = clamp(min(Extent.x, Extent.y) / 180, 1.5, 10) / Extent;
    float w0 = GlossProfile.SampleLevel(LinearClamp,uv + footprint,0).w;
    float w1 = GlossProfile.SampleLevel(LinearClamp,uv - footprint,0).w;
    float w2 = GlossProfile.SampleLevel(LinearClamp,uv + float2(footprint.x,-footprint.y),0).w;
    float w3 = GlossProfile.SampleLevel(LinearClamp,uv + float2(-footprint.x,footprint.y),0).w;
    float receiverSupport = (2*spec.w + w0 + w1 + w2 + w3) / 6;
    incomingLight.w *= smoothstep(.17, .63, receiverSupport) * smoothstep(.01,.32,spec.w);
    float directional = smoothstep(.34, .70, incomingLight.y) * smoothstep(.064, .209, incomingLight.z);
    float localLamp = directional * (1 - smoothstep(.21, .46, illumination.y))
                    * (1 - smoothstep(.35, .57, key)) * (1 - emitter)
                    * incomingLight.w * (1 - separate);
    float facing = clamp(incomingLight.x * 2.9, -1, 1);
    float pigmentContrast = length((paint.rg - paint.gb) - scene.xy);
    float distinct = smoothstep(.011, .039, pigmentContrast) * smoothstep(.036, .118, chromatic);
    float area = smoothstep(.003, .022, light.a) * smoothstep(.075, .28, displayY)
               * (1 - smoothstep(.64, .86, displayY));
    float relight = localLamp * area * soft * visibility * screenSupport * (1 - portrait) * distinct;
    // A common light cast across a whole material leaves less evidence
    // for a change of orientation than variation across a curved facet.
    float orientation = smoothstep(.001, .013, illumination.z);
    float contourMask = .36 + .64 * orientation;
    // Reject weak orientation estimates. A small color difference
    // alone on a nearly flat surface is ambiguous.
    relight *= contourMask * (1 - smoothstep(.074, .14, light.a))
             * smoothstep(.07, .32, abs(facing));
    tone += relight * (.235 * facing - .038 + .026 * spec.y * max(0, facing));
    colorShift -= relight * (.038 + .22 * max(0, facing)) * clamp(localCast.rb, -.12, .12);
    // Resolve the lower-resolution visibility and light-transfer estimates.
    float4 transported = Occlusion.SampleLevel(LinearClamp,uv,0);
    float consistent = 1 - smoothstep(.017,.064,abs(displayY-material.x));
    float eligible = soft * consistent * (1 - portrait) * (1 - emitter) * screenSupport;
    float directMask = (1 - smoothstep(.24,.39,key)) * (1 - smoothstep(.030,.079,surround.a));
    directMask *= smoothstep(.44,.81,scene.z);
    // Saturated pigments and repetitive graphics supply ambiguous light
    // cues. Avoid treating flat paint and dark decals as shadow receivers.
    float materialSignal = smoothstep(.0002,.0025,light.a) * (1 - smoothstep(.009,.021,light.a));
    float saturation = chromatic / (.070 + level);
    float diffuseResponse = 1 - smoothstep(.38,.79,saturation);
    directMask *= materialSignal * diffuseResponse;
    // Examine a broader patch before assuming the apparent shadow
    // is a lit receiver. A small display or decal in the neighborhood
    // is already handled by the existing local illumination pass.
    float dimArea = (1 - smoothstep(.19,.308,key)) * (1 - smoothstep(.023,.061,surround.a));
    directMask *= dimArea;
    float shadowSupport = smoothstep(.014,.044,displayY) * (1 - smoothstep(.24,.42,displayY));
    float attenuation = smoothstep(.30,.66,transported.z);
    // Suppress brightening where the two direct light estimates
    // agree on a shadow. Preserve indirect light on the lit side.
    float recovery = max(0,transported.x - transported.y * (1-attenuation)) * attenuation;
    // When the receiver is darker than both the environment and the
    // depth-guided estimate, its missing direct light is compatible
    // with a cast shadow. Scale that correction by receiver brightness
    // so two overlapping shadows cannot push a dark surface to black.
    float occludedBase = smoothstep(.004,.035,key - field)
                       * smoothstep(-.003,.018,illumination.x - field);
    float castSupport = attenuation * max(occludedBase,.76*smoothstep(.007,.035,transported.x));
    // Check the darker side of a continuous receiver. An isolated
    // occluder can carry the same local contrast as its cast shadow.
    float inShade = smoothstep(.003,.025,key - field) *
                    (1 - smoothstep(.013,.046,abs(field-level)));
    castSupport *= (.32 + .68 * inShade) * (1 - smoothstep(.008,.024,light.a));
    float budget = min(.106,.57*max(.052,field));
    float amount = max(0,min(lerp(.067,budget,castSupport),
                           (1.67 + 1.46*castSupport)*recovery) + min(0,tone)*.68);
    amount *= 1 - smoothstep(.123,.214+.045 * castSupport,level);
    float returned = max(0,min(.012,transported.y) - .53 * max(0,tone)) * (1 - attenuation);
    returned *= 1 - smoothstep(.0044,.011,light.a);
    float preserveFill = 1 - smoothstep(.036,.114,abs(illumination.x - displayY));
    float softEdge = smoothstep(.004,.026,abs(illumination.x - displayY));
    float shaped = smoothstep(.007,.034,key - field);
    float interior = max(max(softEdge,shaped),.87 * castSupport);
    float smoothReceiver = smoothstep(.00045,.0018,light.a) * (1 - smoothstep(.011,.028,light.a));
    float linkedShadow = castSupport * diffuseResponse * smoothReceiver * dimArea * inShade;
    directMask = max(directMask,linkedShadow * smoothstep(.42,.76,scene.z));
    tone += (returned * preserveFill - amount * interior) * eligible * shadowSupport * directMask;
    // A broad source can fill a shadow without local light bleeding across
    // the silhouette. Resolve local energy only on plausible receivers.
    float skyEnergy = smoothstep(.24,.65,illumination.y) * smoothstep(.053,.168,surround.a);
    float roomLight = smoothstep(.38,.68,key) * (1 - smoothstep(.67,.89,displayY));
    float neutralBase = 1 - smoothstep(.063,.19,range);
    float aperture = 1 - saturate(max(projected.a, illumination.w));
    float sheet = smoothstep(.27,.51,displayY) * (1 - smoothstep(.55,.73,displayY));
    // Favor gradual transitions on a continuous diffuse receiver. A
    // mottled canopy and a thin foreground edge can share the same tint.
    float diffuseArea = smoothstep(.29,.70,scene.z);
    float steady = 1 - smoothstep(.04,.115,abs(level-displayY));
    sheet *= (.24 + .76 * diffuseArea) * steady;
    float response = roomLight * neutralBase * sheet * skyEnergy * (1 - portrait) *
                     (1 - emitter) * soft * screenSupport * aperture;
    float seam = 0;
    [branch] if (response > .0005) {
        float4 patch = ResolveBounce(uv,color,displayY);
        float continuous = (1 - smoothstep(.012,.049,light.a)) *
                           (1 - smoothstep(.032,.108,abs(level-displayY)));
        float onPlane = smoothstep(.28,.84,patch.z);
        float quiet = 1 - smoothstep(.031,.105,abs(field-displayY));
        float matched = saturate(patch.y / max(.14,displayY));
        float confidence = patch.w * max(continuous * matched, .84 * quiet * onPlane);
        // Diffuse response varies continuously across a penumbra.
        // Discount ambiguous boundaries and the top of the tone curve.
        float ambientLoss = max(0,key-lerp(displayY,level,.45*continuous));
        float deficit = smoothstep(.018,.108,ambientLoss);
        float incidentLight = max(0,patch.x - .39 * patch.y);
        float scatter = .267 * ambientLoss * (.055*patch.w + .945*confidence);
        float diffuse = .103 * incidentLight * deficit * confidence;
        float localBounce = max(0,min(.071,scatter+diffuse) - .70*max(0,tone));
        seam = response * (1 - confidence);
        tone += response * quiet * localBounce;
    }

    // Model the loss of local color contrast under indirect illumination.
    // Use the original light map to estimate the shared illumination cast
    // and separate it from the color of the visible surface.
    float2 castRB = float2(scene.x, -scene.y) + dot(scene.xy,float2(-.2126,.0722));
    float2 nearRB = light.rb - level;
    float2 broadRB = lerp(nearRB,castRB,.77);
    float2 pigment = color.rb - displayY;
    float2 localExcess = pigment - broadRB;
    float scatterSupport = smoothstep(.005,.041,range) * smoothstep(.014,.092,displayY)
                         * (1 - smoothstep(.774,.976,displayY));
    float surrounding = max(smoothstep(.002,.027,light.a),smoothstep(.028,.111,surround.a));
    float overexposed = smoothstep(.20,.47,range) * (1-smoothstep(.22,.55,displayY));
    float scatterColor = scatterSupport * surrounding * screenSupport * (1 - .74 * overexposed)
                       * (1 - .56 * portrait) * (1 - .94 * emitter);
    // Thin strongly colored lights and saturated pigments are weak
    // evidence of the irradiance reaching nearby materials. Bound the
    // color change also on a flat sky or a uniformly painted surface.
    float radiant = smoothstep(.65,1.45,cast / (.081 + level));
    float neon = smoothstep(.18,.37,cast) * (1 - smoothstep(.16,.42,key));
    float blendColor = 1 - max(radiant,neon);
    float localTint = smoothstep(.02,.107,cast);
    float diffuseTint = 1 - smoothstep(.54,.90,scene.z);
    scatterColor *= (.12 + .88 * blendColor) * lerp(.33,1,localTint)
                  * lerp(.38,1,diffuseTint) * (1 - .58 * smoothstep(.12,.29,abs(level-displayY)));
    // A common tint is a property of the scene light. Retain it when
    // nearby materials all carry that same color under a dim illuminant.
    float common = saturate(dot(broadRB,pigment) / (.0009 + dot(pigment,pigment)));
    float illuminantTint = smoothstep(.018,.093,length(broadRB)) * (1 - smoothstep(.16,.38,key));
    scatterColor *= 1 - .74 * illuminantTint * common;
    float2 indirectColor = -.181 * localExcess - .065 * pigment;
    // Keep pigment identity where the neighborhood is a different material.
    float budgetRB = min(.052,.24 * range);
    indirectColor = clamp(indirectColor,-budgetRB,budgetRB);
    colorShift += scatterColor * (indirectColor - .63 * colorShift);

// Sample the field of incident light at two broad radii. A locally
    // bright reflector can sit in shadow relative to a much larger source.
    // Keep a common lighting cast distinct from the surface pigment.
    float2 envStep = float2(.125,.174);
    float4 skyField = Surround.SampleLevel(LinearClamp,uv+envStep,0)
                    + Surround.SampleLevel(LinearClamp,uv-envStep,0)
                    + Surround.SampleLevel(LinearClamp,uv+envStep*float2(-1,1),0)
                    + Surround.SampleLevel(LinearClamp,uv+envStep*float2(1,-1),0);
    float envY = .25 * skyField.y;
    float envDev = .25 * skyField.w;
    float veilMask = smoothstep(.072,.25,illumination.y) * (1 - portrait) * screenSupport;
    float castAgreement = 1 - smoothstep(.064,.188,length(localHue-scene.xy));
    float distantLight = smoothstep(.52,.75,displayY) * smoothstep(.37,.61,envY)
                       * (1 - smoothstep(.014,.050,spread)) * (1 - smoothstep(.30,.43,range));
    // Require a common illuminant across the field, with a stationary
    // hue even on the brighter side. A single colored face is ambiguous.
    float sharedHue = smoothstep(.025,.106,length(scene.xy)) * castAgreement;
    float softCeiling = smoothstep(.69,.84,key) * (1 - smoothstep(.08,.19,range));
    float hueSource = smoothstep(.52,.73,displayY) * smoothstep(.32,.56,key)
                    * (1 - smoothstep(.012,.044,spread)) * (1 - smoothstep(.265,.472,range));
    float hazeField = max(softCeiling * distantLight, sharedHue * hueSource) * veilMask;
    // Avoid projecting a dark border from a neighboring shaded object.
    float localSource = max(.14 * softCeiling,sharedHue * smoothstep(.028,.124,envDev));
    tone -= .98 * hazeField * sqrt(saturate(localSource)) * min(tone,0);
    // A neutral, shaded diffuse surface can be lit indirectly even if
    // a nearby dark object occupies the local light grid. Do not spread
    // that return into the shadow of a foreground blocker.
    float localBase = lerp(level,illumination.x,.68);
    float localGround = 1 - smoothstep(.04,.124,abs(field-localBase));
    float quietGround = smoothstep(.004,.017,light.a) * (1 - smoothstep(.046,.132,light.a));
    float illuminationSpan = smoothstep(.032,.122,envDev) * smoothstep(.20,.46,envY);
    float openLight = max(smoothstep(.048,.23,illumination.y),illuminationSpan);
    float groundBand = smoothstep(.091,.227,localBase) * (1 - smoothstep(.32,.51,localBase));
    float grayGround = 1 - smoothstep(.035,.143,range);
    float fillArea = openLight * soft * groundBand * grayGround * localGround * screenSupport
                   * visibility * aperture * (1 - portrait) * (1 - emitter) * (1 - specShape);
    float sharedRoom = 1 - smoothstep(.073,.192,max(abs(scene.x),abs(scene.y)));
    float diffuseRoom = smoothstep(.049,.15,envDev) * smoothstep(.18,.39,envY);
    float texturedArea = quietGround * diffuseRoom * (1 - smoothstep(.54,.79,envY));
    float litGround = smoothstep(.48,.73,envY) * smoothstep(.065,.186,surround.a)
                    * (1 - smoothstep(.034,.10,light.a)) * smoothstep(.32,.74,scene.z);
    // A bright fringe next to dark foliage does not establish an
    // incident field. Check if the visible light has a consistent
    // cast or the exposure is high over a wide solid angle.
    float coloredLight = smoothstep(.037,.098,length(scene.xy));
    float neutralSky = smoothstep(.50,.72,envY) * smoothstep(.28,.73,scene.z);
    float openSurface = neutralSky * smoothstep(.31,.55,localBase) *
                        (1 - smoothstep(.026,.067,light.a));
    float colorFill = max(coloredLight * texturedArea,openSurface);
    fillArea *= sharedRoom * max(colorFill,litGround * smoothstep(.29,.495,localBase));
    tone += fillArea * max(0, min(.057,.203*localBase) - .65*max(0,tone));
    // Compress a return above the surround exposure. Bright areas in a
    // large soft source keep their luminance, as do sharp specular peaks.
    float aboveBase = displayY - lerp(envY,key,.44);
    float pigmentReturn = smoothstep(.135,.297,length(localHue-scene.xy)) * smoothstep(.26,.51,displayY);
    float diffusePeak = smoothstep(.148,.356,aboveBase) * smoothstep(.265,.568,displayY);
    float narrowField = smoothstep(.042,.124,envDev) * smoothstep(.13,.319,envY);
    float reflectionWeight = 1 - max(specShape,smoothstep(.023,.089,spec.x));
    float recoverLight = max(diffusePeak,pigmentReturn * smoothstep(.047,.221,aboveBase));
    // High values under saturated light are not necessarily bright
    // pigment. Compare the observed hue with the mean illumination.
    float pigmentConfidence = smoothstep(.074,.225,range) * (1-smoothstep(.091,.197,abs(scene.y)));
    // A pale painted object can retain high luminance under a light
    // of a different color. Estimate the fraction of the return that
    // is uncolored. Only the chromatic part supplies evidence for
    // compression, with greater confidence under a matching illuminant.
    float purity = range / max(.01,max(color.r,max(color.g,color.b)));
    float castExtent = length(scene.xy);
    float sharedLight = dot(scene.xy,localHue) * rsqrt(.0001 + dot(localHue,localHue));
    float castMatch = smoothstep(.022,.081,sharedLight) * smoothstep(.026,.10,castExtent);
    // The uncolored fraction of a bright highlight grows near
    // the white point. Saturation on that shoulder is unreliable.
    float brightPaint = smoothstep(.52,.79,displayY);
    float diffuseFraction = smoothstep(.34+.163*brightPaint,.72,purity);
    float independentTint = smoothstep(.017,.103,length(localHue - scene.xy)) *
                            (1 - smoothstep(.34,.67,purity));
    float pigmentShare = diffuseFraction * (.14 + .86*castMatch);
    float localShare = independentTint * smoothstep(.047,.165,surround.a) *
                       smoothstep(.013,.053,light.a);
    float bodyShare = (1 - smoothstep(.564,.756,displayY)) *
                      (1 - smoothstep(.27,.49,purity));
    pigmentConfidence *= saturate(pigmentShare + bodyShare * localShare);
    float neutralConfidence = (1 - smoothstep(.020,.082,range)) * (1 - smoothstep(.29,.48,envY));
    float materialContrast = max(pigmentConfidence, .44*neutralConfidence) *
                             (1 - smoothstep(.15,.37,scene.w)) * (1 - smoothstep(.63,.81,key));
    // Intense color under sparse, dim illumination is consistent with
    // a display or an emissive bar rather than a diffuse reflector.
    float peakSignal = smoothstep(.34,.59,displayY) * smoothstep(.16,.39,envY);
    float pigmentLight = smoothstep(.24,.45,displayY) * (1 - smoothstep(.20,.42,range));
    float returnMask = max(peakSignal,pigmentLight) * materialContrast * recoverLight * narrowField * reflectionWeight * (1 - portrait)
                     * (1 - smoothstep(.78,.974,displayY)) * (1 - emitter)
                     * (1 - smoothstep(.067,.192,spread)) * screenSupport * (1 - hazeField);
    tone -= (1-.76*grain)*returnMask * max(0,.135 + .80*min(0,tone));

// Approximate a dichromatic body / highlight split under indirect
    // light. A broad colored return is substrate. A narrow brighter and
    // less saturated return can be the reflection of the illuminant.
    float bodyWarmth = min(paint.r-paint.g,paint.g-paint.b);
    float bronze = smoothstep(.012,.048,bodyWarmth) *
                   smoothstep(.18,.43,(paint.r-paint.b) / (.064+level));
    float sourceTint = smoothstep(.009,.055,surround.x) * (1-smoothstep(.12,.228,surround.x));
    float litTrim = smoothstep(.009,.058,light.a) * smoothstep(.092,.205,key);
    float inRoom = (1 - smoothstep(.306,.509,key)) * (1 - smoothstep(.088,.37,illumination.y));
    float substrate = smoothstep(.015,.074,min(color.r-color.g,color.g-color.b))
                    * (1 - smoothstep(.60,.87,displayY));
    float accepts = (1-portrait) * (1-emitter) * screenSupport * visibility;
    // Reject a uniform warm illuminant. The substrate must carry
    // pigment in excess of the surrounding illumination.
    float ambientColor = max(0,scene.x + scene.y);
    float distinctMaterial = smoothstep(.009,.109,paint.r-paint.b-.86*ambientColor);
    float lightCast = 1-smoothstep(.066,.157,ambientColor);
    // Determine the diffuse contribution from the local illuminant.
    // A cluster of face detections also rejects the response on skin.
    float faceArea = max(portrait, smoothstep(.16,.53,coverage) * saturate(1.43*face));
    float density = (1 - faceArea) * (1 - smoothstep(.108,.215,abs(scene.y)));
    float denseMaterial = density * sourceTint * inRoom * accepts * (1-smoothstep(.53,.87,scene.z))
                        * lightCast * (1-smoothstep(.08,.24,abs(scene.x-scene.y)));
    float returnedColor = smoothstep(.16,.361,displayY) * (.41+.59*litTrim);
    float body = denseMaterial * returnedColor * substrate * (.43+.57*bronze) * distinctMaterial;
    float highlightShare = smoothstep(.019,.091,field-level) *
                           (1-smoothstep(.18,.61,range/(.03+displayY)));
    tone -= body * (.128-.104*highlightShare) * (1-smoothstep(.074,.126,-tone));
    float retained = smoothstep(.12,.316,key) * (1-smoothstep(.49,.71,displayY));
    tone += denseMaterial * litTrim * highlightShare * retained * .051;
    // A dimly lit rough material can still carry fine normal variation.
    // Keep relief separate from exposure and use the measured direction.
    float coherentBody = smoothstep(.014,.049,paint.r-paint.b) *
                         (1-smoothstep(.24,.423,chromatic));
    float rimBand = saturate(1-smoothstep(.046,.172,abs(level-field)));
    float indirectDetail = (1-smoothstep(.30,.49,level)) * smoothstep(.078,.207,level) *
                           smoothstep(.006,.026,light.a) * rimBand * soft;
    float shapeLight = clamp((field-b)*.60 + (b-ambient)*.36,-.078,.078);
    detail += denseMaterial * indirectDetail * coherentBody * shapeLight * (Padding.x>0 ? .92 : .33);

    // Under a broad, dim light, part of the color of a bright object
    // comes from diffuse illumination. Estimate that part separately
    // from the narrow specular return and from direct emissive pixels.
    float surroundings = .26*envY + .39*key + .35*illumination.x;
    float incidentSpread = smoothstep(.024,.113,envDev + .21*surround.a);
    float lightDeficit = smoothstep(.022,.137,field-surroundings);
    float mutedRoom = (1-smoothstep(.27,.53,surroundings)) *
                      smoothstep(.041,.146,surroundings);
    float2 castDelta = localHue - scene.xy;
    float colorIsolation = smoothstep(.045,.187,length(castDelta));
    float reflectivity = smoothstep(.014,.094,field-level) * smoothstep(.18,.61,spec.z+spec.y);
    float rawSurface = screenSupport * (1-saturate(1.25*face)) * (1-portrait) *
                       (1-emitter) * (1-reflectivity) * smoothstep(.093,.32,displayY) *
                       (1-smoothstep(.68,.85,displayY)) * soft;
    float receiverContinuity = (1-smoothstep(.057,.159,abs(displayY-field))) *
                               (1-smoothstep(.090,.204,abs(field-level)));
    float adaptive = rawSurface * mutedRoom * colorIsolation * receiverContinuity * incidentSpread *
                     smoothstep(.006,.032,light.a) * (1-smoothstep(.078,.17,light.a));
    float matteTint = smoothstep(.098,.194,range) * (1-smoothstep(.32,.61,range));
    float illuminationMatch = 1-smoothstep(.040,.13,abs(scene.x)+abs(scene.y));
    float matteSupport = (1-smoothstep(.014,.064,light.a)) * (1-smoothstep(.01,.073,abs(surround.x)));
    float lostLight = adaptive * lightDeficit * illuminationMatch * matteSupport * matteTint;
    float pigmentBudget = min(.090,.30*displayY);
    float scatterLoss = min(pigmentBudget, .41*max(0,field-surroundings-.019));
    tone -= lostLight * max(0, scatterLoss + .82*min(tone,0));
    float2 removeTint = clamp(pigment-castRB,-.25,.25);
    colorShift -= .128 * lostLight * removeTint;
    // The darkest portion of a fold often sees neither the key light
    // nor its broad return. A smooth continuous surface and an intensity
    // deficit at two radii distinguish it from a painted dark stripe.
    float recessLight = smoothstep(.007,.052,level-field)*smoothstep(.011,.081,illumination.x-field);
    float cavityEvidence = smoothstep(.003,.021,light.a)*(1-smoothstep(.032,.124,light.a));
    float interiorShade = smoothstep(.039,.135,field)*(1-smoothstep(.24,.46,field));
    float sunScreen = max(smoothstep(.18,.51,illumination.y),
                          smoothstep(.103,.218,envDev)*smoothstep(.22,.57,envY));
    float reliefSupport = sunScreen * (1-smoothstep(.064,.163,range));
    float loss = reliefSupport * cavityEvidence * recessLight * interiorShade * screenSupport * (1-portrait) *
                 soft * (1-smoothstep(.076,.17,abs(displayY-field))) * (1-emitter);
    // A locally dark patch on a brightly illuminated plane may be
    // pigment. Suppress the additional darkening when there is no
    // blocker and the patch sees a large solid angle of indirect light.
    float openPatch = smoothstep(.42,.72,envY) * smoothstep(.35,.58,key);
    float unblocked = 1 - smoothstep(.016,.18,max(projected.a,illumination.w));
    loss *= 1-openPatch*unblocked;
    float absorptionDepth = saturate(max(8*transported.x,illumination.w));
    tone -= loss * (.042+.040*absorptionDepth) * (1-smoothstep(.012,.068,-tone));

    // Split the neutral return of a light from colored body reflectance.
    // Under a dim illuminant the colored component loses energy quickly
    // while small specular returns keep the color of the source.
    float bodyRatio = range / max(.12,max(color.r,max(color.g,color.b)));
    float materialDensity = smoothstep(.34,.66,bodyRatio) * smoothstep(.079,.174,range);
    float roomDensity = 1 - smoothstep(.24,.405,.53*key+.47*envY);
    float clearLight = smoothstep(.054,.151,envY) * (1-smoothstep(.11,.28,castExtent));
    float planeMatch = 1-smoothstep(.086,.194,abs(displayY-level));
    float crestReturn = smoothstep(.019,.112,displayY-max(b,field)) * smoothstep(.006,.058,displayY-a);
    float shinyRim = max(crestReturn, smoothstep(.11,.72,spec.z)*smoothstep(.047,.153,displayY-level));
    float baseEvidence = max(smoothstep(.003,.027,light.a), smoothstep(.031,.076,surround.a));
    float bodyWeight = materialDensity * roomDensity * clearLight * screenSupport *
                       (1-faceArea) * (1-emitter) * soft * (1-shinyRim) *
                       baseEvidence * (.30+.70*planeMatch) * smoothstep(.13,.28,field) *
                       (1-smoothstep(.65,.78,field));
    // Reject emissive paint and surfaces whose color already agrees
    // with the illumination. Keep a neutral glint on a tinted surface.
    float colorReturn = smoothstep(.051,.19,length(localHue-scene.xy));
    float hueDistance = smoothstep(.029,.109,abs(scene.x)+abs(scene.y));
    float castDivergence = 1-smoothstep(.027,.095,abs(surround.x-scene.x));
    float diffuseConfidence = (1-hueDistance) * (.35+.65*castDivergence);
    float diffuseBody = diffuseConfidence * bodyWeight * colorReturn * (1-smoothstep(.68,.89,bodyRatio));
    float diffuseTarget = min(.081,.217*field);
    tone -= diffuseBody * max(0,diffuseTarget+.77*min(tone,0));
    // Under diffuse lighting the indirect component carries the
    // ambient chroma. Suppress saturation only away from the illuminant.
    colorShift -= diffuseBody * .050 * clamp(pigment-castRB,-.21,.21);
    // A strong signed diffuse correction may exceed the ordinary
    // shoulder limit on a saturated material. Release that headroom
    // only if its neighbors and the ambient estimate agree.
    float densitySupport = smoothstep(.049,.43,denseMaterial) * materialDensity *
                           smoothstep(.099,.204,-tone) * (1-shinyRim);
    // A diffuse surface shares some of the incident field. Retain a
    // neutral bounce under a colored source and let the underlying
    // pigment carry the loss of light in sheltered regions.
    float indoor = denseMaterial * smoothstep(.102,.218,envY) *
                   (1-smoothstep(.31,.48,envY)) * (1-smoothstep(.21,.60,illumination.y));
    float albedoDensity = smoothstep(.19,.49,bodyRatio) * smoothstep(.031,.125,range);
    float directReturn = max(highlightShare,shinyRim);
    float substrateLoss = indoor * albedoDensity * smoothstep(.051,.16,range) * (1-directReturn) * (1-faceArea) *
                          smoothstep(.13,.32,displayY) * (1-smoothstep(.6,.86,displayY));
    float localIllumination = .43*envY+.57*key;
    float returnExcess = smoothstep(.028,.146,displayY-localIllumination);
    float pigmentCue = smoothstep(.08,.184,range) * smoothstep(.14,.28,displayY);
    returnExcess *= .36+.64*pigmentCue;
    float localContrasts = smoothstep(.017,.057,light.a) * smoothstep(.019,.074,surround.a);
    float diffuseAgreementBody = smoothstep(.009,.076,-tone) * smoothstep(.026,.132,envDev);
    substrateLoss *= returnExcess * (.22+.78*max(localContrasts,diffuseAgreementBody));
    float diffuseLoss = min(.136,.385*displayY);
    substrateLoss *= .44+.56*smoothstep(.017,.113,-tone);
    substrateLoss += indoor * (1-shinyRim) * smoothstep(.27,.45,displayY) *
                     smoothstep(.031,.126,-tone) * pigmentCue * (1-faceArea) * .74;
    tone -= substrateLoss * max(0,diffuseLoss + .33*min(0,tone));
    float bounceReceiver = indoor * (1-smoothstep(.018,.075,range)) * (1-faceArea) *
                           smoothstep(.064,.165,displayY) * (1-smoothstep(.34,.52,displayY));
    float broadReturn = smoothstep(.094,.29,key) * (1-attenuation) * aperture * soft;
    // Occluded flat surfaces are often painted with a dark albedo.
    // Add indirect light only if both the local irradiance and the
    // neighboring receiver already indicate a positive response.
    float diffuseAgreement = smoothstep(.005,.023,tone) * smoothstep(.035,.122,envDev);
    float reflectedKey = smoothstep(.16,.33,key) * (1-smoothstep(.050,.15,surround.a));
    tone += bounceReceiver * broadReturn * diffuseAgreement * reflectedKey * max(0,.048-.32*max(0,tone));
    float bodyLimit = .132 + .120*densitySupport * smoothstep(.14,.39,displayY);
    // A transmissive canopy filters broad sky illumination.
    // Darken its underside and return only indirect light to the edge.
    float canopy = smoothstep(.003,.036,color.g-color.r) * smoothstep(.001,.036,color.g-color.b);
    float canopySky = smoothstep(.06,.34,illumination.y) * smoothstep(.33,.66,scene.z);
    float denseLeaf = smoothstep(.065,.26,displayY) * (1-smoothstep(.40,.73,displayY));
    float beneath = canopy * canopySky * denseLeaf * (1-faceArea) * soft * screenSupport;
    // Uniform paint may share the canopy tint. Require local
    // variation and spatially mixed visibility of the sky.
    float brokenSky = smoothstep(.009,.039,light.a) * smoothstep(.045,.16,surround.a);
    float canopyGrain = smoothstep(.0017,.013,spread) * (1-smoothstep(.085,.205,spread));
    float skyGap = smoothstep(.015,.066,envDev);
    float mixedCover = smoothstep(.04,.15,surround.a) * smoothstep(.004,.021,light.a);
    beneath *= skyGap * mixedCover * max(brokenSky,.90*canopyGrain);
    float planeLoss = smoothstep(.009,.048,level-field) * smoothstep(.016,.18,illumination.w);
    tone -= beneath * (.021+.041*planeLoss);
    colorShift -= .193*beneath*clamp(color.rb-displayY,-.08,.08);
    // Split the extended illuminant from the brightest diffuse returns.
    // Keep the specular peak and the black floor. A dim rough receiver can
    // take diffuse light from the rest of the visible hemisphere, whereas
    // isolated bright paint under a low key retains less of that return.
    [branch] if (!Hdr) {
        float peak=max(0,displayY-lerp(key,envY,.46));
        float exposure=.31*envY+.46*key+.23*illumination.x;
        float variation=smoothstep(.039,.136,envDev+.29*surround.w);
        float close=smoothstep(.005,.032,light.a)*(1-smoothstep(.104,.208,light.a));
        float activityGate=(1-faceArea)*(1-emitter)*soft*screenSupport*variation;
        float returnGate=activityGate*(1-smoothstep(.026,.096,abs(displayY-field)));
        float softKey=smoothstep(.034,.16,exposure)*(1-smoothstep(.325,.54,exposure));
        float diffuseRise=smoothstep(.063,.258,peak)*smoothstep(.228,.533,displayY);
        float rolled=1-smoothstep(.690,.883,displayY);
        float crest=smoothstep(.024,.12,displayY-level)*smoothstep(.19,.57,spec.y+spec.z);
        float matteShape=1-saturate(max(crest,.75*specShape));
        float high=returnGate*softKey*diffuseRise*rolled*matteShape*close;
        float loss=min(.112,.34*peak);
        // Back off under a strong common light cast and on isolated peaks.
        float broadColor=smoothstep(.017,.063,length(scene.xy));
        high*=1-.76*broadColor*(1-smoothstep(.05,.22,range));
        high*=smoothstep(.060,.152,field);
        high*=1-smoothstep(.134,.260,range);
        tone-=.72*high*max(0,loss+.71*min(0,tone));
        float excess=max(0,exposure-displayY);
        float lo=smoothstep(.058,.133,displayY)*(1-smoothstep(.21,.33,displayY));
        float broadSource=smoothstep(.041,.218,excess)*smoothstep(.12,.34,envY);
        float chromaLimit=1-smoothstep(.05,.16,range);
        float cavityGuard=(1-smoothstep(.025,.137,illumination.w))*(1-saturate(projected.a));
        float scatter=returnGate*lo*broadSource*chromaLimit*cavityGuard*close;
        float fill=min(.051,.27*excess);
        float sourceArea=smoothstep(.22,.52,key)*smoothstep(.08,.34,illumination.y);
        scatter*=.08+.92*sourceArea;
        tone+=.68*scatter*max(0,fill-max(0,tone));
    }
    // The first spatial pass consumes the stable deficit from the
    // unmodified light field. Repeated passes do not deepen it again.
    [branch] if (!Hdr) {
        float4 f=Transfer.SampleLevel(LinearClamp,uv,0);
        float distanceY=abs(dot(f.rgb,LumaWeights)-displayY);
        float continuity=1-smoothstep(.012,.041,distanceY);
        float pigmentFit=1-smoothstep(.026,.094,length(f.rgb-color));
        // Broad, featureless highlights and sky are poor receivers.
        float roughEvidence=smoothstep(.0012,.0073,light.a);
        float sky=1-smoothstep(.508,.714,displayY);
        // Preserve existing indirect light in low-exposure receivers.
        // Reject strong gloss and deep shadows with no reliable key.
        float body=smoothstep(.337,.436,displayY)*max(sky,.18*roughEvidence);
        body*=1-smoothstep(.094,.160,range);
        body*=1-smoothstep(.68,.86,displayY);
        float selection=(1-faceArea)*soft*continuity*body*(1-seam)*pigmentFit;
        // A validated, stable receiver can carry the same light across
        // fine changes of pigment. Never step past a hard discontinuity.
        float target=min(.161,3.14*f.w);
        float observed=dot(f.rgb,LumaWeights);
        float confidence=smoothstep(.018,.052,f.w);
        float extra=0;
        if (!accumulate) {
            float priorLoss=max(0,observed-displayY);
            // Do not extend the shadow to a receiver that did not
            // already carry the first pass, or to a changed pigment.
            float exposed=smoothstep(.013,.053,priorLoss);
            float remaining=clamp(1.66*f.w-priorLoss,0,.074);
            extra=confidence*exposed*min(.082,2.6*remaining);
            distanceY=abs(displayY-(observed-min(.072,1.36*f.w)));
            float2 diff=(f.rb-observed)/(.1+observed)-(color.rb-displayY)/(.1+displayY);
            pigmentFit=1-smoothstep(.017,.052,length(diff));
            continuity=1-smoothstep(.018,.046,distanceY);
            selection=(1-faceArea)*soft*body*(1-seam)*pigmentFit*continuity;
            target=extra;
        }
        bodyLimit=max(bodyLimit,.132+.026*selection*confidence);
        float weave=smoothstep(.004,.013,light.a)*smoothstep(.029,.054,f.w);
        selection=lerp(selection,(1-faceArea)*soft*body*(1-seam)*pigmentFit*
                       (1-smoothstep(.012,.046,distanceY)),.56*weave);
        tone-=max(0,target+min(0,tone))*selection;
    }
    [branch] if (!Hdr) {
        float4 indirect=indirectField;
        float distanceY=abs(indirect.x-displayY);
        float receiverFit=1-smoothstep(.027,.087,distanceY);
        receiverFit*=1-smoothstep(.039,.119,abs(indirect.y-(color.r-color.b)));
        float diffuse=(1-faceArea)*(1-emitter)*(1-seam)*soft*screenSupport;
        diffuse*=1-smoothstep(.093,.226,range);
        float exchangeGain=indirect.a*receiverFit*diffuse;
        tone+=exchangeGain;

    }
    // Compensate the diffuse component beneath a broad illuminant. A
    // continuous return should keep its strength as the camera pans.
    // Use the ambient estimate for the illuminant, the receiver itself
    // for its color and the depth trace only for the shadow fraction.
    [branch] if (!Hdr) {
        float daylight=smoothstep(.318,.526,.67*envY+.33*key)*smoothstep(.138,.438,illumination.y);
        float envelope=smoothstep(.473,.711,scene.z)*(1-smoothstep(.076,.183,light.a));
        float bodySupport=smoothstep(.259,.421,field)*(1-smoothstep(.610,.806,field));
        float receiver=screenSupport*soft*(1-faceArea)*(1-emitter)*bodySupport;
        float2 hue=lerp(light.rg-light.gb,localHue,.76)-.16*scene.xy;
        float absorption=smoothstep(.022,.11,hue.x)*smoothstep(.005,.055,hue.y);
        float bilateral=1-smoothstep(.044,.134,abs(level-field));
        // Keep brightly exposed crests distinct from the diffuse body.
        float crest=smoothstep(.019,.077,field-.64*level-.36*envY);
        float confidence=daylight*envelope*receiver*bilateral*(1-sharedCast);
        float weight=confidence*absorption*(1-.74*crest);
        float cavity=saturate(max(projected.a,illumination.w));
        float loss=min(.053,.104*field)+.014*cavity;
        tone-=weight*max(0,loss+.68*min(0,tone));
        colorShift-=.114*weight*(color.rb-displayY);
    }
    // Around a dim, mixed light the diffuse tail tends towards the
    // ambient color. Separate the broad exposure response from detail
    // on the foreground material. Keep a specular or emissive peak.
    [branch] if (!Hdr) {
        float indoor=smoothstep(.059,.167,envY)*(1-smoothstep(.319,.462,envY));
        float varying=smoothstep(.054,.152,envDev+.19*surround.a);
        float body=smoothstep(.095,.184,field)*(1-smoothstep(.56,.76,field));
        float colors=smoothstep(.022,.11,chromatic)*(1-smoothstep(.36,.56,chromatic));
        float clarity=smoothstep(.002,.020,light.a)*(1-smoothstep(.095,.232,light.a));
        float front=1-smoothstep(.014,.139,abs(level-field));
        float mixedLight=1-smoothstep(.52,.80,scene.z);
        float supports=indoor*varying*body*screenSupport*clarity*front*mixedLight;
        float spec=max(highlightShare,smoothstep(.057,.165,field-level));
        float visible=soft*(1-emitter)*(1-spec)*(1-smoothstep(.34,.63,illumination.y));
        float keyLevel=.61*envY+.39*key;
        float anchor=clamp(.96*keyLevel,.118,.315);
        float pivot=lerp(anchor,.247,.68);
        float exposure=.60*field+.40*level;
        float diffuse=clamp((pivot-exposure)*.29,-.072,.029);
        float illuminated=1-smoothstep(.035,.13,abs(scene.x)+abs(scene.y));
        float pigment=(.33+.67*colors)*(.22+.78*illuminated);
        float weight=visible*supports*pigment*(1-smoothstep(.6,.91,bodyRatio));
        float faceGuard=ProtectFaces ? 1-faceArea : 1-.64*faceArea;
        float fill=(1-saturate(illumination.w*3))*smoothstep(.040,.174,key);
        float target=min(0,diffuse)+max(0,diffuse)*fill;
        float overlap=saturate(max(0,target*tone)/(.00003+target*target));
        tone+=faceGuard*weight*target*(1-.91*overlap);
    }
    // Reproject a lighting coefficient, never the displayed image or its
    // fine texture. Later passes keep their own illumination correction.
    [branch] if (accumulate && HasHistory && HasMotion && Stats[CutIndex] == 0) {
        float4 flow = Motion.SampleLevel(LinearClamp, float3(uv * GuideScale, 1), 0);
        float2 prev = uv + flow.xy * InverseFrame;
        float2 prior = PriorTone.SampleLevel(LinearClamp, prev, 0);
        float weight = .86 * (1 - seam) * saturate(flow.z) * (1 - smoothstep(.096, .54, flow.w));
        weight *= (1 - smoothstep(.019, .095, abs(prior.x - displayY)));
        weight *= (1 - smoothstep(.030, .084, abs(prior.y - tone))) * (1 - portrait);
        [branch] if (HasDepth) weight *= 1 - saturate(RelativeDepth.SampleLevel(LinearClamp, uv * GuideScale, 0).z);
        if (all(prev >= 0) && all(prev <= 1))
            tone += weight * clamp(prior.y - tone, -.025, .025) * soft;
    }
    estimate = float2(displayY, tone);
    [branch] if (!Hdr) {
        float receiverFit=1-smoothstep(.037,.119,abs(indirectField.x-displayY));
        // The modulation field is already time-filtered and has its own
        // cut rejection. Convert to a luma lift plus an equal-luma tint.
        float4 lightResponse=Modulation.SampleLevel(LinearClamp,uv,0);
        float3 returnLight=lightResponse.rgb;
        float directWeight=lightResponse.a*receiverFit*(1-emitter);
        if (ProtectFaces) directWeight*=1-faceArea;
        float shadeLoss=max(0,-tone);
        tone+=directWeight*(accumulate?.78:.96)*min(.083,shadeLoss);
        colorShift*=1-.63*directWeight;
        float modulationY=dot(returnLight,LumaWeights);
        float protect=ProtectFaces ? faceArea : 0;
        float receive=(1-protect)*(1-emitter)*(1-seam)*soft*receiverFit;
        float part=receive*(1-smoothstep(.02,.08,abs(tone)))*(accumulate?1.35:.21);
        tone+=part*modulationY;
        colorShift+=part*(returnLight.rb-modulationY*color.rb/max(displayY,.055));
    }
    return clamp(float4(detail * support, tone + .14 * local.y * support, colorShift),
                 -float4(.03, bodyLimit, .048, .048), float4(.03, .132, .048, .048)) * edge;
}

float4 ShadeV2(float2 uv, bool accumulate, out float2 estimate) {
    float2 p = uv * Extent;
    float3 color = SampleColor(p);
    float c = Luma(color);
    if (Hdr) color = sqrt(saturate(color / (1 + max(color, 0))));
    float displayY = dot(color, LumaWeights);
    float4 n = Cross(p, 1);
    float spread = Spread(c, n);
    estimate = float2(displayY, 0);
    float4 result = 0;
    [branch] if (spread < .30)
        result = InferSurface(uv, color, c, displayY, n, spread, accumulate, estimate);
    return result;
}

float4 InferV2(float4 position : SV_Position, float2 uv : TEXCOORD0,
               out float2 estimate : SV_Target1) : SV_Target0 {
    return ShadeV2(uv, true, estimate);
}

float4 RefineV2(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float2 unused;
    return ShadeV2(uv, false, unused);
}

// The network observes opposite samples at two radii on the native
// grid. Reduce the pairs before inference to avoid choosing a discrete
// orientation as the camera pans. A painted step has weight on one side
// of a pair, whereas light on a convex ridge falls off on both sides.
void FacetRing(float2 p, float2 pigment, float y, float radius, out float4 shape, out float3 edge) {
    float2 hue = 0;
    float deviation = 0;
    float2 peak = -2;
    float2 mean = 0;
    float across = 0;
    [unroll] for (int i=0; i<4; ++i) {
        float2 axis = i==0 ? float2(1,0) : i==1 ? float2(0,1) : i==2 ? float2(1,1) : float2(1,-1);
        float3 a = SampleColor(p + axis*radius);
        float3 b = SampleColor(p - axis*radius);
        float x = dot(a, LumaWeights), z = dot(b, LumaWeights);
        float2 ca = (a.rb-x)/(.16+x) - pigment;
        float2 cb = (b.rb-z)/(.16+z) - pigment;
        hue += ca + cb;
        deviation += length(ca) + length(cb);
        float dl = y-x, dr = y-z;
        mean += float2(dl+dr,abs(dl)+abs(dr));
        across = max(across,abs(dl-dr));
        peak = max(peak,float2(min(dl,dr),-max(dl,dr)));
    }
    shape = float4(mean*.125,peak.x,-peak.y);
    edge = float3(across,length(hue)*.125,deviation*.125);
}

float4 NativeFacet(float2 p, float3 rgb, float y, float face, float span) {
    float2 pigment = (rgb.rb-y)/(.16+y);
    float4 a, b;
    float3 c, d;
    FacetRing(p,pigment,y,1,a,c);
    FacetRing(p,pigment,y,2,b,d);
    float2 prediction = PredictFacet(float4(y,length(pigment),a.xy),float4(a.zw,c.xy),
                                     float4(c.z,b.xyz),float4(b.w,d));
    float exposed = smoothstep(.005,.034,a.y+.28*b.y);
    float credible = (1-smoothstep(.04,.16,d.z)) * (1-smoothstep(.13,.30,c.x));
    float interior = (1-smoothstep(.71,.958,y)) * smoothstep(.043,.165,y);
    float gate = exposed * interior * (1-saturate(1.51*face));
    // Require support over both radii. A clipped white center or one
    // hard edge is insufficient evidence to put in a second highlight.
    float2 peaks = float2(a.z,-a.w);
    float2 broad = float2(b.z,-b.w);
    float2 ridge = smoothstep(.002,.033,peaks) * smoothstep(.008,.061,broad);
    float2 material = ridge * gate * (.27+.73*credible);
    float positive = smoothstep(.007,.052,prediction.x) * material.x * smoothstep(.15,.39,y);
    float negative = smoothstep(.008,.039,-prediction.x) * material.y * (1-smoothstep(.31,.60,y));
    // Strong echoes in a single direction usually continue an
    // edge. Use only a supported peak, with a smaller return on cloth.
    float crest = smoothstep(.009,.075,max(a.z,b.z*.48));
    positive *= (.16+.84*crest) * smoothstep(.16,.43,y);
    float light = prediction.x * (.36*positive + .20*negative);
    float relief = gate * (1-smoothstep(.066,.134,span)) * (1-smoothstep(.08,.18,d.z));
    return float4(light, prediction.y*relief, positive, negative);
}

// A thin glyph interrupts a flat backing and returns to its color.
// Reject a single color boundary, even on very smooth painted objects.
float BackingMask(float2 p, float y, float4 neighbors) {
    float4 same = 1-smoothstep(.00032,.0014,abs(neighbors-y));
    float nearCount=dot(same,1);
    float evidence=0;
    [branch] if (nearCount>1.9) {
        float4 prior=abs(neighbors-y), hit=0;
        float4 matches=same;
        [unroll] for (int i=0;i<6;++i) {
            float4 d=abs(Cross(p,2.5+2*i)-y);
            float4 equal=1-smoothstep(.00062,.0025,d);
            hit=max(hit,prior*equal);
            prior=max(prior,d);
            matches+=equal;
        }
        float2 along=matches.xz+matches.yw;
        float2 bars=max(hit.xz,hit.yw);
        float rule=max(bars.x*smoothstep(4,9,along.y),bars.y*smoothstep(4,9,along.x));
        float returnWeight=max(rule,max(bars.x,bars.y)*smoothstep(8,14,dot(matches,1)));
        evidence=smoothstep(.080,.155,returnWeight)*smoothstep(1.94,2.98,nearCount);
    }
    return evidence;
}

float4 FinishV2(float4 position, float2 uv, bool reconstruct) {
    float4 source = Source.Load(int3(int2(Origin + position.xy), 0));
    float center = Luma(source.rgb);
    float4 n = Cross(position.xy, 1);
    float4 predicted = Residual.SampleLevel(LinearClamp, uv, 0);
    float guard = EdgeWeight(Spread(center, n));
    // Long, nearly constant strokes are common in HUD text and thin rules.
    // Protect the stroke before the optional texture residual is applied.
    float2 span = max(abs(n.xz - center), abs(n.yw - center));
    float stroke = smoothstep(.021, .067, max(span.x, span.y))
                 * (1 - smoothstep(.001, .009, min(span.x, span.y)));
    [branch] if (stroke>.001 && stroke<.999 && !Hdr) {
        float4 wide=abs(Cross(position.xy,3)-center);
        float2 axisRange=max(wide.xz,wide.yw);
        float along=span.x<span.y ? axisRange.x : axisRange.y;
        float near=min(span.x,span.y);
        float regular=1-smoothstep(.0009,.006,near);
        float onLine=max(regular,1-smoothstep(.004,.022,along));
        stroke*=lerp(.24,1,onLine);
    }
    guard *= 1 - stroke;
    float face = Protection.SampleLevel(LinearClamp, uv, 0);
    if (ProtectFaces) guard *= 1 - face;
    float relief=0;
    float openGrain=0;
    // Keep a coherent light level across the fine grain of a material.
    // Integrate only lighting coefficients. The native directional detail
    // estimate is resolved separately, at the exact original pixel.
    [branch] if (guard > .001 && !Hdr) {
        float4 sumLight = .84 * predicted;
        float sumWeight = .84;
        float yRange = .031 + .041*saturate(2*center);
        // Anchor the illumination kernel at the local surface mean.
        // The central texel can move between fibres on a subpixel pan.
        float meanY=dot(n,.25);
        float subpixel=smoothstep(.002,.016,abs(center-meanY))*
                       (1-smoothstep(.063,.152,Spread(center,n)));
        float anchorY=lerp(center,meanY,.78*subpixel);
        float2 pigment0 = (source.rb - center) / (.165 + anchorY);
        float outerShift=0, outerMoment=0;
        float2 drift=0;
        float coherent=0;
        float sumVariance=0, shift=0;
        float4 outerSum=0;
        float outerWeight=0;
        [unroll] for (int i=0;i<8;++i) {
            float2 d = float2(cos(.7853981634*i),sin(.7853981634*i));
            float2 offset = d * (i%2 == 0 ? 1.54 : 2.45);
            float3 nearby = SampleColor(position.xy + offset);
            float y = dot(nearby,LumaWeights);
            float2 dc = (nearby.rb-y)/(.165+y) - pigment0;
            float dv = (y-anchorY)/(yRange*(1+.37*subpixel));
            float w = 1/(1 + dv*dv + 171*dot(dc,dc));
            float4 neighborLight = Residual.SampleLevel(LinearClamp,uv+offset/Extent,0);
            // Estimate the diffuse envelope using the continuation
            // of the same surface. Veto a ray crossing a color boundary.
            float2 farOffset=d*(i%2 == 0 ? 4.58 : 6.05);
            float3 farColor=SampleColor(position.xy+farOffset);
            float farY=dot(farColor,LumaWeights);
            float2 diff=(farColor.rb-farY)/(.165+farY)-pigment0;
            float same=1/(1+118*dot(diff,diff)+94*(farY-anchorY)*(farY-anchorY));
            float area=same*saturate(2*w);
            outerSum+=area*Residual.SampleLevel(LinearClamp,uv+farOffset/Extent,0);
            float deltaFar=farY-center;
            outerShift+=area*deltaFar;
            outerMoment+=area*deltaFar*deltaFar;
            drift+=area*deltaFar*d;
            coherent+=area*min(1,abs(y-center)*310);
            outerWeight+=area;
            sumVariance+=w*(y-center)*(y-center);
            shift+=w*(y-center);
            sumLight += w * neighborLight;
            sumWeight += w;
        }
        float variation=sqrt(max(0,sumVariance/sumWeight-pow(abs(shift)/sumWeight,2)));
        float surface=smoothstep(2.4,5.2,outerWeight)*smoothstep(2.36,4.7,sumWeight);
        openGrain=surface*smoothstep(.005,.020,variation)*(1-smoothstep(.087,.139,variation));
        // Estimate shallow relief from two aligned rings. Subtract the
        // first spatial moment so a sloping plane is weak evidence. The
        // neighborhood illumination is sampled on the original light grid.
        if (reconstruct) {
            float invArea=rcp(max(1,outerWeight));
            float mean=outerShift*invArea;
            float slope=dot(drift,drift)*invArea*invArea;
            float rms=sqrt(max(0,outerMoment*invArea-mean*mean-1.70*slope));
            float4 light=Surround.SampleLevel(LinearClamp,uv,0);
            float exposureY=dot(light.rgb,LumaWeights);
            float3 paint=lerp(light.rgb,source.rgb,.17);
            float pigment=max(paint.r,max(paint.g,paint.b))-min(paint.r,min(paint.g,paint.b));
            float shadow=smoothstep(.070,.133,exposureY)*(1-smoothstep(.192,.273,exposureY));
            float color=smoothstep(.032,.065,pigment)*(1-smoothstep(.43,.74,pigment/(exposureY+.078)));
            float sustained=smoothstep(1.70,4.25,coherent);
            float support=smoothstep(4.8,7.2,outerWeight)*smoothstep(5.0,7.3,sumWeight);
            float localRms=variation+.32*rms;
            float resolved=smoothstep(.0015,.005,localRms)*(1-smoothstep(.0093,.019,localRms));
            float faint=smoothstep(.0013,.0042,light.a)*(1-smoothstep(.008,.015,light.a));
            float stable=1-smoothstep(.009,.030,abs(exposureY-center));
            float detail=sustained*support*resolved*stable*faint*(1-smoothstep(.013,.041,Spread(center,n)));
            // Favor broad grain rather than reinforcing quantization noise.
            float fine=shift/sumWeight;
            float base=lerp(center,meanY,.36)-center;
            float band=base-.69*mean-.31*fine;
            float limit=min(.028,.005+1.96*rms);
            float visible=ProtectFaces ? 1-saturate(face*1.65) : 1;
            relief=visible*color*shadow*detail*clamp(2.53*band,-limit,limit);
        }
        float4 broader=outerSum/max(1,outerWeight);
        // Combine the two rings in the space of illumination coefficients.
        // A glint and a step in exposure need to stay local.
        float4 inner=sumLight/sumWeight;
        float sameLight=(1-smoothstep(.029,.079,abs(broader.y-inner.y)));
        float rough=surface*smoothstep(.002,.012,variation);
        float4 envelope=lerp(inner,broader,.55*rough*sameLight);
        float3 baseLight = envelope.yzw;
        // A reduced resolution inference texel spans several pixels.
        // Transfer its smooth correction only, then reconstruct the
        // high frequencies on the native grid.
        float detailBase = envelope.x;
        float confidence = smoothstep(1.64,4.20,sumWeight);
        predicted.x += .74*confidence*clamp(detailBase-predicted.x,-.012,.012);
        // A sharp specular peak or changing silhouette may have little
        // bilateral support. Constrain the correction to the shared base.
        float grainSupport = smoothstep(1.46,3.68,sumWeight);
        predicted.yzw += grainSupport * clamp(baseLight - predicted.yzw,
                                              -float3(.032,.011,.011),float3(.032,.011,.011));
    }
    float4 facetResponse = 0;
    float nativeSpan = Spread(center,n);
    [branch] if (!Hdr && guard > .005 && nativeSpan > .003 && face < .67) {
        facetResponse = NativeFacet(position.xy,source.rgb,center,face,nativeSpan);
        // The coarse exposure estimate cannot resolve a two-pixel glint.
        // A narrow source can contribute even on a darkened base.
        predicted.y += facetResponse.x - .40*facetResponse.z*min(0,predicted.y);
    }
    float curvature = center - dot(n, .25);
    float2 axis = center - .5 * (n.xz + n.yw);
    float ringing = smoothstep(.018, .083, abs(curvature)) *
                    smoothstep(.012, .054, min(abs(axis.x), abs(axis.y)));
    float fine = (.16 + .10 * face * smoothstep(.19, .55, center) - .34 * ringing)
               * clamp(curvature, -.035, .035);
    // Native curvature is a poor predictor of the texture response
    // when the material already contains frequencies near Nyquist.
    float alternating=abs(curvature)/(.004+nativeSpan);
    float risk=max(openGrain,smoothstep(.14,.47,alternating)*smoothstep(.014,.10,nativeSpan));
    fine*=1-.89*risk*(1-face);
    float textureDelta = 0;
    if (reconstruct) {
        // Coefficients apply to the fine and shoulder bands of the
        // original surface. Negative responses attenuate unrecoverable
        // aliasing and positive responses restore supported relief.
        uint w,h;
        Surface.GetDimensions(w,h);
        float2 cell=1.0/float2(w,h);
        float2 anchor=(position.xy-.5)*cell;
        // Interpolate overlapping windows on a phase-preserving grid.
        float4 band=.25*Surface.SampleLevel(LinearClamp,anchor,0);
        [unroll] for (int y=-1;y<=1;++y) {
            [unroll] for (int x=-1;x<=1;++x) {
                if (x!=0 || y!=0) {
                    float wxy=(x==0 || y==0)?.125:.0625;
                    band+=wxy*Surface.SampleLevel(LinearClamp,anchor+float2(x,y)*2*cell,0);
                }
            }
        }
        // Three zero-sum inverse filter bases. A diagonal sample
        // distinguishes crossing threads from an isolated ridge.
        float4 outer=Cross(position.xy,2.0);
        float2 p=position.xy;
        float diag=.25*(Tap(p+float2(1,1))+Tap(p+float2(-1,1))+
                        Tap(p+float2(1,-1))+Tap(p-float2(1,1)));
        float nearY=dot(n,.25);
        float3 kernel=band.rgb*float3(7,4,2)-float3(1,2,1);
        float response=dot(kernel,float3(curvature,nearY-diag,nearY-dot(outer,.25)));
        float span2=max(Spread(center,outer),nativeSpan);
        float skin=1-saturate(1.42*face);
        float confidence=band.a;
        // Low-confidence kernels often correspond to compression boundaries.
        // Combine estimates before ramping up the inverse response so that
        // one soft edge is less likely to change the surrounding grain.
        // A broad defocus survives a change of footprint. An isolated
        // softened contour surrounded by native grain should not drive
        // aggressive inverse filtering of the whole surface.
        float support=0, coherent=0;
        [unroll] for(int j=0;j<8;++j) {
            float2 dir=float2(cos(.7853981634*j),sin(.7853981634*j));
            float4 area=Surface.SampleLevel(LinearClamp,anchor+dir*cell*8,0);
            support+=area.a;
            coherent+=smoothstep(.29,.65,area.a);
        }
        float footprint=smoothstep(.26,.68,support/8)*smoothstep(.24,.78,coherent/8);
        float consistent=smoothstep(.30,.64,confidence);
        // Favor a stable bandwidth across neighbouring windows.
        // Isolated blurred shoulders of a sharp edge are ambiguous.
        float majority=smoothstep(.61,.90,coherent/8);
        float proper=lerp(.055,1,footprint*lerp(.52,1,majority));
        float ridgeEnergy=smoothstep(.012,.041,span2)*(1-smoothstep(.09,.16,span2));
        float attenuation=(1-smoothstep(.57,.98,confidence));
        float compensation=1+.66*attenuation*ridgeEnergy;
        response*=consistent*compensation*proper;
        float supported=smoothstep(.50,.86,confidence)*footprint;
        // A consistent shallow cutoff can extend across faint grain.
        // Keep the weak tail phase-locked by recovering diagonal and
        // horizontal response together, only over the same surface.
        float faint=(1-smoothstep(.016,.038,span2))*supported;
        float grazing=smoothstep(.42,1.43,kernel.y)*(1-smoothstep(1.5,2.3,kernel.x));
        float subtle=faint*grazing*majority;
        response+=subtle*clamp(.78*curvature+.35*(nearY-diag),-.007,.007);

        float localGate=lerp(smoothstep(.0075,.026,span2),smoothstep(.002,.009,span2),supported);
        float amount=skin*(1-smoothstep(.113,.224,span2))*localGate;
        float budget=min(.094,span2*(.24+.82*confidence))+.002*subtle;
        // The physical filter owns fine contrast on supported surfaces.
        // Avoid adding the generic microcontrast a second time.
        float direct=clamp(response,-budget,budget)*(1.096-.56*Padding.y);
        float directWeight=skin*smoothstep(.002,.009,nativeSpan);
        // Keep the inverse response of narrow wovens over changes of
        // phase. Broad softened stone needs much less compensation.
        float fiber=smoothstep(.024,.067,span2)*(1-smoothstep(.082,.164,span2));
        float textureBody=consistent*smoothstep(.003,.013,span2);
        float missingBand=smoothstep(.88,1.86,kernel.x)*smoothstep(.09,.46,-kernel.z);
        direct+=clamp(direct,-.058,.058)*textureBody*fiber*missingBand*.51*footprint;
        float cancel=lerp(.86,1.0,1-consistent)+3.6*Padding.y;
        textureDelta=direct*amount-directWeight*cancel*fine/1.75;
        textureDelta+=relief;
    }
    float delta = DetailAmount * (predicted.x + fine + 1.75 * textureDelta) + ToneAmount * predicted.y;
// A stroke guard also zeros the lighting on the last pixel of a
    // painted surface. This can leave a bright outline against a darker
    // material. Use the supported base tone on that side of the boundary.
    // Never propagate the texture or the hue of the other side.
    float applied = delta * guard;
    float3 rgb0 = source.rgb;
    float pigment = max(rgb0.r,max(rgb0.g,rgb0.b)) - min(rgb0.r,min(rgb0.g,rgb0.b));
    float tintRatio = pigment / max(.025,max(rgb0.r,max(rgb0.g,rgb0.b)));
    float eligible = smoothstep(.43,.672,tintRatio) * smoothstep(.245,.49,center) *
                     (1 - smoothstep(.806,.948,center)) * (1 - face);
    [branch] if (!Hdr && guard < .996 && eligible > .007) {
        float weight = 0, response = 0, coverage = 0;
        float3 chroma = rgb0 / (.073+center);
        [unroll] for (int i=0;i<8;++i) {
            float2 d = float2(cos(.7853981634*i),sin(.7853981634*i));
            float2 off = d * 4.5;
            float3 neighbor = SampleColor(position.xy + off);
            float l = dot(neighbor,LumaWeights);
            float same = 1 - smoothstep(.031,.123,length(neighbor / (.073+l) - chroma));
            same *= 1 - smoothstep(.081,.186,abs(l-center));
            float3 between = SampleColor(position.xy+2*d);
            same *= 1 - smoothstep(.022,.131,length(between - .5*(neighbor+rgb0)));
            float estimate = Residual.SampleLevel(LinearClamp,uv+off/Extent,0).y;
            float w = same * smoothstep(.006,.036,-estimate);
            coverage += same;
            weight += w;
            response += w * estimate;
        }
        float evidence = smoothstep(2.26,3.94,coverage) * smoothstep(1.13,2.83,weight);
        float supported = response / max(1,weight);
        applied += min(0,supported - min(0,predicted.y*guard)) * evidence * eligible * (1-guard) * ToneAmount;
    }
    float glossGain = 0;
    [branch] if (!Hdr && ToneAmount > 0 && (!ProtectFaces || face < .68)) {
        float4 signal = Sheen.SampleLevel(LinearClamp,uv,0);
        // Average the cross-section before dividing by its weight.
        // A moving crest can intersect two neighboring survey cells.
        // Do not borrow the opposite side of a color or luma boundary.
        [branch] if (signal.z > .0008) {
            uint sw,sh;
            Sheen.GetDimensions(sw,sh);
            float2 du = .83/float2(sw,sh);
            float4 totalSheen = 0;
            float4 neighborsSheen = 0;
            float weightSum = 0;
            [unroll] for (uint k=0; k<4; ++k) {
                float2 offsetSheen = (k<2 ? float2(du.x,0) : float2(0,du.y)) * ((k&1) ? -1:1);
                float4 nearbySheen = Sheen.SampleLevel(LinearClamp,uv+offsetSheen,0);
                float3 materialSample = nearbySheen.xyw/max(.0001,nearbySheen.z);
                float2 dc = materialSample.yz - (source.rb-center);
                float support = smoothstep(.0007,.018,nearbySheen.z) * (1-smoothstep(.012,.043,length(dc)));
                support *= 1-smoothstep(.027,.10,abs(center-materialSample.x));
                neighborsSheen[k] = support * smoothstep(.008,.069,nearbySheen.z);
                totalSheen += nearbySheen*support;
                weightSum += support;
            }
            float2 adjacent = min(neighborsSheen.xz,neighborsSheen.yw);
            float along = max(adjacent.x,adjacent.y);
            float surrounding = dot(neighborsSheen,.25);
            float coherentArc = max(along,.77*surrounding);
            signal = (signal*1.55 + totalSheen)/(1.55+weightSum);
            float smoothSupport = smoothstep(.0,.48,coherentArc);
            float localCoherence = smoothstep(.15,1.85,weightSum);
            signal *= .24 + .38*localCoherence + .38*smoothSupport;
        }
        float inv = rcp(max(.00045,signal.z));
        float baseY = signal.x * inv;
        float crest = smoothstep(.002,.024,signal.z);
        // An additive return can change brightness without changing the
        // underlying hue. Refuse a transfer across a different pigment.
        float2 separation = signal.yw*inv - (source.rb-center);
        float matchColor = 1-smoothstep(.007,.027,length(separation));
        float matchY = 1-smoothstep(.032,.123,baseY-center);
        float guardLight = EdgeWeight(nativeSpan) * (1-saturate(ProtectFaces ? 1.65*face : .73*face)) *
                           (1-smoothstep(.043,.12,abs(curvature))) * matchColor * matchY;
        // Resolve near the crest. Let a sharp outer transition fall back
        // to the facet model when the native source is flat or textured.
        float core = dot(abs(center-n),.25);
        float slopeFit = smoothstep(.0006,.008,core);
        float weight = crest * guardLight * slopeFit * smoothstep(.001,.022,signal.z);
        float target = max(0,baseY + 2.17*signal.z - center);
        float fill = min(1.28*signal.z,.94*target);
        float specReturn = ToneAmount * fill;
        applied += weight * max(0,specReturn - applied);
        glossGain = weight;
    }
    float darkRoom = smoothstep(.110,.179,-predicted.y) *
                     smoothstep(.15,.36,center) * (1 - smoothstep(.62,.84,center));
    float chromaticBase = smoothstep(.37,.68,tintRatio) * (1-face) * (1-facetResponse.z);
    float bodyLimit = .16 + (.145+.122*chromaticBase)*darkRoom*(1-facetResponse.z)*guard;
    float3 measuredFill=Modulation.SampleLevel(LinearClamp,uv,0).rgb;
    float returnLimit=min(.135,.58*dot(measuredFill,LumaWeights)/max(.1,center));
    returnLimit*=guard*(ProtectFaces ? 1-face : 1)*(1-smoothstep(.24,.46,center));
    float gain = 1 + clamp(applied / max(center,.12),-bodyLimit,.16 + .17*facetResponse.z + .225*glossGain + returnLimit);
    float2 rb = predicted.zw * guard * ToneAmount * smoothstep(.007,.142,center);
    float3 tint = float3(rb.x, -dot(rb, LumaWeights.xz) / LumaWeights.y, rb.y);
    float3 rgb;
    if (!Hdr) {
        // Bound chroma deltas at both ends of the display range.
        float peak = max(source.r, max(source.g, source.b));
        float safeGain = min(gain, max(peak, 254.0 / 255) / max(peak, .001));
        float3 base = source.rgb * safeGain;
        // A cool light may reach the blue limit before red and green. Spend
        // the remaining luminance on those channels without clipping.
        float remaining = (gain - safeGain) * center * smoothstep(.80, .95, center);
        float3 headroom = max(0, 254.0 / 255 - base);
        base += headroom * saturate(remaining / max(dot(headroom, LumaWeights), .002));
        // Limit the change along one color direction to avoid rotating
        // a saturated pigment or disturbing the reconstructed luminance.
        float lightPower=dot(measuredFill,LumaWeights);
        float3 lightTint=measuredFill-source.rgb*(lightPower/max(.075,center));
        float3 directed=saturate(lightTint*sign(tint)*135);
        float3 headroomTint=min(.043,.94*abs(lightTint))*directed*guard*ToneAmount;
        float3 limit = min(.075*base + .010 + headroomTint, lerp(base, max(0,254.0/255 - base), step(0,tint)));
        float3 allowed = (max(0,limit) + 1e-6) / max(1e-6,abs(tint));
        rgb = saturate(base + tint * min(1,min(allowed.r,min(allowed.g,allowed.b))));
    } else {
        rgb = clamp(source.rgb * gain, -65504, 65504);
    }
    if (!Hdr) rgb=lerp(rgb,source.rgb,BackingMask(position.xy,center,n));
    if (AdjustPicture) rgb = ApplyPicture(rgb, center, n);
    return float4(rgb, source.a);
}

float4 ComposeV2(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    return FinishV2(p, uv, false);
}

float4 ComposeTexture(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    return FinishV2(p, uv, true);
}
