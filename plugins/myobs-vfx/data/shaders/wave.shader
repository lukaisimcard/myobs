// myobs custom shader example: animated wave distortion.
// A "mainImage only" shader: uniforms, sampler and technique are added automatically.
//   param1 = wave strength, param2 = wave count, param3 = speed
// Edit and save this file while the filter is active: it reloads automatically.

float4 mainImage(VertData v_in) : TARGET
{
	float2 uv = v_in.uv;
	float strength = param1 * 0.03;
	float waves = 2.0 + param2 * 20.0;
	float speed = param3 * 6.0;

	uv.x += sin(uv.y * waves + elapsed_time * speed) * strength;
	uv.y += cos(uv.x * waves * 0.7 + elapsed_time * speed * 0.8) * strength * 0.5;

	return image.Sample(textureSampler, uv);
}
