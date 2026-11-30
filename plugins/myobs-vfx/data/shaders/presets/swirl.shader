//! Swirl
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float angle<string label = "Twist (degrees)"; string widget_type = "slider"; float minimum = -1080.0; float maximum = 1080.0; float step = 1.0;> = 240.0;
uniform float radius<string label = "Radius"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.5; float step = 0.01;> = 0.5;
uniform float center_x<string label = "Center X"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.5;
uniform float center_y<string label = "Center Y"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.5;
uniform float spin<string label = "Animate"; string widget_type = "slider"; float minimum = 0.0; float maximum = 5.0; float step = 0.01;> = 0.0;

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
	float k = saturate(1.0 - r / max(radius, 0.0001));
	float a = radians(angle) * k * k * (spin > 0.0 ? sin(elapsed_time * spin) : 1.0);
	float s = sin(a), c = cos(a);
	p = float2(p.x * c - p.y * s, p.x * s + p.y * c);
	return image.Sample(textureSampler, p / float2(aspect, 1.0) + float2(center_x, center_y));
}
