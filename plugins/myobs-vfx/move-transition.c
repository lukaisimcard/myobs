/*
 * myobs Move transition.
 *
 * Scene items whose source has the same name in both scenes glide from their old
 * position/size/rotation/crop to the new one. Items that exist in only one scene
 * fade (or zoom) out/in. If either side is not a scene, it falls back to a crossfade.
 */

#include "vfx-common.h"

enum unmatched_mode { UM_FADE, UM_ZOOM, UM_CUT };

/* an item in scene space: a quad centered at c, rotated by rot, w x h scene pixels,
 * showing the source cropped by crop (left, top, right, bottom) */
struct mv_state {
	struct vec2 c;
	float rot; /* radians */
	float w, h;
	float crop[4];
};

struct mv_item {
	obs_sceneitem_t *item;
	obs_source_t *src;
	struct mv_state st;
	int match; /* index into the other list, -1 if none */
};

struct mv_list {
	struct mv_item *a;
	size_t num, cap;
};

struct move_transition {
	obs_source_t *source;
	gs_effect_t *effect;
	gs_eparam_t *p_image, *p_opacity, *p_shade;

	gs_texrender_t **pool;
	size_t pool_num;

	int easing;
	int unmatched;
	float curve;
};

static const char *mv_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("MoveTransition");
}

static void mv_update(void *data, obs_data_t *s)
{
	struct move_transition *m = data;
	m->easing = (int)obs_data_get_int(s, "easing");
	m->unmatched = (int)obs_data_get_int(s, "unmatched");
	m->curve = (float)obs_data_get_double(s, "curve") / 100.0f;
}

static void mv_destroy(void *data)
{
	struct move_transition *m = data;
	obs_enter_graphics();
	gs_effect_destroy(m->effect);
	for (size_t i = 0; i < m->pool_num; i++)
		gs_texrender_destroy(m->pool[i]);
	obs_leave_graphics();
	bfree(m->pool);
	bfree(m);
}

static void *mv_create(obs_data_t *settings, obs_source_t *source)
{
	struct move_transition *m = bzalloc(sizeof(*m));
	m->source = source;
	obs_enter_graphics();
	m->effect = vfx_load_effect("quad3d.effect");
	if (m->effect) {
		m->p_image = gs_effect_get_param_by_name(m->effect, "image");
		m->p_opacity = gs_effect_get_param_by_name(m->effect, "opacity");
		m->p_shade = gs_effect_get_param_by_name(m->effect, "shade");
	}
	obs_leave_graphics();
	if (!m->effect) {
		mv_destroy(m);
		return NULL;
	}
	mv_update(m, settings);
	return m;
}

static gs_texrender_t *pool_get(struct move_transition *m, size_t idx)
{
	if (idx >= m->pool_num) {
		m->pool = brealloc(m->pool, sizeof(gs_texrender_t *) * (idx + 1));
		for (size_t i = m->pool_num; i <= idx; i++)
			m->pool[i] = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		m->pool_num = idx + 1;
	}
	return m->pool[idx];
}

/* ------------------------------------------------------------------------- */
/* collecting scene items */

struct collect_ctx {
	struct mv_list *list;
	float kx, ky; /* scene -> transition scale */
};

