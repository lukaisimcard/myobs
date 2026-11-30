//! Vignette
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float strength<string label = "Strength"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.6;
uniform float radius<string label = "Radius"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.5; float step = 0.01;> = 0.75;
uniform float softness<string label = "Softness"; string widget_type = "slider"; float minimum = 0.01; float maximum = 1.0; float step = 0.01;> = 0.45;
uniform bool circular<string label = "Circle (ignore aspect)";> = false;
uniform float4 vcolor<string label = "Color"; string widget_type = "color";> = {0.000, 0.000, 0.000, 1.000};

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
	float4 src = image.Sample(textureSampler, v_in.uv);
	float2 p = (v_in.uv - 0.5) * 2.0;
	if (circular)
		p.x *= uv_size.x / uv_size.y;
	float d = length(p) / 1.41421;
	float v = smoothstep(radius - softness, radius + softness * 0.5, d) * strength * vcolor.a;
	return float4(lerp(src.rgb, vcolor.rgb * src.a, v), src.a);
}
