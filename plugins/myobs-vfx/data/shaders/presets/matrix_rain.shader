//! Matrix Rain
// myobs built-in preset. Uniforms with annotations show up as filter properties.
uniform float columns<string label = "Columns"; string widget_type = "slider"; float minimum = 10.0; float maximum = 240.0; float step = 1.0;> = 80.0;
uniform float speed<string label = "Speed"; string widget_type = "slider"; float minimum = 0.0; float maximum = 5.0; float step = 0.01;> = 1.0;
uniform float mix_amount<string label = "Rain amount"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.7;
uniform float tint_source<string label = "Tint source green"; string widget_type = "slider"; float minimum = 0.0; float maximum = 1.0; float step = 0.01;> = 0.6;
uniform float4 rain_color<string label = "Color"; string widget_type = "color";> = {0.200, 1.000, 0.350, 1.000};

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

float glyph(float2 cell, float2 f, float t)
{
	/* 3x5 blocky pseudo glyph that changes over time */
	float2 g = floor(f * float2(3.0, 5.0));
	float seed = floor(t * 4.0 + hash12(cell) * 10.0);
	float on = step(0.45, hash12(cell * 1.7 + g * 3.1 + seed));
	float2 gf = frac(f * float2(3.0, 5.0));
	float inset = step(0.15, gf.x) * step(gf.x, 0.85) * step(0.1, gf.y) * step(gf.y, 0.9);
	return on * inset;
}

float4 mainImage(VertData v_in) : TARGET
{
	float4 src = image.Sample(textureSampler, v_in.uv);
	float3 rgb = unpremul(src);
	float aspect = uv_size.x / uv_size.y;
	float rows = columns / aspect * 0.6;
	float2 grid = v_in.uv * float2(columns, rows);
	float2 cell = floor(grid);
	float2 f = frac(grid);
	float colseed = hash12(float2(cell.x, 7.0));
	float fall = elapsed_time * speed * (0.6 + colseed) * 8.0 + colseed * 100.0;
	float head = frac(fall / (rows * 1.5)) * rows * 1.5;
	float dist = head - cell.y;
	float trail = dist >= 0.0 ? exp(-dist * 0.18) : 0.0;
	float g = glyph(cell, f, elapsed_time) * trail;
	float headglow = (dist >= 0.0 && dist < 1.0) ? 1.0 : 0.0;
	float3 green = lerp(rgb, luma(rgb) * rain_color.rgb * 1.3, tint_source);
	float3 o = green + (rain_color.rgb * g + headglow * g * 0.8) * mix_amount;
	return float4(saturate(o) * src.a, src.a);
}
