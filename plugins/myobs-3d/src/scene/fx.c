/* Effects on mesh nodes (fog / smoke / fire volumes, particle emitters): defaults and presets.
 * Rendering lives in render/fx-render.c, (de)serialization in scene-io.c ("fx" object). */
#include "scene.h"

static const char *type_names[M3D_FX_TYPE_COUNT] = {"none", "fog", "smoke", "fire", "particles"};
static const char *preset_names[M3D_FXP_COUNT] = {"none",  "fog",   "mist", "smoke", "steam",     "fire",     "torch", "sparks",
						  "embers", "snow", "rain", "dust",  "fireflies", "confetti", "bubbles"};

const char *m3d_fx_type_name(int type)
{
	return (type >= 0 && type < M3D_FX_TYPE_COUNT) ? type_names[type] : "none";
}

const char *m3d_fx_preset_name(int preset)
{
	return (preset >= 0 && preset < M3D_FXP_COUNT) ? preset_names[preset] : "none";
}

void m3d_fxdata_default(struct m3d_fxdata *f)
{
	memset(f, 0, sizeof(*f));
	f->type = M3D_FX_NONE;
	f->preset = M3D_FXP_NONE;
	vec3_set(&f->color, 0.8f, 0.82f, 0.86f);
	vec3_set(&f->color2, 1.0f, 0.85f, 0.4f);
	f->density = 1.0f;
	f->intensity = 1.0f;
	f->speed = 0.2f;
	f->noise_scale = 1.0f;
	f->detail = 0.5f;
	f->softness = 0.2f;
	f->lit = true;
	f->count = 300;
	f->lifetime = 2.0f;
	f->size = 0.05f;
	f->size_end = 1.0f;
	f->spread = 20.0f;
	f->gravity = 0.0f;
	f->stretch = 0.0f;
	f->additive = true;
	f->emit_from = M3D_FX_EMIT_VOLUME;
	f->shape = M3D_FX_SHAPE_SOFT;
	f->contain = false;
	f->color_random = 0.0f;
	f->seed = 1;
}

static void vol(struct m3d_fxdata *f, int type, float r, float g, float b, float density, float speed, float noise,
		float detail, float soft)
{
	f->type = type;
	vec3_set(&f->color, r, g, b);
	f->density = density;
	f->speed = speed;
	f->noise_scale = noise;
	f->detail = detail;
	f->softness = soft;
}

static void parts(struct m3d_fxdata *f, int count, float life, float size, float size_end, float speed, float spread,
		  float gravity, float turb)
{
	f->type = M3D_FX_PARTICLES;
	f->count = count;
	f->lifetime = life;
	f->size = size;
	f->size_end = size_end;
	f->speed = speed;
	f->spread = spread;
	f->gravity = gravity;
	f->noise_scale = turb;
}

