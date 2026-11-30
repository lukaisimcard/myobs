//! Edge Detect
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float strength<string label = "Strength"; string widget_type = "slider"; float minimum = 0.1; float maximum = 8.0; float step = 0.05;> = 2.0;
uniform float mix_original<string label = "Keep original"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.0;
uniform float4 edge_color<string label = "Edge color"; string widget_type = "color";> = {0.200, 1.000, 1.000, 1.000};
uniform float4 bg_color<string label = "Background"; string widget_type = "color";> = {0.000, 0.000, 0.000, 1.000};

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

float L(float2 uv)
{
	return luma(image.Sample(textureSampler, uv).rgb);
}

float4 mainImage(VertData v_in) : TARGET
{
	float2 e = uv_pixel_interval;
	float tl = L(v_in.uv + float2(-e.x, -e.y)), t = L(v_in.uv + float2(0.0, -e.y)), tr = L(v_in.uv + float2(e.x, -e.y));
	float l = L(v_in.uv + float2(-e.x, 0.0)), r = L(v_in.uv + float2(e.x, 0.0));
	float bl = L(v_in.uv + float2(-e.x, e.y)), b = L(v_in.uv + float2(0.0, e.y)), br = L(v_in.uv + float2(e.x, e.y));
	float gx = -tl - 2.0 * l - bl + tr + 2.0 * r + br;
	float gy = -tl - 2.0 * t - tr + bl + 2.0 * b + br;
	float g = saturate(sqrt(gx * gx + gy * gy) * strength);
	float4 src = image.Sample(textureSampler, v_in.uv);
	float3 base = lerp(bg_color.rgb * src.a, src.rgb, mix_original);
	return float4(lerp(base, edge_color.rgb * src.a, g * edge_color.a), src.a);
}
