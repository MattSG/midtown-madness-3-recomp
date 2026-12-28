/* MM3's end-of-scene pass, drawn after the last 3D draw and before the name tags and the HUD:
 * ambient occlusion with bounced light and sun contact shadows, sun shafts, bloom, debanding and edge smoothing.
 * Single frame: nothing depends on motion vectors or on the previous image. */
#include "nv2a_bindings.hlsli"
cbuffer Post : CBUF(0) {
  float4 size;     /* full image: width, height, 1/width, 1/height */
  float4 proj;     /* 1/projection x, 1/projection y, metres per depth unit, pixels per metre at 1 m */
  float4 sun;      /* view-space direction to the sun, contact shadow strength */
  float4 disc;     /* the sun's disc in the image, shaft strength */
  float4 amount;   /* occlusion, bounce, bloom, light pass divisor */
  float4 source;   /* the filter source: 1/width, 1/height, first bloom level, debanding */
};
PS_TEX(Texture2D<float>, Depth, 0);  PS_SAMP(DepthS, 0);
PS_TEX(Texture2D, Scene, 1);         PS_SAMP(SceneS, 1);
PS_TEX(Texture2D, Light, 2);         PS_SAMP(LightS, 2);
PS_TEX(Texture2D, Bloom, 3);         PS_SAMP(BloomS, 3);
PS_TEX(Texture2D, Shafts, 4);        PS_SAMP(ShaftsS, 4);

struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V post_vs(uint id : SV_VertexID) {
  V o; float2 p = float2((id << 1) & 2, id & 2);
  o.uv = p; o.pos = float4(p * float2(2,-2) + float2(-1,1), 0, 1);
  return o;
}

static const float SKY = .99999;
static const float PI = 3.14159265;
float luma(float3 c) { return dot(c, float3(.299,.587,.114)); }
float depth_at(int2 p) { return Depth.Load(int3(clamp(p, int2(0,0), int2(size.xy) - 1), 0)); }
float3 view_at(int2 p) {
  float2 uv = (float2(p) + .5) * size.zw;
  float z = depth_at(p) * proj.z;
  return float3((uv * float2(2,-2) + float2(-1,1)) * proj.xy * z, z);
}
float ign(float2 p) { return frac(52.9829189 * frac(dot(p, float2(.06711056,.00583715)))); }

/* ---- occlusion, bounced light and contact shadows (half size above 1080 lines) ----
 * A 32-sector visibility bitmask per slice (Therrien et al. 2023): every sample covers the sectors between its
 * front and an assumed back 0.4 m behind it, so thin poles and railings do not shade like walls. The light of
 * the sectors a sample newly covers is the light it bounces. */
static const int SLICES = 2, STEPS = 6;
static const float RADIUS = 2.2, THICKNESS = .4;

uint sectors(float a, float b) {
  uint first = uint(saturate(min(a,b)) * 32);
  uint count = uint(ceil(saturate(max(a,b)) * 32)) - min(first, uint(ceil(saturate(max(a,b)) * 32)));
  return count == 0 ? 0u : (0xFFFFFFFFu >> (32 - min(count, 32u))) << min(first, 31u);
}

float3 normal_at(int2 p, float3 c) {
  float3 r = view_at(p + int2(1,0)) - c, l = c - view_at(p - int2(1,0));
  float3 d = view_at(p + int2(0,1)) - c, u = c - view_at(p - int2(0,1));
  float3 n = normalize(cross(abs(d.z) < abs(u.z) ? d : u, abs(r.z) < abs(l.z) ? r : l));
  return dot(n, c) > 0 ? -n : n;
}

float contact_shadow(float3 c, float3 n, float jitter) {
  float facing = dot(n, sun.xyz);
  if (sun.w <= 0 || facing <= .03 || c.z > 60) return 1;
  float3 start = c + n * (.015 + c.z * .0015);
  float reach = .7, hit = 0;
  [loop] for (int i = 0; i < 14; ++i) {
    float t = (i + jitter) / 14;
    float3 s = start + sun.xyz * reach * t * t;
    if (s.z <= .2) break;
    float2 uv = s.xy / (proj.xy * s.z) * float2(.5,-.5) + .5;
    if (any(uv <= 0) || any(uv >= 1)) break;
    float behind = s.z - depth_at(int2(uv * size.xy)) * proj.z;
    if (behind > .012 + c.z * .001 && behind < .35) { hit = 1 - t * .5; break; }
  }
  return 1 - sun.w * hit * smoothstep(.03, .2, facing) * smoothstep(60, 35, c.z);
}