static bool collect_cb(obs_scene_t *scene, obs_sceneitem_t *item, void *param)
{
	UNUSED_PARAMETER(scene);
	struct collect_ctx *ctx = param;
	if (!obs_sceneitem_visible(item))
		return true;

	obs_source_t *src = obs_sceneitem_get_source(item);
	const uint32_t sw = obs_source_get_width(src);
	const uint32_t sh = obs_source_get_height(src);
	if (!sw || !sh)
		return true;

	struct obs_sceneitem_crop crop;
	obs_sceneitem_get_crop(item, &crop);
	float cx = (float)sw - (float)(crop.left + crop.right);
	float cy = (float)sh - (float)(crop.top + crop.bottom);
	if (cx < 1.0f || cy < 1.0f)
		return true;

	struct matrix4 mt;
	obs_sceneitem_get_draw_transform(item, &mt);
	/* scene coordinates to transition coordinates */
	mt.x.x *= ctx->kx;
	mt.y.x *= ctx->kx;
	mt.t.x *= ctx->kx;
	mt.x.y *= ctx->ky;
	mt.y.y *= ctx->ky;
	mt.t.y *= ctx->ky;

	struct mv_state st;
	st.rot = atan2f(mt.x.y, mt.x.x);
	const float cr = cosf(st.rot), sr = sinf(st.rot);
	const float sx = sqrtf(mt.x.x * mt.x.x + mt.x.y * mt.x.y);
	/* y axis rotated back by -rot; its y component is the signed y scale */
	const float sy = -sr * mt.y.x + cr * mt.y.y;
	st.w = sx * cx;
	st.h = sy * cy;
	st.c.x = mt.t.x + mt.x.x * cx * 0.5f + mt.y.x * cy * 0.5f;
	st.c.y = mt.t.y + mt.x.y * cx * 0.5f + mt.y.y * cy * 0.5f;
	st.crop[0] = (float)crop.left;
	st.crop[1] = (float)crop.top;
	st.crop[2] = (float)crop.right;
	st.crop[3] = (float)crop.bottom;

	struct mv_list *l = ctx->list;
	if (l->num == l->cap) {
		l->cap = l->cap ? l->cap * 2 : 16;
		l->a = brealloc(l->a, sizeof(struct mv_item) * l->cap);
	}
	obs_sceneitem_addref(item);
	l->a[l->num].item = item;
	l->a[l->num].src = src;
	l->a[l->num].st = st;
	l->a[l->num].match = -1;
	l->num++;
	return true;
}

static void collect(obs_source_t *scene_src, uint32_t cx, uint32_t cy, struct mv_list *out)
{
	obs_scene_t *scene = obs_scene_from_source(scene_src);
	if (!scene)
		scene = obs_group_from_source(scene_src);
	if (!scene)
		return;
	uint32_t sw = obs_source_get_width(scene_src), sh = obs_source_get_height(scene_src);
	struct collect_ctx ctx = {out, sw ? (float)cx / (float)sw : 1.0f, sh ? (float)cy / (float)sh : 1.0f};
	obs_scene_enum_items(scene, collect_cb, &ctx);
}

static void list_free(struct mv_list *l)
{
	for (size_t i = 0; i < l->num; i++)
		obs_sceneitem_release(l->a[i].item);
	bfree(l->a);
}

static void match_items(struct mv_list *a, struct mv_list *b)
{
	for (size_t j = 0; j < b->num; j++) {
		const char *nb = obs_source_get_name(b->a[j].src);
		for (size_t i = 0; i < a->num; i++) {
			if (a->a[i].match >= 0)
				continue;
			if (a->a[i].src == b->a[j].src ||
			    (nb && *nb && strcmp(nb, obs_source_get_name(a->a[i].src)) == 0)) {
				a->a[i].match = (int)j;
				b->a[j].match = (int)i;
				break;
			}
		}
	}
}

/* ------------------------------------------------------------------------- */
/* rendering */

static float lerpf(float a, float b, float t)
{
	return a + (b - a) * t;
}

static void lerp_state(struct mv_state *o, const struct mv_state *a, const struct mv_state *b, float t,
		       float curve)
{
	o->c.x = lerpf(a->c.x, b->c.x, t);
	o->c.y = lerpf(a->c.y, b->c.y, t);
	if (curve != 0.0f) {
		/* bend the path sideways, peaking in the middle */
		const float dx = b->c.x - a->c.x, dy = b->c.y - a->c.y;
		const float bend = sinf(t * (float)M_PI) * curve * 0.5f;
		o->c.x += -dy * bend;
		o->c.y += dx * bend;
	}
	float d = b->rot - a->rot;
	while (d > (float)M_PI)
		d -= 2.0f * (float)M_PI;
	while (d < -(float)M_PI)
		d += 2.0f * (float)M_PI;
	o->rot = a->rot + d * t;
	o->w = lerpf(a->w, b->w, t);
	o->h = lerpf(a->h, b->h, t);
	for (int i = 0; i < 4; i++)
		o->crop[i] = lerpf(a->crop[i], b->crop[i], t);
}

