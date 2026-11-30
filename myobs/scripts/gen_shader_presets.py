# Writes the built-in Custom Shader presets (plugins/myobs-vfx/data/shaders/presets/*.shader).
# Each file is a mainImage shader; its first line "//! Name" is the label shown in the preset list,
# uniforms with annotations become properties automatically. CRLF line endings.
import os

out = os.path.join(os.path.dirname(__file__), "..", "..", "plugins", "myobs-vfx", "data", "shaders", "presets")
os.makedirs(out, exist_ok=True)


def F(name, label, lo, hi, step, default):
    return ('uniform float %s<string label = "%s"; string widget_type = "slider"; float minimum = %s; '
            'float maximum = %s; float step = %s;> = %s;' % (name, label, lo, hi, step, default))


def I(name, label, lo, hi, default):
    return ('uniform int %s<string label = "%s"; string widget_type = "slider"; int minimum = %d; '
            'int maximum = %d; int step = 1;> = %d;' % (name, label, lo, hi, default))


def B(name, label, default):
    return 'uniform bool %s<string label = "%s";> = %s;' % (name, label, "true" if default else "false")


def C(name, label, rgba):
    return 'uniform float4 %s<string label = "%s"; string widget_type = "color";> = {%s};' % (
        name, label, ", ".join("%.3f" % v for v in rgba))


COMMON = r'''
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
'''

presets = {}

presets["rgb_split"] = ("RGB Split", [F("amount", "Distance (px)", 0.0, 60.0, 0.5, 8.0),
                                      F("angle", "Angle", -180.0, 180.0, 1.0, 0.0),
                                      F("wobble", "Wobble", 0.0, 1.0, 0.01, 0.0)], r'''
float4 mainImage(VertData v_in) : TARGET
{
	float a = radians(angle) + wobble * sin(elapsed_time * 3.0) * 1.5;
	float amt = amount * (1.0 + wobble * 0.5 * sin(elapsed_time * 7.0));
	float2 d = float2(cos(a), sin(a)) * amt * uv_pixel_interval;
	float4 r = image.Sample(textureSampler, v_in.uv + d);
	float4 g = image.Sample(textureSampler, v_in.uv);
	float4 b = image.Sample(textureSampler, v_in.uv - d);
	float alpha = max(max(r.a, g.a), b.a);
	return float4(r.r, g.g, b.b, alpha);
}
''')

presets["scanlines"] = ("Scanlines", [F("lines", "Line count", 40.0, 1200.0, 1.0, 360.0),
                                      F("strength", "Strength", 0.0, 1.0, 0.01, 0.45),
                                      F("speed", "Scroll speed", -20.0, 20.0, 0.1, 1.0),
                                      F("flicker", "Flicker", 0.0, 1.0, 0.01, 0.1)], r'''
float4 mainImage(VertData v_in) : TARGET
{
	float4 c = image.Sample(textureSampler, v_in.uv);
	float s = 0.5 + 0.5 * sin((v_in.uv.y * lines + elapsed_time * speed) * 6.2831853);
	float f = 1.0 - flicker * 0.15 * (0.5 + 0.5 * sin(elapsed_time * 60.0));
	float m = (1.0 - strength * s) * f;
	return float4(c.rgb * m, c.a);
}
''')

presets["zoom_blur"] = ("Zoom Blur", [F("strength", "Strength", 0.0, 1.0, 0.01, 0.3),
                                      F("center_x", "Center X", 0.0, 1.0, 0.01, 0.5),
                                      F("center_y", "Center Y", 0.0, 1.0, 0.01, 0.5)], r'''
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
''')

presets["ripple"] = ("Ripple", [F("amplitude", "Amplitude (px)", 0.0, 60.0, 0.5, 8.0),
                                F("frequency", "Ring count", 1.0, 100.0, 0.5, 25.0),
                                F("speed", "Speed", -20.0, 20.0, 0.1, 4.0),
                                F("center_x", "Center X", 0.0, 1.0, 0.01, 0.5),
                                F("center_y", "Center Y", 0.0, 1.0, 0.01, 0.5),
                                F("falloff", "Falloff", 0.0, 5.0, 0.05, 1.0)], r'''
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
''')