void m3d_fxdata_apply_preset(struct m3d_fxdata *f, int preset)
{
	int seed = f->seed;
	m3d_fxdata_default(f);
	f->seed = seed ? seed : 1;
	f->preset = (preset >= 0 && preset < M3D_FXP_COUNT) ? preset : M3D_FXP_NONE;
	switch (f->preset) {
	case M3D_FXP_FOG:
		vol(f, M3D_FX_FOG, 0.78f, 0.8f, 0.84f, 1.2f, 0.15f, 1.5f, 0.35f, 0.2f);
		break;
	case M3D_FXP_MIST:
		vol(f, M3D_FX_FOG, 0.86f, 0.89f, 0.93f, 0.7f, 0.08f, 2.5f, 0.6f, 0.35f);
		break;
	case M3D_FXP_SMOKE:
		vol(f, M3D_FX_SMOKE, 0.3f, 0.3f, 0.32f, 4.0f, 0.6f, 0.6f, 0.8f, 0.15f);
		break;
	case M3D_FXP_STEAM:
		vol(f, M3D_FX_SMOKE, 0.95f, 0.95f, 0.97f, 2.5f, 0.9f, 0.4f, 0.7f, 0.2f);
		break;
	case M3D_FXP_FIRE:
		vol(f, M3D_FX_FIRE, 1.0f, 0.32f, 0.04f, 3.0f, 1.2f, 0.5f, 0.8f, 0.1f);
		vec3_set(&f->color2, 1.0f, 0.85f, 0.45f);
		f->intensity = 3.0f;
		f->lit = false;
		break;
	case M3D_FXP_TORCH:
		vol(f, M3D_FX_FIRE, 1.0f, 0.45f, 0.1f, 3.5f, 1.6f, 0.25f, 0.8f, 0.1f);
		vec3_set(&f->color2, 0.55f, 0.75f, 1.0f);
		f->intensity = 3.0f;
		f->lit = false;
		break;
	case M3D_FXP_SPARKS:
		parts(f, 300, 1.2f, 0.025f, 0.3f, 4.0f, 35.0f, 6.0f, 0.0f);
		vec3_set(&f->color, 1.0f, 0.75f, 0.3f);
		vec3_set(&f->color2, 1.0f, 0.25f, 0.05f);
		f->intensity = 3.0f;
		f->stretch = 0.05f;
		f->detail = 0.5f;
		f->emit_from = M3D_FX_EMIT_CENTER;
		f->shape = M3D_FX_SHAPE_SOFT;
		break;
	case M3D_FXP_EMBERS:
		parts(f, 150, 3.0f, 0.03f, 0.2f, 0.8f, 25.0f, -0.6f, 0.6f);
		vec3_set(&f->color, 1.0f, 0.55f, 0.15f);
		vec3_set(&f->color2, 0.8f, 0.1f, 0.02f);
		f->intensity = 2.5f;
		f->detail = 0.6f;
		f->emit_from = M3D_FX_EMIT_BOTTOM;
		break;
	case M3D_FXP_SNOW:
		parts(f, 2000, 8.0f, 0.035f, 1.0f, -0.7f, 8.0f, 0.0f, 0.35f);
		vec3_set(&f->color, 1.0f, 1.0f, 1.0f);
		vec3_set(&f->color2, 0.92f, 0.95f, 1.0f);
		f->density = 0.9f;
		f->additive = false;
		f->contain = true;
		f->detail = 0.3f;
		f->shape = M3D_FX_SHAPE_DISC;
		break;
	case M3D_FXP_RAIN:
		parts(f, 3000, 3.0f, 0.012f, 1.0f, -9.0f, 2.0f, 0.0f, 0.0f);
		vec3_set(&f->color, 0.72f, 0.77f, 0.86f);
		vec3_set(&f->color2, 0.72f, 0.77f, 0.86f);
		f->density = 0.45f;
		f->additive = false;
		f->contain = true;
		f->stretch = 0.035f;
		f->detail = 0.15f;
		break;
	case M3D_FXP_DUST:
		parts(f, 600, 10.0f, 0.012f, 1.0f, 0.05f, 180.0f, 0.0f, 0.15f);
		vec3_set(&f->color, 1.0f, 0.95f, 0.85f);
		vec3_set(&f->color2, 1.0f, 0.95f, 0.85f);
		f->density = 0.6f;
		f->intensity = 0.8f;
		f->contain = true;
		break;
	case M3D_FXP_FIREFLIES:
		parts(f, 60, 5.0f, 0.04f, 1.0f, 0.15f, 180.0f, 0.0f, 0.5f);
		vec3_set(&f->color, 0.8f, 1.0f, 0.3f);
		vec3_set(&f->color2, 0.5f, 0.9f, 0.2f);
		f->intensity = 4.0f;
		f->contain = true;
		break;
	case M3D_FXP_CONFETTI:
		/* party shower: tumbling flakes falling through the whole box, wrapping like snow */
		parts(f, 800, 6.0f, 0.05f, 1.0f, -0.9f, 20.0f, 0.0f, 0.9f);
		vec3_set(&f->color, 1.0f, 1.0f, 1.0f);
		vec3_set(&f->color2, 1.0f, 1.0f, 1.0f);
		f->additive = false;
		f->color_random = 1.0f;
		f->detail = 0.5f;
		f->contain = true;
		f->shape = M3D_FX_SHAPE_SQUARE;
		break;
	case M3D_FXP_BUBBLES:
		parts(f, 80, 4.0f, 0.08f, 1.2f, 0.5f, 15.0f, -0.2f, 0.3f);
		vec3_set(&f->color, 0.75f, 0.88f, 1.0f);
		vec3_set(&f->color2, 0.75f, 0.88f, 1.0f);
		f->density = 0.6f;
		f->additive = false;
		f->detail = 0.4f;
		f->emit_from = M3D_FX_EMIT_BOTTOM;
		f->shape = M3D_FX_SHAPE_RING;
		break;
	default:
		break;
	}
}
