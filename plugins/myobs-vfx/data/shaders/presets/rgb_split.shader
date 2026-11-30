//! RGB Split
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float amount<string label = "Distance (px)"; string widget_type = "slider"; float minimum = 0.0; float maximum = 60.0; float step = 0.5;> = 8.0;
uniform float angle<string label = "Angle"; string widget_type = "slider"; float minimum = -180.0; float maximum = 180.0; float step = 1.0;> = 0.0;
uniform float wobble<string label = "Wobble"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.0;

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
	float a = radians(angle) + wobble * sin(elapsed_time * 3.0) * 1.5;
	float amt = amount * (1.0 + wobble * 0.5 * sin(elapsed_time * 7.0));
	float2 d = float2(cos(a), sin(a)) * amt * uv_pixel_interval;
	float4 r = image.Sample(textureSampler, v_in.uv + d);
	float4 g = image.Sample(textureSampler, v_in.uv);
	float4 b = image.Sample(textureSampler, v_in.uv - d);
	float alpha = max(max(r.a, g.a), b.a);
	return float4(r.r, g.g, b.b, alpha);
}