presets["swirl"] = ("Swirl", [F("angle", "Twist (degrees)", -1080.0, 1080.0, 1.0, 240.0),
                              F("radius", "Radius", 0.0, 1.5, 0.01, 0.5),
                              F("center_x", "Center X", 0.0, 1.0, 0.01, 0.5),
                              F("center_y", "Center Y", 0.0, 1.0, 0.01, 0.5),
                              F("spin", "Animate", 0.0, 5.0, 0.01, 0.0)], r'''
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
''')

presets["kaleidoscope"] = ("Kaleidoscope", [I("segments", "Segments", 2, 24, 6),
                                            F("rotation", "Rotation speed", -5.0, 5.0, 0.01, 0.2),
                                            F("zoom", "Zoom", 0.2, 4.0, 0.01, 1.0)], r'''
float4 mainImage(VertData v_in) : TARGET
{
	float aspect = uv_size.x / uv_size.y;
	float2 p = (v_in.uv - 0.5) * float2(aspect, 1.0);
	float r = length(p) / zoom;
	float a = atan2(p.y, p.x) + elapsed_time * rotation;
	float seg = 6.2831853 / (float)max(segments, 2);
	a = fmod(a, seg);
	if (a < 0.0)
		a += seg;
	if (a > seg * 0.5)
		a = seg - a;
	float2 q = float2(cos(a), sin(a)) * r;
	float2 uv = q / float2(aspect, 1.0) + 0.5;
	uv = abs(frac(uv * 0.5) * 2.0 - 1.0); /* mirror tiling */
	uv = 1.0 - uv;
	return image.Sample(textureSampler, uv);
}
''')

presets["halftone"] = ("Halftone", [F("dot_size", "Dot size (px)", 2.0, 48.0, 0.5, 8.0),
                                    F("angle", "Angle", -90.0, 90.0, 1.0, 45.0),
                                    B("colored", "Colored dots", True),
                                    C("paper", "Paper color", (1.0, 1.0, 1.0, 1.0))], r'''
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
''')

presets["dither"] = ("Dither", [I("levels", "Color levels", 2, 16, 4),
                                F("pixel", "Pixel size", 1.0, 12.0, 1.0, 2.0),
                                B("mono", "Black and white", False)], r'''
float bayer2(float2 a)
{
	a = floor(a);
	return frac(a.x * 0.5 + a.y * a.y * 0.75);
}

float bayer4(float2 p)
{
	return bayer2(p * 0.5) * 0.25 + bayer2(p) + 0.03125;
}

float4 mainImage(VertData v_in) : TARGET
{
	float2 cell = floor(v_in.uv * uv_size / pixel);
	float4 src = image.Sample(textureSampler, (cell + 0.5) * pixel * uv_pixel_interval);
	float3 rgb = unpremul(src);
	if (mono)
		rgb = luma(rgb).xxx;
	float n = (float)max(levels, 2) - 1.0;
	float t = bayer4(cell) - 0.5;
	rgb = floor(saturate(rgb + t / n) * n + 0.5) / n;
	return float4(rgb * src.a, src.a);
}
''')

