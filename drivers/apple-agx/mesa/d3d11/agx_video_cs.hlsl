/*
 * The D3D11 video processor's compute shader (agx_d3d11_video.cpp); its
 * constants are struct agx_video_constants (agx_video_math.h).  Compiled by
 * fxc and scripts/embed-video-cs.py into agx_video_cs.h.
 *
 * SPDX-License-Identifier: MIT
 */
cbuffer constants : register(b0) {
   float4 map_u, map_v;
   float4 clamp_luma, clamp_chroma;
   float4 scale_luma, scale_chroma;
   float4 to_rgb[3];
   float4 primaries[3];
   float4 output;
   float4 fill;
   int4 area;
   int4 mode;
};
Texture2D<float4> plane0 : register(t0);
Texture2D<float4> plane1 : register(t1);
SamplerState bilinear : register(s0);
RWTexture2D<unorm float4> target : register(u0);

float4 content(float2 position)
{
   float2 texel = float2(dot(map_u.xyz, float3(position, 1)), dot(map_v.xyz, float3(position, 1)));
   float4 value = plane0.SampleLevel(bilinear,
      clamp(texel, clamp_luma.xy, clamp_luma.zw) * scale_luma.xy, 0);
   [branch] if (scale_chroma.z != 0) {
      float2 chroma = plane1.SampleLevel(bilinear,
         clamp(texel * 0.5 + scale_luma.zw, clamp_chroma.xy, clamp_chroma.zw) * scale_chroma.xy, 0).xy;
      value = float4(value.x, chroma, 1);
   }
   return value;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
   if (any(int2(id.xy) >= area.zw))
      return;
   int2 pixel = int2(id.xy) + area.xy;
   float4 result = fill;
   [branch] if (mode.x == 0) {
      int2 taps = int2(map_u.w, map_v.w);
      float4 sum = 0;
      [loop] for (int y = 0; y < taps.y; ++y)
         [loop] for (int x = 0; x < taps.x; ++x)
            sum += content(float2(pixel) + (float2(x, y) + 0.5) / float2(taps));
      sum /= float(taps.x * taps.y);
      float4 value = float4(sum.xyz, 1);
      float3 rgb = float3(dot(to_rgb[0], value), dot(to_rgb[1], value), dot(to_rgb[2], value));
      [branch] if (scale_chroma.w != 0) {
         /* display-referred SDR: gamma 2.2 to linear light and back */
         float4 light = float4(pow(saturate(rgb), 2.2), 1);
         light.xyz = float3(dot(primaries[0], light), dot(primaries[1], light), dot(primaries[2], light));
         rgb = pow(saturate(light.xyz), 1 / 2.2);
      }
      result.xyz = saturate(rgb) * output.x + output.y;
      result.w = 1;
      [branch] if (mode.y != 0) {
         float alpha = output.z * (output.w != 0 ? sum.w : 1);
         result.xyz = lerp(target[pixel - mode.zw].xyz, result.xyz, alpha);
      }
   }
   target[pixel - mode.zw] = result;
}
