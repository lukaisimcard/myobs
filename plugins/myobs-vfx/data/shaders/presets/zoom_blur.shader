//! Zoom Blur
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float strength<string label = "Strength"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.3;
uniform float center_x<string label = "Center X"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.5;
uniform float center_y<string label = "Center Y"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.5;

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
	float2 c = float2(center_x, center_y);
	float2 d = v_in.uv - c;
	float4 acc = float4(0.0, 0.0, 0.0, 0.0);
	for (int i = 0; i < 24; i++) {
		float t = (float)i / 23.0;
		acc += image.Sample(textureSampler, c + d * (1.0 - strength * t));
	}
	return acc / 24.0;
}
