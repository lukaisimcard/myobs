//! Page Wave
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float amplitude<string label = "Amplitude"; string widget_type = "slider"; float minimum = 0.0; float maximum = 0.1; float step = 0.001;> = 0.02;
uniform float waves<string label = "Waves"; string widget_type = "slider"; float minimum = 0.0; float maximum = 20.0; float step = 0.1;> = 3.0;
uniform float speed<string label = "Speed"; string widget_type = "slider"; float minimum = -10.0; float maximum = 10.0; float step = 0.1;> = 2.0;
uniform bool vertical<string label = "Vertical waves";> = false;
uniform float shading<string label = "Shading"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.3;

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
	float2 uv = v_in.uv;
	float ph = (vertical ? uv.x : uv.y) * waves * 6.2831853 + elapsed_time * speed;
	float o = sin(ph) * amplitude;
	if (vertical)
		uv.y += o;
	else
		uv.x += o;
	float4 c = image.Sample(textureSampler, uv);
	float sh = 1.0 + cos(ph) * shading * 0.5;
	return float4(c.rgb * sh, c.a);
}
