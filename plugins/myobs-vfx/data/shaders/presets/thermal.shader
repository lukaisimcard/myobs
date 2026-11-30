//! Thermal
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float contrast<string label = "Contrast"; string widget_type = "slider"; float minimum = 0.2; float maximum = 4.0; float step = 0.01;> = 1.2;
uniform float offset<string label = "Offset"; string widget_type = "slider"; float minimum = -1.0; float maximum = 1.0; float step = 0.01;> = 0.0;
uniform float blur<string label = "Blur (px)"; string widget_type = "slider"; float minimum = 0.0; float maximum = 8.0; float step = 0.1;> = 1.5;
uniform bool invert<string label = "Invert";> = false;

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

float3 palette(float t)
{
	/* black - blue - magenta - red - orange - yellow - white */
	float3 c0 = float3(0.0, 0.0, 0.0), c1 = float3(0.1, 0.0, 0.6), c2 = float3(0.7, 0.0, 0.7);
	float3 c3 = float3(1.0, 0.1, 0.0), c4 = float3(1.0, 0.6, 0.0), c5 = float3(1.0, 1.0, 0.2), c6 = float3(1.0, 1.0, 1.0);
	t = saturate(t) * 6.0;
	if (t < 1.0) return lerp(c0, c1, t);
	if (t < 2.0) return lerp(c1, c2, t - 1.0);
	if (t < 3.0) return lerp(c2, c3, t - 2.0);
	if (t < 4.0) return lerp(c3, c4, t - 3.0);
	if (t < 5.0) return lerp(c4, c5, t - 4.0);
	return lerp(c5, c6, t - 5.0);
}

float4 mainImage(VertData v_in) : TARGET
{
	float2 e = uv_pixel_interval * blur;
	float4 src = image.Sample(textureSampler, v_in.uv);
	float l = luma(unpremul(src)) * 0.4;
	l += luma(unpremul(image.Sample(textureSampler, v_in.uv + float2(e.x, 0.0)))) * 0.15;
	l += luma(unpremul(image.Sample(textureSampler, v_in.uv - float2(e.x, 0.0)))) * 0.15;
	l += luma(unpremul(image.Sample(textureSampler, v_in.uv + float2(0.0, e.y)))) * 0.15;
	l += luma(unpremul(image.Sample(textureSampler, v_in.uv - float2(0.0, e.y)))) * 0.15;
	if (invert)
		l = 1.0 - l;
	l = (l - 0.5) * contrast + 0.5 + offset;
	return float4(palette(l) * src.a, src.a);
}