float4 light_ps(V i) : SV_Target {
  int div = int(amount.w);
  int2 low = int2(i.pos.xy), p = low * div + div / 2;
  if (depth_at(p) >= SKY) return float4(0,0,0,1);
  float3 c = view_at(p);
  if (c.z < .3 || c.z > 150) return float4(0,0,0,1);
  float3 n = normal_at(p, c), v = normalize(-c);
  float turn = float((((low.x + low.y) & 3) << 2) + (low.x & 3)) / 16, jitter = (float((low.y - low.x) & 3) + .5) / 4;
  /* What the game already shades is not lit by the sun a second time. */
  float shadow = lerp(1, contact_shadow(c, n, jitter),
                      smoothstep(.1, .35, luma(Scene.SampleLevel(SceneS, (float2(p) + .5) * size.zw, 0).rgb)));
  float reach = min(RADIUS * proj.w / c.z, size.y * .25);
  float open = 0;
  float3 bounce = 0;
  if (reach < 2 || amount.x + amount.y <= 0) return float4(0,0,0,shadow);
  for (int s = 0; s < SLICES; ++s) {
    float2 dir; sincos((s + turn) * PI / SLICES, dir.y, dir.x);
    float3 d3 = float3(dir.x, -dir.y, 0);                       /* pixels grow downwards, the view up */
    float3 ortho = d3 - v * dot(d3, v), axis = normalize(cross(d3, v));
    float3 pn = n - axis * dot(n, axis);
    float tilt = sign(dot(ortho, pn)) * acos(clamp(dot(pn, v) / max(length(pn), 1e-4), -1, 1));
    uint covered = 0;
    for (int side = -1; side <= 1; side += 2)
      for (int k = 0; k < STEPS; ++k) {
        float t = (k + jitter) / STEPS;
        int2 q = p + int2(round(dir * side * (1.5 * div + t * t * reach)));
        if (any(q < 0) || any(q >= int2(size.xy))) break;
        float3 to = view_at(q) - c;
        float len = length(to);
        /* Ease samples out towards the radius instead of cutting them off; what does not rise from the
         * surface cannot shade it (whole pixels stray from the slice, which darkened flat ground). */
        if (len > RADIUS * (.6 + .9 * jitter) || dot(to, n) < len * .04) continue;
        float front = acos(clamp(dot(to / len, v), -1, 1));
        float back = acos(clamp(dot(normalize(to - v * THICKNESS), v), -1, 1));
        uint bits = sectors((side * front - tilt) / PI + .5, (side * back - tilt) / PI + .5);
        uint fresh = bits & ~covered;
        if (fresh != 0 && amount.y > 0) {
          float3 lit = Scene.SampleLevel(SceneS, (float2(q) + .5) * size.zw, 0).rgb;
          bounce += lit * lit * (countbits(fresh) / 32.0) * saturate(dot(n, to / len));
        }
        covered |= bits;
      }
    open += 1 - countbits(covered) / 32.0;
  }
  float far = smoothstep(150, 70, c.z);
  float ao = lerp(1, open / SLICES, amount.x * far);
  return float4(bounce / SLICES * amount.y * far, ao * shadow);
}

/* One 4x4 pattern of the noise above, along the pixel's own plane (inverse depth is linear on screen). */
float4 blur_ps(V i) : SV_Target {
  int div = int(amount.w);
  int2 low = int2(i.pos.xy), p = low * div + div / 2, top = int2(size.xy) / div - 1;
  float z = depth_at(p);
  if (z >= SKY) return float4(0,0,0,1);
  float w = 1 / max(z, 1e-7);
  float r = 1 / max(depth_at(p + int2(div,0)), 1e-7) - w, l = w - 1 / max(depth_at(p - int2(div,0)), 1e-7);
  float d = 1 / max(depth_at(p + int2(0,div)), 1e-7) - w, u = w - 1 / max(depth_at(p - int2(0,div)), 1e-7);
  float2 slope = float2(abs(r) < abs(l) ? r : l, abs(d) < abs(u) ? d : u);
  float4 sum = 0; float total = 0;
  for (int y = -2; y <= 2; ++y)
    for (int x = -2; x <= 2; ++x) {
      int2 q = clamp(low + int2(x,y), int2(0,0), top);
      float e = 1 / max(depth_at(q * div + div / 2), 1e-7) - (w + dot(slope, float2(x,y)));
      /* The outer ring counts half: five taps wide, one noise period in weight. */
      float k = (abs(x) == 2 ? .5 : 1) * (abs(y) == 2 ? .5 : 1) * saturate(1 - abs(e) / (w * .03)) + 1e-5;
      sum += Light.Load(int3(q,0)) * k; total += k;
    }
  return sum / total;
}