presets["edge_detect"] = ("Edge Detect", [F("strength", "Strength", 0.1, 8.0, 0.05, 2.0),
                                          F("mix_original", "Keep original", 0.0, 1.0, 0.01, 0.0),
                                          C("edge_color", "Edge color", (0.2, 1.0, 1.0, 1.0)),
                                          C("bg_color", "Background", (0.0, 0.0, 0.0, 1.0))], r'''
float L(float2 uv)
{
	return luma(image.Sample(textureSampler, uv).rgb);
}

float4 mainImage(VertData v_in) : TARGET
{
	float2 e = uv_pixel_interval;
	float tl = L(v_in.uv + float2(-e.x, -e.y)), t = L(v_in.uv + float2(0.0, -e.y)), tr = L(v_in.uv + float2(e.x, -e.y));
	float l = L(v_in.uv + float2(-e.x, 0.0)), r = L(v_in.uv + float2(e.x, 0.0));
	float bl = L(v_in.uv + float2(-e.x, e.y)), b = L(v_in.uv + float2(0.0, e.y)), br = L(v_in.uv + float2(e.x, e.y));
	float gx = -tl - 2.0 * l - bl + tr + 2.0 * r + br;
	float gy = -tl - 2.0 * t - tr + bl + 2.0 * b + br;
	float g = saturate(sqrt(gx * gx + gy * gy) * strength);
	float4 src = image.Sample(textureSampler, v_in.uv);
	float3 base = lerp(bg_color.rgb * src.a, src.rgb, mix_original);
	return float4(lerp(base, edge_color.rgb * src.a, g * edge_color.a), src.a);
}
''')

presets["glow"] = ("Glow", [F("radius", "Radius (px)", 1.0, 60.0, 0.5, 12.0),
                            F("intensity", "Intensity", 0.0, 4.0, 0.01, 1.2),
                            F("threshold", "Threshold", 0.0, 1.0, 0.01, 0.55),
                            C("tint", "Tint", (1.0, 1.0, 1.0, 1.0))], r'''
float4 mainImage(VertData v_in) : TARGET
{
	float4 src = image.Sample(textureSampler, v_in.uv);
	float3 acc = float3(0.0, 0.0, 0.0);
	float wsum = 0.0;
	/* 3 rings x 12 taps, weighted by distance */
	for (int ring = 1; ring <= 3; ring++) {
		float rr = radius * (float)ring / 3.0;
		float w = 1.0 / (float)ring;
		for (int k = 0; k < 12; k++) {
			float a = (float)k * 0.5235988 + (float)ring * 0.3;
			float3 c = image.Sample(textureSampler, v_in.uv + float2(cos(a), sin(a)) * rr * uv_pixel_interval).rgb;
			acc += max(c - threshold, 0.0) * w;
			wsum += w;
		}
	}
	float3 glow = acc / wsum * intensity * 3.0 * tint.rgb;
	float a = saturate(max(src.a, luma(glow)));
	return float4(src.rgb + glow * (1.0 - src.a * 0.5), a);
}
''')

presets["chromatic_aberration"] = ("Chromatic Aberration", [F("strength", "Strength", 0.0, 0.08, 0.001, 0.012),
                                                            F("falloff", "Edge falloff", 0.0, 4.0, 0.05, 1.5),
                                                            I("samples", "Smoothness", 1, 16, 6)], r'''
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
''')

presets["rainbow"] = ("Rainbow", [F("strength", "Strength", 0.0, 1.0, 0.01, 0.5),
                                  F("speed", "Speed", -5.0, 5.0, 0.01, 0.5),
                                  F("scale", "Band size", 0.1, 5.0, 0.01, 1.0),
                                  F("angle", "Angle", -180.0, 180.0, 1.0, 30.0),
                                  B("hue_shift", "Shift hue instead of tint", False)], r'''
float3 hue(float h)
{
	return saturate(abs(frac(h + float3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0);
}

float3 rgb2hsv(float3 c)
{
	float4 K = float4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
	float4 p = c.g < c.b ? float4(c.bg, K.wz) : float4(c.gb, K.xy);
	float4 q = c.r < p.x ? float4(p.xyw, c.r) : float4(c.r, p.yzx);
	float d = q.x - min(q.w, q.y);
	return float3(abs(q.z + (q.w - q.y) / (6.0 * d + 1e-10)), d / (q.x + 1e-10), q.x);
}

float3 hsv2rgb(float3 c)
{
	return c.z * lerp(float3(1.0, 1.0, 1.0), hue(c.x), c.y);
}

float4 mainImage(VertData v_in) : TARGET
{
	float4 src = image.Sample(textureSampler, v_in.uv);
	float3 rgb = unpremul(src);
	float a = radians(angle);
	float h = dot(v_in.uv - 0.5, float2(cos(a), sin(a))) / scale + elapsed_time * speed * 0.2;
	float3 o;
	if (hue_shift) {
		float3 hsv = rgb2hsv(rgb);
		hsv.x = frac(hsv.x + h);
		o = lerp(rgb, hsv2rgb(hsv), strength);
	} else {
		o = lerp(rgb, rgb * hue(h) * 1.6, strength);
	}
	return float4(saturate(o) * src.a, src.a);
}
''')

