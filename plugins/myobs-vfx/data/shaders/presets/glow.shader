//! Glow
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float radius<string label = "Radius (px)"; string widget_type = "slider"; float minimum = 1.0; float maximum = 60.0; float step = 0.5;> = 12.0;
uniform float intensity<string label = "Intensity"; string widget_type = "slider"; float minimum = 0.0; float maximum = 4.0; float step = 0.01;> = 1.2;
uniform float threshold<string label = "Threshold"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.55;
uniform float4 tint<string label = "Tint"; string widget_type = "color";> = {1.000, 1.000, 1.000, 1.000};

float hash12(float2 p)
{
	return frac(sin(dot(p, float2(12.9898, 78.233))) * 43758.5453);
}

float3 unpremul(float4 c)
{
	return c.a > 0.0001 ? c.rgb / c.a : float3(0.0, 0.0, 0.0);
}

float luma(float3 c)
{
	return dot(c, float3(0.299, 0.587, 0.114));
}

float4 mainImage(VertData v_in) : TARGET
{
	float4 src = image.Sample(textureSampler, v_in.uv);
	float3 acc = float3(0.0, 0.0, 0.0);
	float wsum = 0.0;
	/* 3 rings x 12 taps, weighted by distance */
	for (int ring = 1; ring <= 3; ring++) {
		float rr = radius * (float)ring / 3.0;
		float w = 1.0 / (float)ring;
		for (int k = 0; k < 12; k++) {
			float a = (float)k * 0.5235988 + (float)ring * 0.3;
			float3 c = image.Sample(textureSampler, v_in.uv + float2(cos(a), sin(a)) * rr * uv_pixel_interval).rgb;
			acc += max(c - threshold, 0.0) * w;
			wsum += w;
		}
	}
	float3 glow = acc / wsum * intensity * 3.0 * tint.rgb;
	float a = saturate(max(src.a, luma(glow)));
	return float4(src.rgb + glow * (1.0 - src.a * 0.5), a);
}
