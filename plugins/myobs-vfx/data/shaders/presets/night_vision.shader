//! Night Vision
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float gain<string label = "Gain"; string widget_type = "slider"; float minimum = 1.0; float maximum = 6.0; float step = 0.05;> = 2.2;
uniform float noise_amount<string label = "Noise"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.25;
uniform float scan<string label = "Scan lines"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.3;
uniform bool scope<string label = "Goggle mask";> = true;
uniform float4 phosphor<string label = "Phosphor color"; string widget_type = "color";> = {0.350, 1.000, 0.300, 1.000};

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
	float l = luma(unpremul(src)) * gain;
	float t = floor(elapsed_time * 30.0);
	l += (hash12(floor(v_in.uv * uv_size * 0.5) + t) - 0.5) * noise_amount;
	l *= 1.0 - scan * (0.5 + 0.5 * sin(v_in.uv.y * uv_size.y * 3.14159));
	float3 o = saturate(l) * phosphor.rgb + pow(saturate(l), 4.0) * 0.4;
	float m = 1.0;
	if (scope) {
		float aspect = uv_size.x / uv_size.y;
		float2 p = (v_in.uv - 0.5) * float2(aspect, 1.0);
		float d1 = length(p - float2(-0.28, 0.0));
		float d2 = length(p - float2(0.28, 0.0));
		m = 1.0 - smoothstep(0.42, 0.46, min(d1, d2));
	}
	return float4(saturate(o) * m, 1.0);
}