float4 light_for(int2 p) {
  int div = int(amount.w);
  if (div == 1) return Light.Load(int3(p,0));
  float z = depth_at(p); float2 at = (float2(p) + .5) / div - .5; int2 b = int2(floor(at)); float2 f = at - b;
  int2 top = int2(size.xy) / div - 1;
  float4 sum = 0; float total = 0;
  for (int k = 0; k < 4; ++k) {
    int2 o = int2(k & 1, k >> 1), q = clamp(b + o, int2(0,0), top);
    float2 e = o ? f : 1 - f;
    float s = depth_at(q * div + div / 2);
    float weight = (e.x * e.y + .01) * (1e-4 + saturate(1 - abs(s - z) / (z * .05)));
    sum += Light.Load(int3(q,0)) * weight; total += weight;
  }
  return sum / total;
}

/* ---- sun shafts: the bright sky around the sun smeared away from it, quarter size ---- */
float4 shafts_ps(V i) : SV_Target {
  const int N = 48;
  float2 hop = (disc.xy - i.uv) / N, uv = i.uv + hop * ign(i.pos.xy);
  float3 sum = 0;
  for (int k = 0; k < N; ++k, uv += hop) {
    if (any(uv < 0) || any(uv > 1)) break;
    if (Depth.SampleLevel(DepthS, uv, 0) < SKY) continue;
    float3 c = Scene.SampleLevel(SceneS, uv, 0).rgb;
    float2 off = (uv - disc.xy) * size.xy * size.w;
    sum += c * c * smoothstep(.6, .95, luma(c)) * exp(-dot(off, off) * 12);
  }
  return float4(sum / N * .2, 1);
}

/* ---- bloom ---- */
float3 bright(float2 uv) {
  float3 c = Scene.SampleLevel(SceneS, uv, 0).rgb;
  if (source.z <= 0) return c;
  c *= c;                                                    /* roughly linear light from here on */
  float l = luma(c), knee = saturate((l - .6) / .35);   /* light, not sunlit stone */
  return c * knee * knee;
}
float4 down_ps(V i) : SV_Target {
  float2 t = source.xy;
  float3 c = bright(i.uv) * .125;
  c += (bright(i.uv + t * float2(-1,-1)) + bright(i.uv + t * float2(1,-1)) +
        bright(i.uv + t * float2(-1,1)) + bright(i.uv + t * float2(1,1))) * .125;
  c += (bright(i.uv + t * float2(-2,-2)) + bright(i.uv + t * float2(2,-2)) +
        bright(i.uv + t * float2(-2,2)) + bright(i.uv + t * float2(2,2))) * .03125;
  c += (bright(i.uv + t * float2(-2,0)) + bright(i.uv + t * float2(2,0)) +
        bright(i.uv + t * float2(0,-2)) + bright(i.uv + t * float2(0,2))) * .0625;
  return float4(c, 1);
}
float4 up_ps(V i) : SV_Target {
  float2 t = source.xy;
  float3 c = 0;
  for (int y = -1; y <= 1; ++y)
    for (int x = -1; x <= 1; ++x)
      c += Scene.SampleLevel(SceneS, i.uv + t * float2(x,y), 0).rgb * (2 - abs(x)) * (2 - abs(y)) / 16;
  return float4(c * .65, 1);   /* wider rings weigh less: a glow, not a veil */
}