struct draw_cmd {
	obs_source_t *src;
	struct mv_state st;
	float opacity;
	float scale; /* extra uniform scale around the center (zoom in/out) */
	gs_texture_t *tex;
	uint32_t tw, th;
};

static void render_item_tex(struct move_transition *m, size_t idx, struct draw_cmd *d)
{
	d->tex = NULL;
	const float sw = (float)obs_source_get_width(d->src);
	const float sh = (float)obs_source_get_height(d->src);
	const float cw = sw - d->st.crop[0] - d->st.crop[2];
	const float ch = sh - d->st.crop[1] - d->st.crop[3];
	if (cw < 1.0f || ch < 1.0f)
		return;
	d->tw = (uint32_t)(cw + 0.5f);
	d->th = (uint32_t)(ch + 0.5f);

	gs_texrender_t *tr = pool_get(m, idx);
	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, d->tw, d->th))
		return;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(d->st.crop[0], d->st.crop[0] + cw, d->st.crop[1], d->st.crop[1] + ch, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_video_render(d->src);
	gs_blend_state_pop();
	gs_texrender_end(tr);
	d->tex = gs_texrender_get_texture(tr);
}

static void draw_item(struct move_transition *m, const struct draw_cmd *d)
{
	if (!d->tex || d->opacity <= 0.001f || d->scale <= 0.001f)
		return;
	gs_effect_set_texture(m->p_image, d->tex);
	gs_effect_set_float(m->p_opacity, d->opacity);
	gs_effect_set_float(m->p_shade, 1.0f);

	gs_matrix_push();
	gs_matrix_translate3f(d->st.c.x, d->st.c.y, 0.0f);
	gs_matrix_rotaa4f(0.0f, 0.0f, 1.0f, d->st.rot);
	gs_matrix_scale3f(d->st.w * d->scale / (float)d->tw, d->st.h * d->scale / (float)d->th, 1.0f);
	gs_matrix_translate3f(-(float)d->tw * 0.5f, -(float)d->th * 0.5f, 0.0f);
	while (gs_effect_loop(m->effect, "Draw"))
		gs_draw_sprite(d->tex, 0, d->tw, d->th);
	gs_matrix_pop();
}

static void crossfade(struct move_transition *m, gs_texture_t *a, gs_texture_t *b, float t, uint32_t cx,
		      uint32_t cy)
{
	gs_texture_t *texs[2] = {a, b};
	const float op[2] = {1.0f - t, t};
	gs_effect_set_float(m->p_shade, 1.0f);
	for (int i = 0; i < 2; i++) {
		if (!texs[i] || op[i] <= 0.001f)
			continue;
		gs_effect_set_texture(m->p_image, texs[i]);
		gs_effect_set_float(m->p_opacity, op[i]);
		while (gs_effect_loop(m->effect, "Draw"))
			gs_draw_sprite(texs[i], 0, cx, cy);
	}
}

static void unmatched_cmd(struct move_transition *m, struct draw_cmd *d, float vis)
{
	/* vis: 1 fully shown, 0 gone */
	switch (m->unmatched) {
	case UM_ZOOM:
		d->opacity = vfx_clamp01(vis * 1.5f);
		d->scale = vfx_ease(VFX_EASE_OUT_CUBIC, vis);
		break;
	case UM_CUT:
		d->opacity = vis >= 0.5f ? 1.0f : 0.0f;
		break;
	default:
		d->opacity = vis;
		break;
	}
}

