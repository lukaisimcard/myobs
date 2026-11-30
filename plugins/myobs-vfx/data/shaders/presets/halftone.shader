//! Halftone
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float dot_size<string label = "Dot size (px)"; string widget_type = "slider"; float minimum = 2.0; float maximum = 48.0; float step = 0.5;> = 8.0;
uniform float angle<string label = "Angle"; string widget_type = "slider"; float minimum = -90.0; float maximum = 90.0; float step = 1.0;> = 45.0;
uniform bool colored<string label = "Colored dots";> = true;
uniform float4 paper<string label = "Paper color"; string widget_type = "color";> = {1.000, 1.000, 1.000, 1.000};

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
	float a = radians(angle);
	float2x2 rot = float2x2(cos(a), -sin(a), sin(a), cos(a));
	float2 px = v_in.uv * uv_size;
	float2 q = mul(rot, px) / dot_size;
	float2 cell = floor(q) + 0.5;
	float2 cpx = mul(cell * dot_size, rot); /* back to pixels (inverse rotation) */
	float4 src = image.Sample(textureSampler, cpx * uv_pixel_interval);
	float3 rgb = unpremul(src);
	float l = luma(rgb);
	float rad = sqrt(saturate(1.0 - l)) * 0.7;
	float d = length(q - cell);
	float aa = 1.5 / dot_size;
	if (colored)
		rad = 0.25 + 0.45 * sqrt(max(max(rgb.r, rgb.g), rgb.b));
	float ink = 1.0 - smoothstep(rad - aa, rad + aa, d);
	float3 inkc = colored ? rgb : float3(0.0, 0.0, 0.0);
	float3 o = lerp(paper.rgb, inkc, ink);
	float alpha = image.Sample(textureSampler, v_in.uv).a;
	return float4(o * alpha, alpha);
}
