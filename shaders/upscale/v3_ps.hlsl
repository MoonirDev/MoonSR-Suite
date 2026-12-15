// Fused reconstruction for real frames and spatial reconstruction for intermediates.
// The only recurrent state is the previous, unsharpened output. All guides are
// borrowed from SharedMotion for this real pair. See tools/v3/train_data.py.
#include "upscale/alsr_common.hlsli"
#include "upscale/v3_weights.hlsli"
#include "upscale/v3_phase.hlsli"
#include "upscale/v3_stability_weights.hlsli"

Texture2D<float4> source : register(t0);
Texture2D<float4> previous : register(t1);
Texture2DArray<float4> flow : register(t2);
Texture2D<float> hud : register(t3);
Buffer<uint> stats : register(t4);
Texture2D<float4> depthNow : register(t5);
Texture2D<float4> depthThen : register(t6);

Texture2D<float4> priorSource : register(t8);
Texture2D<float> weftStrength : register(t9);

// B-spline coefficients are non-negative. Combine each adjacent pair in
// the sampler so a separable 4x4 convolution needs four bilinear taps.
float3 Spline(float2 x, float2 f)
{
    float2 g = 1-f;
    float2 w0 = g*g*g/6;
    float2 w1 = (4-6*f*f+3*f*f*f)/6;
    float2 w3 = f*f*f/6;
    float2 left = w0+w1;
    float2 p = (x-f-w0/left)*gIn.zw;
    float2 q = (x-f+1+w3/(1-left))*gIn.zw;
    return lerp(lerp(source.SampleLevel(gLinear,q,0).rgb,source.SampleLevel(gLinear,float2(p.x,q.y),0).rgb,left.x),
                lerp(source.SampleLevel(gLinear,float2(q.x,p.y),0).rgb,source.SampleLevel(gLinear,p,0).rgb,left.x),
                left.y);
}

float StrokeCoverage(float3 sides, float3 rampDelta, float4 y, bool row, bool col)
{
    float3 err = abs(sides-2*rampDelta);
    float balanced = saturate(1-10*max(err.x,max(err.y,err.z)));
    float contrast = abs(y.x-(row ? y.z : y.y));
    return (row || col) ? saturate(8*contrast-.6)*balanced : 0;
}

// Fit a box-filtered straight step only when one outer tap continues
// its plateau. Return the bounded target and its blend weight together.
float4 InkCoverage(float3 a, float3 d, float3 first, float3 last, float4 y, float2 f,
                   bool across, float3 lo, float3 hi)
{
    bool start = all(a == first);
    bool stop = all(d == last);
    float span = LumaOf(last-first);
    float fraction = (y.w-y.x)/(abs(span)>.001 ? span : 1);
    float t = across ? f.y : f.x;
    // The partial sample is centered at 1 or 0 in cell coordinates.
    // Reintegrate its inferred boundary over the output pixel.
    float boundary = start ? 1.5-fraction : fraction-.5;
    float width = across ? gScale.w : gScale.z;
    float3 target = lerp(first,last,saturate(.5+(t-boundary)/width));
    // Suppress nearly pure samples and unrelated colors in a row.
    float3 err = abs((d-a)-fraction*(last-first));
    float agreementRGB = saturate(1.4-48*max(err.x,max(err.y,err.z)));
    float mixed = saturate(4-9*abs(fraction-.5));
    float confidence = (start != stop) ? saturate(12*abs(span)-2)*(agreementRGB*mixed) : 0;
    return float4(clamp(target,lo,hi),confidence);
}

float3 WideDetail(float2 uv, float3 spatial)
{
    float2 dx = float2(1.45*gIn.z,0), dy = float2(0,1.45*gIn.w);
    return spatial-.25*(source.SampleLevel(gLinear,uv+dx,0).rgb+source.SampleLevel(gLinear,uv-dx,0).rgb
                       +source.SampleLevel(gLinear,uv+dy,0).rgb+source.SampleLevel(gLinear,uv-dy,0).rgb);
}

