//! Rainbow
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float strength<string label = "Strength"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.5;
uniform float speed<string label = "Speed"; string widget_type = "slider"; float minimum = -5.0; float maximum = 5.0; float step = 0.01;> = 0.5;
uniform float scale<string label = "Band size"; string widget_type = "slider"; float minimum = 0.1; float maximum = 5.0; float step = 0.01;> = 1.0;
uniform float angle<string label = "Angle"; string widget_type = "slider"; float minimum = -180.0; float maximum = 180.0; float step = 1.0;> = 30.0;
uniform bool hue_shift<string label = "Shift hue instead of tint";> = false;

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

float3 hue(float h)
{
	return saturate(abs(frac(h + float3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0);
}

float3 rgb2hsv(float3 c)
{
	float4 K = float4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
	float4 p = c.g < c.b ? float4(c.bg, K.wz) : float4(c.gb, K.xy);
	float4 q = c.r < p.x ? float4(p.xyw, c.r) : float4(c.r, p.yzx);
	float d = q.x - min(q.w, q.y);
	return float3(abs(q.z + (q.w - q.y) / (6.0 * d + 1e-10)), d / (q.x + 1e-10), q.x);
}

float3 hsv2rgb(float3 c)
{
	return c.z * lerp(float3(1.0, 1.0, 1.0), hue(c.x), c.y);
}

float4 mainImage(VertData v_in) : TARGET
{
	float4 src = image.Sample(textureSampler, v_in.uv);
	float3 rgb = unpremul(src);
	float a = radians(angle);
	float h = dot(v_in.uv - 0.5, float2(cos(a), sin(a))) / scale + elapsed_time * speed * 0.2;
	float3 o;
	if (hue_shift) {
		float3 hsv = rgb2hsv(rgb);
		hsv.x = frac(hsv.x + h);
		o = lerp(rgb, hsv2rgb(hsv), strength);
	} else {
		o = lerp(rgb, rgb * hue(h) * 1.6, strength);
	}
	return float4(saturate(o) * src.a, src.a);
}
