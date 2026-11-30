//! Scanlines
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float lines<string label = "Line count"; string widget_type = "slider"; float minimum = 40.0; float maximum = 1200.0; float step = 1.0;> = 360.0;
uniform float strength<string label = "Strength"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.45;
uniform float speed<string label = "Scroll speed"; string widget_type = "slider"; float minimum = -20.0; float maximum = 20.0; float step = 0.1;> = 1.0;
uniform float flicker<string label = "Flicker"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.1;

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
	float4 c = image.Sample(textureSampler, v_in.uv);
	float s = 0.5 + 0.5 * sin((v_in.uv.y * lines + elapsed_time * speed) * 6.2831853);
	float f = 1.0 - flicker * 0.15 * (0.5 + 0.5 * sin(elapsed_time * 60.0));
	float m = (1.0 - strength * s) * f;
	return float4(c.rgb * m, c.a);
}