float CoveEdgeAttenuation(float3 hi, float4 y, float range, bool row, bool col)
{
    // A flat row and a flat column imply that three luma taps agree.
    // The caller scales both edge terms by the clipped history mismatch.
    float spread = max(hi.r,max(hi.g,hi.b))-min(hi.r,min(hi.g,hi.b));
    float bottomY = min(min(y.x,y.y),min(y.z,y.w));
    float neutral = saturate(2-50*spread)*saturate(3-20*bottomY);
    float stepEdge = row && col ? saturate(10*range-3.8) : 0;
    return max(.23*neutral,0.14*stepEdge);
}

struct Output {
    float4 display : SV_Target0;
    float4 history : SV_Target1;
};

Output main(float4 pos : SV_Position)
{
    Output o;
    float2 x = pos.xy * gScale.zw;
    float2 uv = pos.xy * gOut.zw;
    float2 f = frac(x - 0.5);
    float2 base = (x - f) * gIn.zw;
    float3 a = source.SampleLevel(gPoint, base, 0).rgb;
    float3 b = source.SampleLevel(gPoint, base, 0, int2(1,0)).rgb;
    float3 c = source.SampleLevel(gPoint, base, 0, int2(0,1)).rgb;
    float3 d = source.SampleLevel(gPoint, base, 0, int2(1,1)).rgb;
    float3 lo = min(min(a,b),min(c,d)), hi = max(max(a,b),max(c,d));
    float3 spatial = lerp(lerp(a,b,f.x), lerp(c,d,f.x), f.y);
    float3 linearColor = spatial;
    // Explicit weights avoid hardware fractional-coordinate rounding in the
    // Catmull-Rom feature. The central four taps are shared with the bounds.
    float2 w0, w1, w2, w3;
    CubicWeights(f,-0.5,w0,w1,w2,w3);
    float3 cubic =
        (source.SampleLevel(gPoint,base,0,int2(-1,-1)).rgb*w0.x +
         source.SampleLevel(gPoint,base,0,int2( 0,-1)).rgb*w1.x +
         source.SampleLevel(gPoint,base,0,int2( 1,-1)).rgb*w2.x +
         source.SampleLevel(gPoint,base,0,int2( 2,-1)).rgb*w3.x)*w0.y +
        (source.SampleLevel(gPoint,base,0,int2(-1,0)).rgb*w0.x + a*w1.x + b*w2.x +
         source.SampleLevel(gPoint,base,0,int2(2,0)).rgb*w3.x)*w1.y +
        (source.SampleLevel(gPoint,base,0,int2(-1,1)).rgb*w0.x + c*w1.x + d*w2.x +
         source.SampleLevel(gPoint,base,0,int2(2,1)).rgb*w3.x)*w2.y +
        (source.SampleLevel(gPoint,base,0,int2(-1,2)).rgb*w0.x +
         source.SampleLevel(gPoint,base,0,int2( 0,2)).rgb*w1.x +
         source.SampleLevel(gPoint,base,0,int2( 1,2)).rgb*w2.x +
         source.SampleLevel(gPoint,base,0,int2( 2,2)).rgb*w3.x)*w3.y;
    cubic = clamp(cubic,lo,hi);
    float3 phase = cubic-linearColor;
    float4 y = float4(LumaOf(a),LumaOf(b),LumaOf(c),LumaOf(d));
    float range = max(max(y.x,y.y),max(y.z,y.w))-min(min(y.x,y.y),min(y.z,y.w));
    // Reuse the four outer cubic samples to identify a partially covered edge.
    // A flat pair gives its orientation. The outer RGB span must be close to
    // twice the center step, as with a half-covered row or column.
    float3 left = source.SampleLevel(gPoint,base,0,int2(-1,0)).rgb;
    float3 right = source.SampleLevel(gPoint,base,0,int2(2,0)).rgb;
    float3 top = source.SampleLevel(gPoint,base,0,int2(0,-1)).rgb;
    float3 bottom = source.SampleLevel(gPoint,base,0,int2(0,2)).rgb;
    bool row = y.x == y.y || y.z == y.w;
    bool col = y.x == y.z || y.y == y.w;
    // Keep just the selected endpoints live through reconstruction. When
    // both columns are flat, a flat row implies both rows are flat too.
    float3 firstSide = row ? top : left;
    float3 lastSide = row ? bottom : right;
    float3 sides = firstSide-lastSide;
    float3 rampDelta = a-(row ? c : b);
    float4 features = float4(4*f*(1-f), range, saturate(abs(LumaOf(cubic-spatial))*16));
    float4 temporal = 0;
    float3 history = cubic;
    float visibility = 0;
    float rejection = 0;
    float2 velocity = 0;
    bool valid = gU0.x != 0;
    if (gU1.y != 0 && stats[gU1.x] != 0) valid = false;
    bool overlay = gU0.y != 0 && hud.SampleLevel(gPoint, uv, 0) >= 0.5;
    // The static mask still excludes motion history below. Switching spatial
    // kernels when the mask changes can leave an outline at a revealed edge.
    spatial = clamp(Spline(x,f),lo,hi);
    bool anchored = false;
    // The spline also sees the ring outside the central four texels. Track
    // that ring only at a newly uncovered surface, using existing cubic taps.
    float4 rimDelta = abs(float4(LumaOf(left),LumaOf(right),LumaOf(top),LumaOf(bottom))-y.xyxz);
    float rim = max(max(rimDelta.x,rimDelta.y),max(rimDelta.z,rimDelta.w));
    bool uncovered = false;
    // Start the flow lookup before the prior-source comparisons. Reading
    // a valid pair is safe for overlays, which still bypass history below.
    float4 pairMotion = 0;
    [branch] if (valid)
        pairMotion = flow.SampleLevel(gLinear, float3(x*gCell.w/gCell.xy,1), 0);
    // A newly timestamped copy has no new sampling phase. Carry the prior
    // output only where all four source texels are unchanged in place.
    [branch] if (valid && gU2.w != 0 && gU0.w == 0) {
        float3 oldA = priorSource.SampleLevel(gPoint,base,0).rgb;
        float3 oldD = priorSource.SampleLevel(gPoint,base,0,int2(1,1)).rgb;
        bool pa = all(a == oldA);
        bool pb = all(b == priorSource.SampleLevel(gPoint,base,0,int2(1,0)).rgb);
        bool pc = all(c == priorSource.SampleLevel(gPoint,base,0,int2(0,1)).rgb);
        bool pd = all(d == oldD);
        bool same = pa && pb && pc && pd;
        // A horizontal or vertical pair must match in place. Diagonals alone
        // are weak evidence for a stationary stroke. Reuse the duplicate taps.
        anchored = (pa || pd) && (pb || pc);
        // A stationary row or column leaves at least one diagonal endpoint
        // unchanged. The other must jump in luma into a lower-contrast cell.
        float jump = abs(LumaOf(oldA+oldD)-(y.x+y.w));
        uncovered = anchored &&
                    range < .15 && jump > .145 && weftStrength.Load(int3(0,0,0)) > 0;
        if (uncovered) valid = false;
        // A uniform cell collapses the final RGB clamp to one value.
        // A flat cell has no residual to carry. Diagnostics bypass this block.
        bool uniformCell = all(lo == hi);
        // Rebuild once when the occluder clears the outer taps. An exact
        // frame repeat cannot cross the same threshold in either direction.
        [branch] if (same && !uniformCell) {
            float4 old = previous.Load(int3(int2(pos.xy),0));
            if (old.a > 1.5 && rim < .125) {
                same = false;
                valid = false;
            }
        }
        if (same || uniformCell) {
            o.history = uniformCell ? float4(a,0) : previous.Load(int3(int2(pos.xy),0));
            o.display = float4(o.history.rgb,1);
            return o;
        }
    }
    // Rejected history starts with zero temporal features. Both gate
    // multipliers preserve zero, and its turn weight is also zero.
    float turn = 0;
    if (overlay) valid = false;
    [branch] if (valid) {
        // Cell grid includes the partially covered last cell. Slice 1 is
        // current -> previous, measured in this consumer's content pixels.
        float4 m = pairMotion;
        velocity = m.xy;
        float2 oldUv = uv + m.xy*gIn.zw;
        if (all(oldUv >= 0) && all(oldUv < 1)) {
            float confidence = saturate(m.z);
            float zTrust = 0;
            if (gP8.w < 0) {
                float2 z0 = depthNow.SampleLevel(gLinear, uv*gP8.xy, 0).xy;
                float2 z1 = depthThen.SampleLevel(gLinear, oldUv*gP8.xy, 0).xy;
                zTrust = saturate(min(z0.y,z1.y));
                confidence *= 1-zTrust*smoothstep(0.08,0.30,abs(z0.x-z1.x));
            }
            float3 raw = previous.SampleLevel(gLinear, oldUv, 0).rgb;
            float3 delta = abs(raw-cubic);
            visibility = 1-smoothstep(0.08,0.28,max(max(delta.r,delta.g),delta.b));
            history = clamp(raw,lo,hi);
            // Only reject history that spills past the local RGB bounds on
            // the side opposite the current edge. In-range history stays intact.
            float spill = LumaOf(history-raw);
            rejection = saturate(360*spill*LumaOf(cubic-spatial))*saturate(16*abs(spill)-0.75);
            temporal = float4(saturate(abs(LumaOf(history-cubic))*8), confidence,
                              zTrust, saturate(length(m.xy)*0.125));
            // Evaluate the Pivot and Cove gates before merging the history paths.
            turn = saturate(4*temporal.w-1.9);
            float coherent = saturate(1.5*temporal.y) * visibility;
            temporal *= 1-turn*max(rejection,1-.55*coherent);
            temporal *= 1-temporal.x*CoveEdgeAttenuation(hi,y,range,row,col);
            // A textured edge can give a large clipped mismatch even with
            // plausible motion. Keep the confidence and velocity features.
            // Protect flat pairs and fade out on a fast turn.
            float spread = max(hi.r,max(hi.g,hi.b))-min(hi.r,min(hi.g,hi.b));
            float lowSpread = max(lo.r,max(lo.g,lo.b))-min(lo.r,min(lo.g,lo.b));
            // Extend neutral recovery to softer edges. Keep the transition
            // narrow so lightly tinted strokes retain their phase response.
            float tint = max(spread,lowSpread);
            float neutralEdge = saturate(7-300*tint)*saturate(40*range-.8);
            // A colored shadow needs a stationary pair in the same cell.
            float fixedPair = anchored ? saturate(12*lowSpread-1.8) : 0;
            float response = (1-turn)*(row || col ? 0 : 1)*saturate(4*temporal.x);
            // Saturated moving silhouettes may have no stationary taps.
            float stableEdge = max(neutralEdge,.45*fixedPair);
            // Accept slower edges only where the estimated flow agrees in
            // both directions. Use confidence before any depth attenuation.
            float movingEdge = saturate(12*tint-3.6)*saturate(32*temporal.w-7)*saturate(4*m.z-1);
            temporal.x *= 1-response*max(stableEdge,movingEdge);
            // Bright history can spill into a colored shadow even when
            // clipping leaves a small mismatch. Check the unclipped sign
            // and retain at least 60% of the remaining temporal signal.
            float bright = saturate(10*LumaOf(hi)-6.3)*saturate(12*lowSpread-1.8);
            float spillGate = bright*saturate(20*LumaOf(raw-cubic)-.4);
            temporal *= 1-spillGate*saturate(16*temporal.w-3)*.4;
        }
    }
    // Finish reading the outer taps before evaluating the networks.
    // Only the target and its weight need to survive to the final blend.
    float4 ink = 0;
    bool across = y.x == y.y && y.z == y.w;
    bool along = y.x == y.z && y.y == y.w;
    [branch] if (across || along)
        ink = InkCoverage(a,d,firstSide,lastSide,y,f,across,lo,hi);
    float2 weights = V3Weights(features, temporal);
    float trust = weights.y*0.7*temporal.y*visibility;
    float3 current = PhaseSpatial(y,f,a,b,c,d,spatial,cubic,float4(features.zw,temporal.x,weights.x));
    // Keep the phase result untouched on rejected history. Reuse the existing
    // visibility and depth limits for both adjustments (train_stability.py).
    current = clamp(current,lo,hi);
    float diff = LumaOf(history-current);
    float detail = LumaOf(current-spatial);
    float agreement = abs(diff+detail)-abs(diff-detail);
    float4 local = float4(range,abs(y.x+y.w-y.y-y.z),8*abs(detail),8*abs(diff));
    float4 motion = float4(8*agreement,temporal.y,temporal.w,weights.y);
    float2 residual = 2*V3Stability(local,motion)-1;
    float cap = 0.7*temporal.y*visibility;
    current += cap*residual.x*(current-spatial);
    trust = cap*saturate(weights.y+residual.y);
    float3 color = lerp(clamp(current,lo,hi), history, trust);
    // Correct the phase and fine detail jointly with lower frequency structure.
    float amount = saturate(24*range-.75);
    // Fade all four spatial residuals together instead of changing their
    // relative phase abruptly at high speed. Keep the same filter on the HUD.
    amount *= 1-.44*turn;
    // Issue the four independent filtered reads before diverging on
    // contrast. Only the detail path consumes their result.
    float3 wide = WideDetail(uv,spatial);
    [branch] if (amount > 0) {
        float3 fine = cubic-spatial;
        float u = LumaOf(fine), v = LumaOf(phase), z = LumaOf(color-cubic);
        float h = LumaOf(wide);
        float4 shape = float4(range,local.y,features.x+features.y,8*abs(u));
        float4 signal = float4(16*abs(v),8*abs(z),8*(abs(u+v)-abs(u-v)),8*(abs(u+z)-abs(u-z)));
        float slope = abs(y.y+y.w-y.x-y.z)+abs(y.z+y.w-y.x-y.y);
        float peak = max(max(y.x,y.y),max(y.z,y.w));
        float footprint = 0.5*(gScale.z+gScale.w);
        float4 level = float4(peak,peak-range,slope,4*abs(h));
        float impulse = saturate(6*(range+2*level.y-.5*dot(y,float4(1,1,1,1)))-1);
        float corner = saturate(8*local.y-4)*saturate(2-12*level.y);
        float4 extra = float4(4*(abs(u+h)-abs(u-h)),abs(features.x-features.y),footprint,1);
        // Coefficients fitted on moving crops by tools/v3/train_weave.py.
        float4 correction;
        correction.x = dot(shape,float4(0.0582340,0.0490549,0.0040441,-0.0046933))
                + dot(signal,float4(0.0037830,0.1121077,0.0020131,-0.0045919))
                + dot(level,float4(0.0478033,0.0298155,0.0090568,-0.0117129))
                + dot(extra,float4(-0.0281323,0.0055843,-0.0344605,-0.0511639));
        correction.y = dot(shape,float4(0.1014044,0.3385877,0.1277308,0.0022233))
                + dot(signal,float4(0.0312837,0.1531986,0.0281095,0.0167261))
                + dot(level,float4(0.1213493,0.1429791,-0.0209421,-0.0285060))
                + dot(extra,float4(-0.0225159,0.1066646,0.0696608,0.0590427));
        correction.z = dot(shape,float4(-0.0383970,0.4161511,-0.0123029,-0.0311657))
                + dot(signal,float4(-0.0373521,0.1144876,-0.0382754,-0.0591784))
                + dot(level,float4(0.0028588,0.0663276,-0.2185862,-0.1130044))
                + dot(extra,float4(-0.0019091,0.0054601,-0.0410005,-0.0720851));
        correction.w = dot(shape,float4(0.0107464,-0.0144783,0.0223834,-0.0423009))
                + dot(signal,float4(-0.0312503,-0.0310272,-0.0223266,-0.0489988))
                + dot(level,float4(-0.0051928,-0.0329938,0.0338719,-0.0974752))
                + dot(extra,float4(-0.0779574,0.1111250,-0.0340047,-0.0067802));
        float3 diagonal = (a-b-c+d)*((f.x-.5)*(f.y-.5));
        float edge = saturate(8*(range-1.85*abs(h))-2.22);
        correction.z = (correction.z-.19*edge)*(1-.18*turn);
        float3 update = correction.x*fine+correction.y*phase+correction.z*wide+correction.w*diagonal;
        // Recover moving silhouettes when the broad residual is stronger
        // than the fine band. A large mixed derivative signals a crossing
        // or repeating pattern, where extra contrast can amplify flicker.
        float coherentEdge = saturate(18*(abs(h)-1.42*abs(u)));
        update += turn*(.98*coherentEdge-.23*saturate(6*local.y-.74))*fine;
        // Restore sharp modulation in dense patterns without widening silhouettes.
        float lift = LumaOf(update);
        const float speedLimit = .111;
        float limit = .118*saturate(30*(abs(u+lift)-abs(u-lift))-.36)
                    + .11*saturate(6*level.y-1.52) + .081*saturate(4*local.y-.86)
                    + .044*saturate(6*range-2.8) - .008 - .012*saturate(13*(.65-footprint)) + speedLimit*turn;
        float3 preDetail = color;
        // On a bright, saturated step, the wide detail correction can pull
        // the reveal back toward the occluder. Require a flat pair and fade
        // the adjustment out for dark edges and neutral fine strokes.
        float chroma = max(hi.r,max(hi.g,hi.b))-min(hi.r,min(hi.g,hi.b));
        float highlight = (row || col ? saturate(6*range-1.25) : 0)*saturate(6*chroma-.75)
                        * saturate(8*peak-5.4)*saturate(10*level.y-1.25);
        float detailAmount = amount*(1-.88*highlight);
        color = clamp(color+detailAmount*(update-limit*fine+edge*(.125*fine+.225*phase)),lo,hi);
        // A clipped history sample can still steer the phase filter on
        // saturated edges. Restore broad contrast only where it disagrees
        // with cubic. Require a flat pair to protect irregular foliage.
        // Spatial and HUD paths leave temporal.x at zero.
        // Below either threshold both bounded contrast additions vanish.
        [branch] if (chroma > .1875 && temporal.x > 1.0/6) {
            float reveal = (row || col ? saturate(10*range-3.8) : 0)*saturate(10*chroma-2.4)
                         * saturate(6*temporal.x-1)*(1-turn);
            color = clamp(color+reveal*(.23*wide),lo,hi);
            // Recover the exposed side of a bright colored step, including
            // diagonals without a flat pair. Suppress the gain on neutral lines,
            // low endpoints and rapid turns. Reuse the clipped history error.
            float separation = saturate(10*range-1.5)*saturate(6*temporal.x-1)*(1-turn)
                             * saturate(12*chroma-2.25)*saturate(14*peak-9)*saturate(12*level.y-2.8);
            float3 contrast = .43*(color-.5*(lo+hi))-.11*fine;
            color = clamp(color+separation*contrast,lo,hi);
        }
        // History can point across a step even after RGB clipping. Require
        // opposite luma signs and fade out on fast turns. History equals
        // cubic for spatial-only, invalid and HUD-masked samples.
        [branch] if (range > .25 && chroma > .0675) {
            float3 mid = color-.5*(lo+hi);
            float acrossEdge = saturate(-150*LumaOf(mid)*LumaOf(history-cubic))*(1-turn);
            // Protect thin strokes. For less saturated highlights require
            // a step that also spans the outer taps of the cubic filter.
            float vivid = saturate(12*range-5.5)*saturate(12*chroma-2.6);
            float lit = saturate(12*level.y-3.5)*saturate(14*range-3.5)*saturate(16*peak-12.5)
                      * saturate(20*chroma-1.35)*saturate(10*abs(LumaOf(sides))-3.25);
            // A corner alone is weak evidence for a broad colored step.
            vivid *= (row && col ? 0 : 1);
            float3 restore = vivid*(.18*wide-.115*mid)+lit*(.62*wide-.12*mid);
            color = clamp(color+acrossEdge*restore,lo,hi);
        }
        // On a saturated shadow boundary the old occluder can leave a
        // residual even at low velocity. Require a flat pair, spread among
        // channel minima and disagreement with the current estimate.
        // Spatial, invalid and HUD-masked samples leave temporal.x at zero.
        float dark = min(lo.r,min(lo.g,lo.b));
        [branch] if ((row || col) && dark < .125 && temporal.x > 0) {
            float3 mid = color-.5*(lo+hi);
            float lowColor = max(lo.r,max(lo.g,lo.b))-dark;
            float separationGain = saturate(20*lowColor-4.5)*saturate(5-40*dark)*saturate(40*temporal.x)*(1-turn);
            color = clamp(color+separationGain*(.24*mid+.225*wide),lo,hi);
        }
        // Limit positive detail spill into shadows at newly exposed edges.
        float shadow = saturate(20*(.11-LumaOf(preDetail)));
        color = lerp(color,min(color,preDetail),.8*shadow);
        // Outside this branch range <= 1/32. Coverage needs contrast > .075
        // and the overlay boost needs range > .25, so both would be zero.
        float coverage = StrokeCoverage(sides,rampDelta,y,row,col);
        float axis = saturate(8*(range-local.y)-2);
        float boost = overlay ? (anchored ? .83 : .25)*axis : 0;
        color = clamp(color+boost*fine+2.25*coverage*phase,lo,hi);
        // Fit on the Drift output using train_surge.py. Keep this adjustment
        // inside the detail branch so low-contrast cells retain their old result.
        // Both rapid-motion corrections vanish at zero turn weight. The
        // preceding coverage correction has already clamped the result.
        [branch] if (turn > 0) {
            float4 surface = float4(shape.xy,level.w,1);
            float4 structure = float4(shape.w,level.x,8*abs(LumaOf(cubic-color)),signal.x);
            float4 gain = float4(
                dot(surface,float4(0.0371566,0.0766080,0.0314210,-0.1216171))
                    + dot(structure,float4(-0.0256056,-0.0407732,0.1273233,-0.0965417)),
                dot(surface,float4(0.0875081,0.3489954,-0.0219050,-0.0554777))
                    + dot(structure,float4(-0.0882658,0.0660479,0.1136720,-0.1090755)),
                dot(surface,float4(0.1045904,-0.0298320,0.2546286,0.0214511))
                    + dot(structure,float4(-0.0350788,0.0336859,0.1762891,0.0414575)),
                dot(surface,float4(0.2288760,0.2287652,0.0956658,0.0725790))
                    + dot(structure,float4(0.2707109,0.1143204,0.2502653,-0.0967189)));
            float3 residualRGB = gain.x*fine+gain.y*phase+gain.z*(color-.5*(lo+hi))+gain.w*(cubic-color);
            color = clamp(color+amount*turn*residualRGB,lo,hi);
            // Use the already clipped history only where it agrees with the
            // current edge. Reuse the existing visibility and confidence cap.
            float agree = saturate(1-8*abs(diff));
            color = lerp(color,history,.95*turn*cap*agree);
            // At speed, restore the bright side of a strong straight edge.
            // A large mixed derivative rules out crossings and isolated points.
            float ridge = saturate(9*(range-local.y)-3.5);
            float supported = saturate(7*(LumaOf(color)-level.y)-1.75)*saturate(12*level.y-.8);
            // A bright point on a dark background has a cell mean well below
            // the midpoint of its range. Attenuate only positive fine detail.
            float3 correct = ridge*supported*(.95*phase-.16*fine)-.5*corner*impulse*max(fine,0);
            color = clamp(color+turn*correct,lo,hi);
        // The straight-edge gain below is zero up to 3.5/9. Use a
        // conservative bound so rounding cannot discard a positive gain.
        } else [branch] if (gU0.x != 0 && range-local.y > .38) {
            // A stopped edge can remain too dark after a reversal. Raise
            // its bright side toward the mean of bilinear and bounded cubic.
            // Fade to zero within a quarter input pixel of motion. A GPU
            // history rejection leaves velocity zero and uses only this
            // frame here. First frames and spatial replays skip this block.
            float straight = saturate(9*(range-local.y)-3.5);
            float visibleSide = saturate(8*(LumaOf(color)-level.y)-1)*saturate(12*level.y-.8);
            float stillness = saturate(1-16*dot(velocity,velocity));
            float3 restore = max(cubic-.5*phase-color,0);
            color = clamp(color+(straight*stillness)*visibleSide*restore,lo,hi);
        }
        // A flat pair already receives stroke treatment. Limit the second
        // correction to textured cells. The contrast ramp starts at .225.
        // A weak match can soften moderate contrast, but cannot reverse
        // the residual on a high-contrast boundary. Invalid motion and HUD
        // cells leave temporal.w at zero. At high speed, allow a partial
        // correction on softer steps to recover newly exposed background.
        [branch] if (range > .22 && !row && !col) {
            float edgeWeight = saturate(8*range-1.8)*saturate(6-7*peak);
            edgeWeight *= saturate(16*temporal.w-3);
            float confidence = saturate(8*pairMotion.z-5.7)-.08*saturate(6-16*range);
            float motionFade = max(saturate(1-3*turn),.65*turn*saturate(6-14*range));
            edgeWeight *= confidence*motionFade;
            color = clamp(color+edgeWeight*(1.08*wide+.59*(cubic-color)),lo,hi);
        }
        color = lerp(color,ink.rgb,ink.a);
    }
    // Reed stores a signed luma residual in history alpha. Reset it on
    // spatial fallback, masks and inactive pairs. Exact repeats copy history.
    float memory = 0;
    float capture = weftStrength.Load(int3(0,0,0));
    // Fade both detail and recurrence through low-contrast cells.
    capture *= saturate(25*range-.25);
    [branch] if (valid && capture > 0 && !row && !col) {
        // Retain Reed's target at a stop. Fade in the bilinear-to-spline
        // residual over the first 4/3 pixels of reliable input motion.
        float phaseWeight = saturate(6*temporal.w);
        float3 recovery = .73*(linearColor-spatial)+.05*wide-.44*(cubic-color);
        float delta = LumaOf(cubic-color+.38*wide+phaseWeight*recovery);
        // Do not amplify motion in the opposite direction at a reversal.
        // Full gain requires a reliable projected match. Keep some current
        // detail when a newly exposed surface has no match.
        float mix = .55*capture*(1-.42*turn)*(.3+.7*temporal.y);
        // On fast pans, a positive correction can leave a bright trail after
        // a dark region is revealed. Retain more of the negative response.
        mix *= 1-turn*(.35+.60*step(0,delta));
        float bound = min(.035,.35*range);
        color = clamp(color+mix*clamp(delta,-bound,bound),lo,hi);
        // Favor reliable, nearby matches. Reject disagreement before the
        // old color can pull a new edge back toward the previous frame.
        float change = LumaOf(history-color);
        float agreementWeight = saturate(1-16*abs(change));
        float stable = capture*visibility*temporal.y*agreementWeight*agreementWeight;
        float rate = .46*stable*(1-.65*turn);
        // At low speed a sign flip across two steps can indicate flicker.
        // Relax the ordinary 1/90 agreement limit only on those pixels.
        // Both stationary terms fade to zero by sqrt(0.5) input pixels.
        float4 pair = previous.Load(int3(int2(pos.xy),0));
        float stillDelta = LumaOf(pair.rgb-color);
        float still = saturate(1-2.0*dot(velocity,velocity));
        float close = saturate(1-90*abs(stillDelta));
        float lockWeight = .82*capture*visibility*still*close;
        memory = stillDelta*still*visibility;
        // The out-of-range marker is never a signed reversal residual.
        if (pair.a > 1.5) pair.a = 0;
        float reversal = saturate(-60000*pair.a*stillDelta);
        float agree = saturate(1-abs(stillDelta)*5);
        float hold = reversal*still*agree;
        float weight = max(lockWeight, .97*capture*visibility*hold);
        color = clamp(color+rate*change*(1-.82*still)+weight*stillDelta,lo,hi);
    }
    // Rejected history has zero residual. Reserve 2 in the FP16 alpha
    // channel until the outer edge clears or this cell changes again.
    if (uncovered && rim > .125) memory = 2;
    o.history = float4(color,memory);
    if (gU0.w == 1) color = float3(0,trust,0);
    if (gU0.w == 2) color = float3(1-visibility,temporal.y,temporal.z);
    if (gU0.w == 3) color = float3(0.5+velocity/16,temporal.y);
    o.display = float4(color,1);
    return o;
}
