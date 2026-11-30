//! Dither
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform int levels<string label = "Color levels"; string widget_type = "slider"; int minimum = 2; int maximum = 16; int step = 1;> = 4;
uniform float pixel<string label = "Pixel size"; string widget_type = "slider"; float minimum = 1.0; float maximum = 12.0; float step = 1.0;> = 2.0;
uniform bool mono<string label = "Black and white";> = false;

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

float bayer2(float2 a)
{
	a = floor(a);
	return frac(a.x * 0.5 + a.y * a.y * 0.75);
}

float bayer4(float2 p)
{
	return bayer2(p * 0.5) * 0.25 + bayer2(p) + 0.03125;
}

float4 mainImage(VertData v_in) : TARGET
{
	float2 cell = floor(v_in.uv * uv_size / pixel);
	float4 src = image.Sample(textureSampler, (cell + 0.5) * pixel * uv_pixel_interval);
	float3 rgb = unpremul(src);
	if (mono)
		rgb = luma(rgb).xxx;
	float n = (float)max(levels, 2) - 1.0;
	float t = bayer4(cell) - 0.5;
	rgb = floor(saturate(rgb + t / n) * n + 0.5) / n;
	return float4(rgb * src.a, src.a);
}
