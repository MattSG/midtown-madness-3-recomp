/* MM3 extended-distance air and destination-alpha horizon composition. */
#ifdef SDLGPU
#include "nv2a_bindings.hlsli"
PS_SAMP(DepthS, 0);
#else
#define CBUF(n) register(b##n)
#define PS_TEX(type, name, n) type name : register(t##n)
#endif
cbuffer Fog : CBUF(0) { float4 band; float4 colour; float4 sky; float4 effects; };
#if FOG_MSAA
Texture2DMS<float> Depth : register(t0);
#else
PS_TEX(Texture2D<float>, Depth, 0);
#endif
float4 fog_vs(uint id : SV_VertexID) : SV_Position {
  float2 p = float2((id << 1) & 2, id & 2);
  return float4(p * float2(2,-2) + float2(-1,1), 0, 1);
}
float fog_depth(int2 p, uint sample) {
#if FOG_MSAA
  return Depth.Load(p, sample);
#else
  return Depth.Load(int3(p, 0));
#endif
}

/* Depth-only contact occlusion. Opposite taps cancel depth gradients on
 * planar geometry. Reject large discontinuities to bound silhouette halos. */
float contact_pair(int2 p, int2 d, int2 limit, float centre, uint sample) {
  float a = (centre - fog_depth(clamp(p + d, int2(0,0), limit), sample)) * band.z;
  float b = (centre - fog_depth(clamp(p - d, int2(0,0), limit), sample)) * band.z;
  float discontinuity = max(abs(a), abs(b));
  return smoothstep(.12, .7, a + b) * (1.0 - smoothstep(1.5, 3.0, discontinuity));
}

#if FOG_MSAA
float4 fog_ps(float4 p : SV_Position, uint sample : SV_SampleIndex) : SV_Target {
#else
float4 fog_ps(float4 p : SV_Position) : SV_Target {
  uint sample = 0;
#endif
  float z = fog_depth(int2(p.xy), sample);
  if (colour.a > 0) {
    float a = z >= 0.99999 ? 1 : 0;
    if (sky.w > 0) {
      float t = saturate(dot(float3(p.xy,1),sky.xyz) * sky.w);
      a *= t*t*(3-2*t);
    }
    return float4(0,0,0,a);
  }
  if (z >= 0.99999) return float4(colour.rgb,band.w);
  float x = saturate((z * band.z - band.x) * band.y);
  float fog = 1.0 - exp2(-6.643856 * effects.x * x * x);
  float metres = z * band.z;
  [branch] if (effects.y <= 0 || metres < 1 || metres >= 85) return float4(colour.rgb, fog);
  int radius = int(clamp(effects.w * .3 / metres, 1, max(1, effects.w / 65)));
  int diagonal = max(1, int(radius * .707));
  int2 pixel = int2(p.xy), limit = int2(effects.zw) - 1;
  float occ = contact_pair(pixel, int2(radius,0), limit, z, sample)
            + contact_pair(pixel, int2(0,radius), limit, z, sample)
            + contact_pair(pixel, int2(diagonal,diagonal), limit, z, sample)
            + contact_pair(pixel, int2(diagonal,-diagonal), limit, z, sample);
  float alpha = fog + (1.0 - fog) * (.25 * effects.y * occ * (1.0 - smoothstep(50,85,metres)));
  return float4(colour.rgb * (fog / max(alpha, 1e-6)), alpha);
}
