//! Hex Mosaic
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float cell<string label = "Cell size (px)"; string widget_type = "slider"; float minimum = 4.0; float maximum = 80.0; float step = 0.5;> = 18.0;
uniform float border<string label = "Border"; string widget_type = "slider"; float minimum = 0.0; float maximum = 0.3; float step = 0.005;> = 0.04;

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
	float2 px = v_in.uv * uv_size / cell;
	float2 r = float2(1.0, 1.7320508);
	float2 h = r * 0.5;
	float2 a = fmod(px, r) - h;
	float2 b = fmod(px + h, r) - h;
	float2 g = dot(a, a) < dot(b, b) ? a : b;
	float2 center = px - g;
	float4 c = image.Sample(textureSampler, center * cell * uv_pixel_interval);
	float2 q = abs(g);
	float edge = max(dot(q, normalize(r)), q.x);
	float k = 1.0 - smoothstep(0.5 - border - 0.02, 0.5 - border, edge);
	return float4(c.rgb * k, c.a);
}
