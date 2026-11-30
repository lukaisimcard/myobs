//! Kaleidoscope
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform int segments<string label = "Segments"; string widget_type = "slider"; int minimum = 2; int maximum = 24; int step = 1;> = 6;
uniform float rotation<string label = "Rotation speed"; string widget_type = "slider"; float minimum = -5.0; float maximum = 5.0; float step = 0.01;> = 0.2;
uniform float zoom<string label = "Zoom"; string widget_type = "slider"; float minimum = 0.2; float maximum = 4.0; float step = 0.01;> = 1.0;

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
	float aspect = uv_size.x / uv_size.y;
	float2 p = (v_in.uv - 0.5) * float2(aspect, 1.0);
	float r = length(p) / zoom;
	float a = atan2(p.y, p.x) + elapsed_time * rotation;
	float seg = 6.2831853 / (float)max(segments, 2);
	a = fmod(a, seg);
	if (a < 0.0)
		a += seg;
	if (a > seg * 0.5)
		a = seg - a;
	float2 q = float2(cos(a), sin(a)) * r;
	float2 uv = q / float2(aspect, 1.0) + 0.5;
	uv = abs(frac(uv * 0.5) * 2.0 - 1.0); /* mirror tiling */
	uv = 1.0 - uv;
	return image.Sample(textureSampler, uv);
}