static void mv_callback(void *data, gs_texture_t *ta, gs_texture_t *tb, float t, uint32_t cx, uint32_t cy)
{
	struct move_transition *m = data;
	obs_source_t *sa = obs_transition_get_source(m->source, OBS_TRANSITION_SOURCE_A);
	obs_source_t *sb = obs_transition_get_source(m->source, OBS_TRANSITION_SOURCE_B);
	const float e = vfx_ease(m->easing, t);

	const bool scenes = sa && sb && (obs_scene_from_source(sa) || obs_group_from_source(sa)) &&
			    (obs_scene_from_source(sb) || obs_group_from_source(sb));
	if (!scenes) {
		crossfade(m, ta, tb, e, cx, cy);
		obs_source_release(sa);
		obs_source_release(sb);
		return;
	}

	struct mv_list la = {0}, lb = {0};
	collect(sa, cx, cy, &la);
	collect(sb, cx, cy, &lb);
	match_items(&la, &lb);

	/* draw order: items leaving (only in A) under everything, then B's items in B's order */
	const size_t n = la.num + lb.num;
	struct draw_cmd *cmds = n ? bzalloc(sizeof(struct draw_cmd) * n) : NULL;
	size_t nc = 0;

	for (size_t i = 0; i < la.num; i++) {
		if (la.a[i].match >= 0)
			continue;
		struct draw_cmd *d = &cmds[nc++];
		d->src = la.a[i].src;
		d->st = la.a[i].st;
		d->scale = 1.0f;
		unmatched_cmd(m, d, 1.0f - t);
	}
	for (size_t j = 0; j < lb.num; j++) {
		struct draw_cmd *d = &cmds[nc++];
		d->src = lb.a[j].src;
		d->scale = 1.0f;
		if (lb.a[j].match >= 0) {
			lerp_state(&d->st, &la.a[lb.a[j].match].st, &lb.a[j].st, e, m->curve);
			d->opacity = 1.0f;
		} else {
			d->st = lb.a[j].st;
			unmatched_cmd(m, d, t);
		}
	}

	for (size_t i = 0; i < nc; i++) {
		if (cmds[i].opacity > 0.001f && cmds[i].scale > 0.001f)
			render_item_tex(m, i, &cmds[i]);
	}
	const enum gs_cull_mode cull = gs_get_cull_mode();
	gs_set_cull_mode(GS_NEITHER);
	for (size_t i = 0; i < nc; i++)
		draw_item(m, &cmds[i]);
	gs_set_cull_mode(cull);

	bfree(cmds);
	list_free(&la);
	list_free(&lb);
	obs_source_release(sa);
	obs_source_release(sb);
}

static void mv_video_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct move_transition *m = data;
	obs_transition_video_render(m->source, mv_callback);
}

static float mix_a(void *data, float t)
{
	UNUSED_PARAMETER(data);
	return 1.0f - t;
}

static float mix_b(void *data, float t)
{
	UNUSED_PARAMETER(data);
	return t;
}

static bool mv_audio_render(void *data, uint64_t *ts_out, struct obs_source_audio_mix *audio, uint32_t mixers,
			    size_t channels, size_t sample_rate)
{
	struct move_transition *m = data;
	return obs_transition_audio_render(m->source, ts_out, audio, mixers, channels, sample_rate, mix_a, mix_b);
}

static enum gs_color_space mv_color_space(void *data, size_t count, const enum gs_color_space *preferred)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred);
	struct move_transition *m = data;
	return obs_transition_video_get_color_space(m->source);
}

static obs_properties_t *mv_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	vfx_add_easing_list(props, "easing");

	obs_property_t *p = obs_properties_add_list(props, "unmatched", obs_module_text("Move.Unmatched"),
						    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Move.Unmatched.Fade"), UM_FADE);
	obs_property_list_add_int(p, obs_module_text("Move.Unmatched.Zoom"), UM_ZOOM);
	obs_property_list_add_int(p, obs_module_text("Move.Unmatched.Cut"), UM_CUT);

	p = obs_properties_add_float_slider(props, "curve", obs_module_text("Move.Curve"), -100.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_properties_add_text(props, "info", obs_module_text("Move.Info"), OBS_TEXT_INFO);
	return props;
}

static void mv_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "easing", VFX_EASE_IN_OUT_CUBIC);
	obs_data_set_default_int(s, "unmatched", UM_FADE);
	obs_data_set_default_double(s, "curve", 0.0);
}

struct obs_source_info myobs_move_transition = {
	.id = "myobs_move_transition",
	.type = OBS_SOURCE_TYPE_TRANSITION,
	.get_name = mv_name,
	.create = mv_create,
	.destroy = mv_destroy,
	.update = mv_update,
	.video_render = mv_video_render,
	.audio_render = mv_audio_render,
	.get_properties = mv_properties,
	.get_defaults = mv_defaults,
	.video_get_color_space = mv_color_space,
};