presets["fisheye"] = ("Fisheye", [F("strength", "Strength (negative = pinch)", -1.0, 1.0, 0.01, 0.5),
                                  F("zoom", "Zoom", 0.5, 2.0, 0.01, 1.0)], r'''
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
''')

presets["page_wave"] = ("Page Wave", [F("amplitude", "Amplitude", 0.0, 0.1, 0.001, 0.02),
                                      F("waves", "Waves", 0.0, 20.0, 0.1, 3.0),
                                      F("speed", "Speed", -10.0, 10.0, 0.1, 2.0),
                                      B("vertical", "Vertical waves", False),
                                      F("shading", "Shading", 0.0, 1.0, 0.01, 0.3)], r'''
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
''')

presets["matrix_rain"] = ("Matrix Rain", [F("columns", "Columns", 10.0, 240.0, 1.0, 80.0),
                                          F("speed", "Speed", 0.0, 5.0, 0.01, 1.0),
                                          F("mix_amount", "Rain amount", 0.0, 1.0, 0.01, 0.7),
                                          F("tint_source", "Tint source green", 0.0, 1.0, 0.01, 0.6),
                                          C("rain_color", "Color", (0.2, 1.0, 0.35, 1.0))], r'''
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
''')

presets["film_grain"] = ("Film Grain", [F("amount", "Grain", 0.0, 1.0, 0.01, 0.18),
                                        F("grain_size", "Grain size (px)", 1.0, 6.0, 0.1, 1.5),
                                        F("flicker", "Flicker", 0.0, 1.0, 0.01, 0.2),
                                        F("sepia", "Sepia", 0.0, 1.0, 0.01, 0.0),
                                        F("scratches", "Scratches", 0.0, 1.0, 0.01, 0.2)], r'''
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
''')

presets["vignette"] = ("Vignette", [F("strength", "Strength", 0.0, 1.0, 0.01, 0.6),
                                    F("radius", "Radius", 0.0, 1.5, 0.01, 0.75),
                                    F("softness", "Softness", 0.01, 1.0, 0.01, 0.45),
                                    B("circular", "Circle (ignore aspect)", False),
                                    C("vcolor", "Color", (0.0, 0.0, 0.0, 1.0))], r'''
float4 mainImage(VertData v_in) : TARGET
{
	float4 src = image.Sample(textureSampler, v_in.uv);
	float2 p = (v_in.uv - 0.5) * 2.0;
	if (circular)
		p.x *= uv_size.x / uv_size.y;
	float d = length(p) / 1.41421;
	float v = smoothstep(radius - softness, radius + softness * 0.5, d) * strength * vcolor.a;
	return float4(lerp(src.rgb, vcolor.rgb * src.a, v), src.a);
}
''')

presets["night_vision"] = ("Night Vision", [F("gain", "Gain", 1.0, 6.0, 0.05, 2.2),
                                            F("noise_amount", "Noise", 0.0, 1.0, 0.01, 0.25),
                                            F("scan", "Scan lines", 0.0, 1.0, 0.01, 0.3),
                                            B("scope", "Goggle mask", True),
                                            C("phosphor", "Phosphor color", (0.35, 1.0, 0.3, 1.0))], r'''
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
''')