/* ---- everything onto the scene ---- */
float4 compose_ps(V i) : SV_Target {
  int2 p = int2(i.pos.xy);
  float4 scene = Scene.Load(int3(p,0));
  float3 c = scene.rgb;
  float noise = ign(i.pos.xy);
  if (source.w > 0) {
    /* Steps of one or two levels over a smooth surface are banding: average across them. */
    float turn = noise * 2 * PI, reach = (.35 + .65 * ign(i.pos.yx + 17)) * size.y * .016;
    float2 a = float2(cos(turn), sin(turn)) * reach;
    float3 s0 = Scene.Load(int3(clamp(p + int2(a), int2(0,0), int2(size.xy) - 1),0)).rgb;
    float3 s1 = Scene.Load(int3(clamp(p - int2(a), int2(0,0), int2(size.xy) - 1),0)).rgb;
    float3 s2 = Scene.Load(int3(clamp(p + int2(-a.y,a.x), int2(0,0), int2(size.xy) - 1),0)).rgb;
    float3 s3 = Scene.Load(int3(clamp(p + int2(a.y,-a.x), int2(0,0), int2(size.xy) - 1),0)).rgb;
    float3 off = max(max(abs(s0 - c), abs(s1 - c)), max(abs(s2 - c), abs(s3 - c)));
    if (max(off.r, max(off.g, off.b)) < 2.6 / 255) c = (s0 + s1 + s2 + s3) * .25;
  }
  if (amount.x + amount.y + sun.w > 0) {
    float4 light = light_for(p);
    /* Lamps, lit windows and glints are their own light: they are not shaded. */
    c *= lerp(light.a, 1, .7 * smoothstep(.55, 1, luma(c)));
    float3 albedo = c / max(max(c.r, max(c.g, c.b)), .3) * .7;
    c = sqrt(c * c + light.rgb * albedo);
  }
  if (disc.z > 0) c = sqrt(c * c + (1 - c * c) * saturate(Shafts.SampleLevel(ShaftsS, i.uv, 0).rgb * disc.z));
  if (amount.z > 0) {
    c = sqrt(c * c + (1 - c * c) * saturate(Bloom.SampleLevel(BloomS, i.uv, 0).rgb * amount.z * .4));   /* six levels summed */
    c = min(c, .78) + .22 * (1 - exp(-max(c - .78, 0) / .22));   /* a shoulder instead of a clip */
  }
  c += (noise + ign(i.pos.xy + 31.7) - 1) / 255 * (source.w > 0);
  return float4(c, scene.a);
}

/* ---- edge smoothing, after FXAA (Lottes): blend across the local edge by the distance to its ends ---- */
float edge_luma(float2 uv) { return luma(Scene.SampleLevel(SceneS, uv, 0).rgb); }
float4 aa_ps(V i) : SV_Target {
  float2 t = size.zw, uv = i.uv;
  float4 centre = Scene.SampleLevel(SceneS, uv, 0);
  float m = luma(centre.rgb);
  float n = edge_luma(uv + float2(0,-t.y)), s = edge_luma(uv + float2(0,t.y));
  float w = edge_luma(uv + float2(-t.x,0)), e = edge_luma(uv + float2(t.x,0));
  float hi = max(m, max(max(n,s), max(w,e))), lo = min(m, min(min(n,s), min(w,e))), range = hi - lo;
  if (range < max(.03, hi * .11)) return centre;
  float nw = edge_luma(uv - t), se = edge_luma(uv + t);
  float ne = edge_luma(uv + float2(t.x,-t.y)), sw = edge_luma(uv + float2(-t.x,t.y));
  bool flat_ = abs(nw + sw - 2 * w) + 2 * abs(n + s - 2 * m) + abs(ne + se - 2 * e) >=
               abs(nw + ne - 2 * n) + 2 * abs(w + e - 2 * m) + abs(sw + se - 2 * s);
  float blend = saturate(abs((2 * (n + s + w + e) + nw + ne + sw + se) / 12 - m) / range);
  blend = blend * blend * (3 - 2 * blend); blend = blend * blend * .7;
  float a = flat_ ? n : w, b = flat_ ? s : e, step_ = flat_ ? t.y : t.x;
  float ga = abs(a - m), gb = abs(b - m);
  if (ga >= gb) { step_ = -step_; b = a; }
  float edge = (m + b) * .5, limit = max(ga, gb) * .25;
  float2 along = flat_ ? float2(t.x,0) : float2(0,t.y), at = uv + (flat_ ? float2(0,step_) : float2(step_,0)) * .5;
  static const float hops[9] = {1,1,1,1.5,2,2,2,4,8};
  float2 pa = at, pb = at; float da = 0, db = 0; bool ea = false, eb = false;
  [loop] for (int k = 0; k < 9 && !(ea && eb); ++k) {
    if (!ea) { pa -= along * hops[k]; da = edge_luma(pa) - edge; ea = abs(da) >= limit; }
    if (!eb) { pb += along * hops[k]; db = edge_luma(pb) - edge; eb = abs(db) >= limit; }
  }
  float la = flat_ ? uv.x - pa.x : uv.y - pa.y, lb = flat_ ? pb.x - uv.x : pb.y - uv.y;
  float ending = la < lb ? da : db;
  float offset = (ending < 0) != (m - edge < 0) ? .5 - min(la, lb) / (la + lb) : 0;
  offset = max(offset, blend);
  uv += flat_ ? float2(0, offset * step_) : float2(offset * step_, 0);
  return float4(Scene.SampleLevel(SceneS, uv, 0).rgb, centre.a);
}
