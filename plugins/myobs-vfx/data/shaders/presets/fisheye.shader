//! Fisheye
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float strength<string label = "Strength (negative = pinch)"; string widget_type = "slider"; float minimum = -1.0; float maximum = 1.0; float step = 0.01;> = 0.5;
uniform float zoom<string label = "Zoom"; string widget_type = "slider"; float minimum = 0.5; float maximum = 2.0; float step = 0.01;> = 1.0;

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
	float2 p = (v_in.uv - 0.5) * float2(aspect, 1.0) * 2.0;
	float r = length(p);
	/* > 0: center magnified (barrel), < 0: pinch */
	float k = 1.0 - strength * 0.45 * (1.0 - saturate(r * r * 0.25));
	float2 uv = p * k / zoom / float2(aspect, 1.0) * 0.5 + 0.5;
	if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0)
		return float4(0.0, 0.0, 0.0, 0.0);
	return image.Sample(textureSampler, uv);
}
