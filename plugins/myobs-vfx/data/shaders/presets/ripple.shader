//! Ripple
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float amplitude<string label = "Amplitude (px)"; string widget_type = "slider"; float minimum = 0.0; float maximum = 60.0; float step = 0.5;> = 8.0;
uniform float frequency<string label = "Ring count"; string widget_type = "slider"; float minimum = 1.0; float maximum = 100.0; float step = 0.5;> = 25.0;
uniform float speed<string label = "Speed"; string widget_type = "slider"; float minimum = -20.0; float maximum = 20.0; float step = 0.1;> = 4.0;
uniform float center_x<string label = "Center X"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.5;
uniform float center_y<string label = "Center Y"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.5;
uniform float falloff<string label = "Falloff"; string widget_type = "slider"; float minimum = 0.0; float maximum = 5.0; float step = 0.05;> = 1.0;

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
	float2 p = (v_in.uv - float2(center_x, center_y)) * float2(aspect, 1.0);
	float r = length(p);
	float w = sin(r * frequency * 6.2831853 - elapsed_time * speed) * exp(-r * falloff);
	float2 dir = r > 0.0001 ? p / r : float2(0.0, 0.0);
	float2 uv = v_in.uv + dir * float2(1.0 / aspect, 1.0) * w * amplitude * uv_pixel_interval.y;
	return image.Sample(textureSampler, uv);
}