presets["thermal"] = ("Thermal", [F("contrast", "Contrast", 0.2, 4.0, 0.01, 1.2),
                                  F("offset", "Offset", -1.0, 1.0, 0.01, 0.0),
                                  F("blur", "Blur (px)", 0.0, 8.0, 0.1, 1.5),
                                  B("invert", "Invert", False)], r'''
float3 palette(float t)
{
	/* black - blue - magenta - red - orange - yellow - white */
	float3 c0 = float3(0.0, 0.0, 0.0), c1 = float3(0.1, 0.0, 0.6), c2 = float3(0.7, 0.0, 0.7);
	float3 c3 = float3(1.0, 0.1, 0.0), c4 = float3(1.0, 0.6, 0.0), c5 = float3(1.0, 1.0, 0.2), c6 = float3(1.0, 1.0, 1.0);
	t = saturate(t) * 6.0;
	if (t < 1.0) return lerp(c0, c1, t);
	if (t < 2.0) return lerp(c1, c2, t - 1.0);
	if (t < 3.0) return lerp(c2, c3, t - 2.0);
	if (t < 4.0) return lerp(c3, c4, t - 3.0);
	if (t < 5.0) return lerp(c4, c5, t - 4.0);
	return lerp(c5, c6, t - 5.0);
}

float4 mainImage(VertData v_in) : TARGET
{
	float2 e = uv_pixel_interval * blur;
	float4 src = image.Sample(textureSampler, v_in.uv);
	float l = luma(unpremul(src)) * 0.4;
	l += luma(unpremul(image.Sample(textureSampler, v_in.uv + float2(e.x, 0.0)))) * 0.15;
	l += luma(unpremul(image.Sample(textureSampler, v_in.uv - float2(e.x, 0.0)))) * 0.15;
	l += luma(unpremul(image.Sample(textureSampler, v_in.uv + float2(0.0, e.y)))) * 0.15;
	l += luma(unpremul(image.Sample(textureSampler, v_in.uv - float2(0.0, e.y)))) * 0.15;
	if (invert)
		l = 1.0 - l;
	l = (l - 0.5) * contrast + 0.5 + offset;
	return float4(palette(l) * src.a, src.a);
}
''')

presets["cartoon"] = ("Cartoon", [I("levels", "Color levels", 2, 16, 6),
                                  F("edge", "Edge sensitivity", 0.0, 1.0, 0.01, 0.35),
                                  F("edge_width", "Edge width (px)", 0.5, 4.0, 0.1, 1.2),
                                  F("saturation", "Saturation", 0.0, 2.0, 0.01, 1.3)], r'''
float L(float2 uv)
{
	return luma(image.Sample(textureSampler, uv).rgb);
}

float4 mainImage(VertData v_in) : TARGET
{
	float4 src = image.Sample(textureSampler, v_in.uv);
	float3 rgb = unpremul(src);
	/* light smoothing first */
	float2 e = uv_pixel_interval * edge_width;
	float3 sm = (rgb * 2.0 + unpremul(image.Sample(textureSampler, v_in.uv + float2(e.x, 0.0))) +
		     unpremul(image.Sample(textureSampler, v_in.uv - float2(e.x, 0.0))) +
		     unpremul(image.Sample(textureSampler, v_in.uv + float2(0.0, e.y))) +
		     unpremul(image.Sample(textureSampler, v_in.uv - float2(0.0, e.y)))) / 6.0;
	float n = (float)max(levels, 2) - 1.0;
	float3 q = floor(sm * n + 0.5) / n;
	float g = luma(q);
	q = saturate(lerp(g.xxx, q, saturation));
	float gx = L(v_in.uv + float2(e.x, 0.0)) - L(v_in.uv - float2(e.x, 0.0));
	float gy = L(v_in.uv + float2(0.0, e.y)) - L(v_in.uv - float2(0.0, e.y));
	float ed = smoothstep(0.5 - edge * 0.45, 0.55 - edge * 0.45, sqrt(gx * gx + gy * gy) * 2.0);
	q *= 1.0 - ed;
	return float4(q * src.a, src.a);
}
''')

