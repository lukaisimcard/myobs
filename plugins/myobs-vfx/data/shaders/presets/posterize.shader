//! Posterize
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform int levels<string label = "Levels"; string widget_type = "slider"; int minimum = 2; int maximum = 32; int step = 1;> = 5;
uniform float gamma<string label = "Gamma"; string widget_type = "slider"; float minimum = 0.2; float maximum = 3.0; float step = 0.01;> = 1.0;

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
	float3 rgb = pow(saturate(unpremul(src)), gamma);
	float n = (float)max(levels, 2) - 1.0;
	rgb = pow(floor(rgb * n + 0.5) / n, 1.0 / gamma);
	return float4(rgb * src.a, src.a);
}
