//! Film Grain
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float amount<string label = "Grain"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.18;
uniform float grain_size<string label = "Grain size (px)"; string widget_type = "slider"; float minimum = 1.0; float maximum = 6.0; float step = 0.1;> = 1.5;
uniform float flicker<string label = "Flicker"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.2;
uniform float sepia<string label = "Sepia"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.0;
uniform float scratches<string label = "Scratches"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.2;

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
	float3 rgb = unpremul(src);
	float t = floor(elapsed_time * 24.0);
	float2 gp = floor(v_in.uv * uv_size / grain_size);
	float n = hash12(gp + t * 13.17) - 0.5;
	rgb += n * amount;
	float3 sep = float3(dot(rgb, float3(0.393, 0.769, 0.189)), dot(rgb, float3(0.349, 0.686, 0.168)),
			    dot(rgb, float3(0.272, 0.534, 0.131)));
	rgb = lerp(rgb, sep, sepia);
	rgb *= 1.0 - flicker * 0.12 * hash12(float2(t, 1.0));
	float sx = hash12(float2(t, 3.0));
	if (hash12(float2(t, 5.0)) < scratches) {
		float d = abs(v_in.uv.x - sx) * uv_size.x;
		rgb = lerp(rgb, float3(0.9, 0.9, 0.85), saturate(1.0 - d) * 0.6);
	}
	return float4(saturate(rgb) * src.a, src.a);
}