presets["posterize"] = ("Posterize", [I("levels", "Levels", 2, 32, 5),
                                      F("gamma", "Gamma", 0.2, 3.0, 0.01, 1.0)], r'''
float4 mainImage(VertData v_in) : TARGET
{
	float4 src = image.Sample(textureSampler, v_in.uv);
	float3 rgb = pow(saturate(unpremul(src)), gamma);
	float n = (float)max(levels, 2) - 1.0;
	rgb = pow(floor(rgb * n + 0.5) / n, 1.0 / gamma);
	return float4(rgb * src.a, src.a);
}
''')

presets["crt"] = ("CRT Monitor", [F("curvature", "Curvature", 0.0, 0.5, 0.005, 0.12),
                                  F("scan", "Scan lines", 0.0, 1.0, 0.01, 0.35),
                                  F("mask", "Shadow mask", 0.0, 1.0, 0.01, 0.3),
                                  F("bleed", "Color bleed (px)", 0.0, 4.0, 0.05, 1.0),
                                  F("vignette_amount", "Vignette", 0.0, 1.0, 0.01, 0.4)], r'''
float4 mainImage(VertData v_in) : TARGET
{
	float2 p = v_in.uv * 2.0 - 1.0;
	p *= 1.0 + curvature * dot(p.yx, p.yx) * 0.5;
	float2 uv = p * 0.5 + 0.5;
	if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0)
		return float4(0.0, 0.0, 0.0, 1.0);
	float2 b = float2(bleed * uv_pixel_interval.x, 0.0);
	float r = image.Sample(textureSampler, uv + b).r;
	float g = image.Sample(textureSampler, uv).g;
	float bl = image.Sample(textureSampler, uv - b).b;
	float a = image.Sample(textureSampler, uv).a;
	float3 c = float3(r, g, bl);
	c *= 1.0 - scan * (0.5 + 0.5 * cos(uv.y * uv_size.y * 3.14159 * 2.0 / 3.0));
	int col = (int)fmod(v_in.uv.x * uv_size.x, 3.0);
	float3 m = col == 0 ? float3(1.0, 0.6, 0.6) : (col == 1 ? float3(0.6, 1.0, 0.6) : float3(0.6, 0.6, 1.0));
	c *= lerp(float3(1.0, 1.0, 1.0), m, mask);
	c *= 1.0 - vignette_amount * dot(p, p) * 0.35;
	return float4(c, max(a, 1.0));
}
''')

presets["pixel_mosaic"] = ("Hex Mosaic", [F("cell", "Cell size (px)", 4.0, 80.0, 0.5, 18.0),
                                          F("border", "Border", 0.0, 0.3, 0.005, 0.04)], r'''
float4 mainImage(VertData v_in) : TARGET
{
	float2 px = v_in.uv * uv_size / cell;
	float2 r = float2(1.0, 1.7320508);
	float2 h = r * 0.5;
	float2 a = fmod(px, r) - h;
	float2 b = fmod(px + h, r) - h;
	float2 g = dot(a, a) < dot(b, b) ? a : b;
	float2 center = px - g;
	float4 c = image.Sample(textureSampler, center * cell * uv_pixel_interval);
	float2 q = abs(g);
	float edge = max(dot(q, normalize(r)), q.x);
	float k = 1.0 - smoothstep(0.5 - border - 0.02, 0.5 - border, edge);
	return float4(c.rgb * k, c.a);
}
''')

n = 0
for key, (label, uniforms, body) in sorted(presets.items()):
    text = "//! " + label + "\n// myobs built-in preset. Uniforms with annotations show up as filter properties.\n"
    text += "\n".join(uniforms) + "\n" + COMMON + body
    open(os.path.join(out, key + ".shader"), "wb").write(text.replace("\r\n", "\n").replace("\n", "\r\n").encode())
    n += 1
print("wrote", n, "presets to", os.path.abspath(out))
