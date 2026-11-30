//! Chromatic Aberration
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float strength<string label = "Strength"; string widget_type = "slider"; float minimum = 0.0; float maximum = 0.08; float step = 0.001;> = 0.012;
uniform float falloff<string label = "Edge falloff"; string widget_type = "slider"; float minimum = 0.0; float maximum = 4.0; float step = 0.05;> = 1.5;
uniform int samples<string label = "Smoothness"; string widget_type = "slider"; int minimum = 1; int maximum = 16; int step = 1;> = 6;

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
	float2 d = v_in.uv - 0.5;
	float k = pow(saturate(length(d) * 1.41421), falloff) * strength;
	int n = max(samples, 1);
	float3 acc = float3(0.0, 0.0, 0.0);
	float alpha = 0.0;
	for (int i = 0; i < 16; i++) {
		if (i >= n)
			break;
		float t = n > 1 ? (float)i / (float)(n - 1) : 0.5;
		float4 r = image.Sample(textureSampler, v_in.uv + d * k * (0.5 + t));
		float4 g = image.Sample(textureSampler, v_in.uv);
		float4 b = image.Sample(textureSampler, v_in.uv - d * k * (0.5 + t));
		acc += float3(r.r, g.g, b.b);
		alpha += max(max(r.a, g.a), b.a);
	}
	return float4(acc / (float)n, alpha / (float)n);
}
