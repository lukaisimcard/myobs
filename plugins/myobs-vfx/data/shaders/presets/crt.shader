//! CRT Monitor
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float curvature<string label = "Curvature"; string widget_type = "slider"; float minimum = 0.0; float maximum = 0.5; float step = 0.005;> = 0.12;
uniform float scan<string label = "Scan lines"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.35;
uniform float mask<string label = "Shadow mask"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.3;
uniform float bleed<string label = "Color bleed (px)"; string widget_type = "slider"; float minimum = 0.0; float maximum = 4.0; float step = 0.05;> = 1.0;
uniform float vignette_amount<string label = "Vignette"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.4;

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
	float2 p = v_in.uv * 2.0 - 1.0;
	p *= 1.0 + curvature * dot(p.yx, p.yx) * 0.5;
	float2 uv = p * 0.5 + 0.5;
	if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0)
		return float4(0.0, 0.0, 0.0, 1.0);
	float2 b = float2(bleed * uv_pixel_interval.x, 0.0);
	float r = image.Sample(textureSampler, uv + b).r;
	float g = image.Sample(textureSampler, uv).g;
	float bl = image.Sample(textureSampler, uv - b).b;
	float a = image.Sample(textureSampler, uv).a;
	float3 c = float3(r, g, bl);
	c *= 1.0 - scan * (0.5 + 0.5 * cos(uv.y * uv_size.y * 3.14159 * 2.0 / 3.0));
	int col = (int)fmod(v_in.uv.x * uv_size.x, 3.0);
	float3 m = col == 0 ? float3(1.0, 0.6, 0.6) : (col == 1 ? float3(0.6, 1.0, 0.6) : float3(0.6, 0.6, 1.0));
	c *= lerp(float3(1.0, 1.0, 1.0), m, mask);
	c *= 1.0 - vignette_amount * dot(p, p) * 0.35;
	return float4(c, max(a, 1.0));
}
