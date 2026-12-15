// Opt-in 3:2 Harbor display experiment. No pass can write temporal history.
// Values are in RGB8 code units for compatibility with delta_reconstruct.py
// and delta_finish.py. The existing display path handles all other scales.
#include "upscale/alsr_common.hlsli"

Texture2D<float4> image : register(t0);
Texture2D<float4> low : register(t1);

float3 Pixel(int2 p)
{
    return 255*image.Load(int3(clamp(p,int2(0,0),int2(gOut.xy)-1),0)).rgb;
}

#if defined(DELTA_PHASE)
// Each 3x3 output tile corresponds to a 2x2 input tile. The other five
// orientations are obtained by mirroring the four canonical cases.
float4 main(float4 position : SV_Position) : SV_Target
{
    int2 p = int2(position.xy);
    int2 origin = int2(uint2(p)/3u)*2;
    int2 phase = int2(uint2(p)%3u);
    int2 first = origin+int2(phase.x==2,phase.y==2);
    int2 last = 2*origin+1-first;
    float3 a = 255*low.Load(int3(first,0)).rgb;
    float3 b = 255*low.Load(int3(last.x,first.y,0)).rgb;
    float3 c = 255*low.Load(int3(first.x,last.y,0)).rgb;
    float3 d = 255*low.Load(int3(last,0)).rgb;
    float4 w = phase.y==1 ?
        (phase.x==1 ? float4(.03265842,.03265842,.03265842,.03265842) :
                      float4(.03641501,.00943048,.03641501,.00943048)) :
        (phase.x==1 ? float4(.03641501,.03641501,.00943048,.00943048) :
                      float4(-.08949279,.02547193,.02547193,-.01227994));
    float3 value = round(Pixel(p));
    float3 residual = w.x*(a-value)+w.y*(b-value)+w.z*(c-value)+w.w*(d-value);
    return float4(saturate((value+clamp(residual,-16,16))/255),1);
}
#elif defined(DELTA_AA)
float2 Gradient(int2 p)
{
    // Clamp the derivative's centre before sampling its neighbours. The
    // 5x5 signed box average then preserves opposing gradients on thin lines.
    p = clamp(p,int2(0,0),int2(gOut.xy)-1);
    // A half-texel bilinear sample averages a 2x2 quad. The four
    // differences reproduce the separable Sobel coefficients (1,2,1)/8.
    float2 uv = float2(p)*gOut.zw;
    float a = LumaOf(image.SampleLevel(gLinear,uv,0).rgb);
    float b = LumaOf(image.SampleLevel(gLinear,uv,0,int2(1,0)).rgb);
    float c = LumaOf(image.SampleLevel(gLinear,uv,0,int2(0,1)).rgb);
    float d = LumaOf(image.SampleLevel(gLinear,uv,0,int2(1,1)).rgb);
    return 127.5*float2(b+d-a-c,c+d-a-b);
}

float4 main(float4 position : SV_Position) : SV_Target
{
    int2 p = int2(position.xy);
    float3 value = Pixel(p);
    float2 slope = Gradient(p);
    float2 v = abs(slope);
    float mag = length(slope);
    float angle = min(v.x,v.y)/max(1e-6,max(v.x,v.y));
    float amount = .45*saturate((mag-8)/24)*saturate((angle-.12)/.4);
    [branch] if (amount>0) {
        float2 total = 0;
        float sum = 0;
        // Share the 36 overlapping quadrants across 25 gradients. The
        // boundary loop clamps each gradient centre before differentiation.
        if (all(p>=2) && all(p<int2(gOut.xy)-2)) {
            float q[6][6];
            float2 uv = float2(p)*gOut.zw;
            [unroll] for (int y=0;y<6;++y) {
                [unroll] for (int x=0;x<6;++x) {
                    q[y][x] = LumaOf(image.SampleLevel(gLinear,uv,0,int2(x-2,y-2)).rgb);
                }
            }
            [unroll] for (int j=0;j<5;++j) {
                [unroll] for (int i=0;i<5;++i) {
                    float a=q[j][i], b=q[j][i+1], c=q[j+1][i], d=q[j+1][i+1];
                    float2 g = 127.5*float2(b+d-a-c,c+d-a-b);
                    total += g;
                    sum += length(g);
                }
            }
        } else {
            [loop] for (int y=-2;y<=2;++y) {
                [loop] for (int x=-2;x<=2;++x) {
                    float2 g = Gradient(p+int2(x,y));
                    total += g;
                    sum += length(g);
                }
            }
        }
        amount *= saturate((length(total)/max(sum,1e-6)-.60)/.32);
        float2 along = float2(-slope.y,slope.x)/mag;
        float3 a = image.SampleLevel(gLinear,(position.xy-along)*gOut.zw,0).rgb;
        float3 b = image.SampleLevel(gLinear,(position.xy+along)*gOut.zw,0).rgb;
        value = lerp(value,127.5*(a+b),amount);
    }
    return float4(value/255,1);
}
#else
float4 main(float4 position : SV_Position) : SV_Target
{
    const float kernel[3] = { .49911642, .22851215, .02192964 };
    int2 p = int2(position.xy);
    float3 value = Pixel(p);
    float high = 0, lowY = 255, blurred = 0;
    [unroll] for (int y=-2;y<=2;++y) {
        [unroll] for (int x=-2;x<=2;++x) {
            float l = LumaOf(Pixel(p+int2(x,y)));
            blurred += l*kernel[abs(x)]*kernel[abs(y)];
            if (abs(x)<=1 && abs(y)<=1) {
                lowY = min(lowY,l);
                high = max(high,l);
            }
        }
    }
    float luma = LumaOf(value);
    float detail = luma-blurred;
    float range = high-lowY;
    float change = .225*saturate((range-4)/12)*sign(detail)*max(0,abs(detail)-.75);
    float limit = min(.15*range,8);
    float floorY = max(max(lowY-luma,-limit),-min(value.r,min(value.g,value.b)));
    float ceiling = min(min(high-luma,limit),255-max(value.r,max(value.g,value.b)));
    return float4((value+clamp(change,floorY,ceiling))/255,1);
}
#endif
