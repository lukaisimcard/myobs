//! Cartoon
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform int levels<string label = "Color levels"; string widget_type = "slider"; int minimum = 2; int maximum = 16; int step = 1;> = 6;
uniform float edge<string label = "Edge sensitivity"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.35;
uniform float edge_width<string label = "Edge width (px)"; string widget_type = "slider"; float minimum = 0.5; float maximum = 4.0; float step = 0.1;> = 1.2;
uniform float saturation<string label = "Saturation"; string widget_type = "slider"; float minimum = 0.0; float maximum = 2.0; float step = 0.01;> = 1.3;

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
	float4 src = image.Sample(textureSampler, v_in.uv);
	float3 rgb = unpremul(src);
	/* light smoothing first */
	float2 e = uv_pixel_interval * edge_width;
	float3 sm = (rgb * 2.0 + unpremul(image.Sample(textureSampler, v_in.uv + float2(e.x, 0.0))) +
		     unpremul(image.Sample(textureSampler, v_in.uv - float2(e.x, 0.0))) +
		     unpremul(image.Sample(textureSampler, v_in.uv + float2(0.0, e.y))) +
		     unpremul(image.Sample(textureSampler, v_in.uv - float2(0.0, e.y)))) / 6.0;
	float n = (float)max(levels, 2) - 1.0;
	float3 q = floor(sm * n + 0.5) / n;
	float g = luma(q);
	q = saturate(lerp(g.xxx, q, saturation));
	float gx = L(v_in.uv + float2(e.x, 0.0)) - L(v_in.uv - float2(e.x, 0.0));
	float gy = L(v_in.uv + float2(0.0, e.y)) - L(v_in.uv - float2(0.0, e.y));
	float ed = smoothstep(0.5 - edge * 0.45, 0.55 - edge * 0.45, sqrt(gx * gx + gy * gy) * 2.0);
	q *= 1.0 - ed;
	return float4(q * src.a, src.a);
}
