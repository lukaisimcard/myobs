/* myobs: Chat source ("myobs_chat"). Shows chat messages that the Chat dock sends to it
 * (proc handler "add_message(in string name, in string text, in int color, in string badges)"
 * and "clear()"). Newest at the bottom, each message as a block: colored name, then the
 * wrapped message. Old messages scroll off the top; they can also disappear after N seconds.
 * Drawn with its own rendering: solid boxes plus private text sources. */
#include <obs-module.h>
#include <graphics/vec4.h>
#include <util/dstr.h>
#include <util/threading.h>

#include <math.h>

#ifdef _WIN32
#define TEXT_ID "text_gdiplus"
#else
#define TEXT_ID "text_ft2_source"
#endif

#define MAX_LINES 40

struct chat_msg {
	char *name, *text, *badges;
	uint32_t color;
};

struct chat_line {
	obs_source_t *name_src, *text_src;
	float age;
	bool used;
};

struct chat_source {
	obs_source_t *self;
	pthread_mutex_t mutex;
	DARRAY(struct chat_msg) pending;
	bool clear_pending;

	struct chat_line lines[MAX_LINES];
	int head; /* index of the newest line */
	int count;

	uint32_t cx, cy, max_lines;
	int font_size;
	char *face;
	uint32_t text_color, box_color;
	float hide_after;
	bool show_badges;
};

static const char *chat_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("ChatSource");
}

/* rough word wrap: Segoe UI / Sans average glyph width is about half the font size */
static void wrap_text(struct dstr *out, const char *text, int width_px, int size)
{
	int max_chars = (int)(width_px / (size * 0.52f));
	if (max_chars < 8)
		max_chars = 8;
	int col = 0;
	const char *p = text;
	while (*p) {
		const char *w = p;
		while (*w && *w != ' ')
			w++;
		int len = (int)(w - p);
		/* count UTF-8 characters, not bytes */
		int chars = 0;
		for (const char *c = p; c < w; c++)
			if ((*c & 0xC0) != 0x80)
				chars++;
		if (col > 0 && col + 1 + chars > max_chars) {
			dstr_cat(out, "\n");
			col = 0;
		} else if (col > 0) {
			dstr_cat(out, " ");
			col++;
		}
		/* split very long words */
		while (chars > max_chars) {
			int bytes = 0, n = 0;
			while (n < max_chars && p + bytes < w) {
				bytes++;
				while (p + bytes < w && (p[bytes] & 0xC0) == 0x80)
					bytes++;
				n++;
			}
			dstr_ncat(out, p, bytes);
			dstr_cat(out, "\n");
			p += bytes;
			chars -= n;
			len -= bytes;
		}
		dstr_ncat(out, p, len);
		col += chars;
		p = w;
		while (*p == ' ')
			p++;
	}
}

static void set_text(obs_source_t *src, const char *str, const char *face, int size, bool bold, uint32_t color)
{
	obs_data_t *s = obs_data_create();
	obs_data_t *font = obs_data_create();
	obs_data_set_string(font, "face", face);
	obs_data_set_int(font, "size", size);
	obs_data_set_int(font, "flags", bold ? OBS_FONT_BOLD : 0);
	obs_data_set_obj(s, "font", font);
	obs_data_set_string(s, "text", str && *str ? str : " ");
	obs_data_set_int(s, "color", color & 0xFFFFFF);
	obs_data_set_int(s, "opacity", 100);
	obs_data_set_int(s, "color1", color | 0xFF000000);
	obs_data_set_int(s, "color2", color | 0xFF000000);
	obs_data_set_bool(s, "antialiasing", true);
	obs_source_update(src, s);
	obs_data_release(font);
	obs_data_release(s);
}

static void free_msg(struct chat_msg *m)
{
	bfree(m->name);
	bfree(m->text);
	bfree(m->badges);
}

static void proc_add(void *data, calldata_t *cd)
{
	struct chat_source *c = data;
	struct chat_msg m = {0};
	m.name = bstrdup(calldata_string(cd, "name"));
	m.text = bstrdup(calldata_string(cd, "text"));
	m.badges = bstrdup(calldata_string(cd, "badges"));
	m.color = (uint32_t)calldata_int(cd, "color");
	pthread_mutex_lock(&c->mutex);
	if (c->pending.num > MAX_LINES) { /* flood: keep the newest */
		free_msg(&c->pending.array[0]);
		da_erase(c->pending, 0);
	}
	da_push_back(c->pending, &m);
	pthread_mutex_unlock(&c->mutex);
}

static void proc_clear(void *data, calldata_t *cd)
{
	UNUSED_PARAMETER(cd);
	struct chat_source *c = data;
	pthread_mutex_lock(&c->mutex);
	c->clear_pending = true;
	pthread_mutex_unlock(&c->mutex);
}

static void chat_update(void *data, obs_data_t *s)
{
	struct chat_source *c = data;
	c->cx = (uint32_t)obs_data_get_int(s, "width");
	c->cy = (uint32_t)obs_data_get_int(s, "height");
	c->max_lines = (uint32_t)obs_data_get_int(s, "max_lines");
	if (c->max_lines < 1)
		c->max_lines = 1;
	if (c->max_lines > MAX_LINES)
		c->max_lines = MAX_LINES;
	c->font_size = (int)obs_data_get_int(s, "font_size");
	bfree(c->face);
	c->face = bstrdup(obs_data_get_string(s, "font_face"));
	c->text_color = (uint32_t)obs_data_get_int(s, "text_color");
	c->box_color = (uint32_t)obs_data_get_int(s, "box_color");
	c->hide_after = (float)obs_data_get_double(s, "hide_after");
	c->show_badges = obs_data_get_bool(s, "show_badges");
}

static void *chat_create(obs_data_t *settings, obs_source_t *source)
{
	struct chat_source *c = bzalloc(sizeof(*c));
	c->self = source;
	pthread_mutex_init(&c->mutex, NULL);
	da_init(c->pending);
	for (int i = 0; i < MAX_LINES; i++) {
		c->lines[i].name_src = obs_source_create_private(TEXT_ID, "myobs chat name", NULL);
		c->lines[i].text_src = obs_source_create_private(TEXT_ID, "myobs chat text", NULL);
	}
	c->head = -1;
	chat_update(c, settings);
	proc_handler_t *ph = obs_source_get_proc_handler(source);
	proc_handler_add(ph, "void add_message(in string name, in string text, in int color, in string badges)", proc_add,
			 c);
	proc_handler_add(ph, "void clear()", proc_clear, c);
	return c;
}

static void chat_destroy(void *data)
{
	struct chat_source *c = data;
	for (int i = 0; i < MAX_LINES; i++) {
		obs_source_release(c->lines[i].name_src);
		obs_source_release(c->lines[i].text_src);
	}
	for (size_t i = 0; i < c->pending.num; i++)
		free_msg(&c->pending.array[i]);
	da_free(c->pending);
	pthread_mutex_destroy(&c->mutex);
	bfree(c->face);
	bfree(c);
}

static uint32_t chat_width(void *data)
{
	return ((struct chat_source *)data)->cx;
}

static uint32_t chat_height(void *data)
{
	return ((struct chat_source *)data)->cy;
}

static void show_msg(struct chat_source *c, struct chat_msg *m)
{
	c->head = (c->head + 1) % MAX_LINES;
	struct chat_line *l = &c->lines[c->head];
	struct dstr name = {0}, text = {0};
	if (c->show_badges && m->badges && *m->badges)
		dstr_printf(&name, "%s  %s", m->badges, m->name);
	else
		dstr_copy(&name, m->name);
	int pad = c->font_size / 2;
	wrap_text(&text, m->text ? m->text : "", (int)c->cx - pad * 2, c->font_size);
	set_text(l->name_src, name.array, c->face, c->font_size * 8 / 10, true, m->color ? m->color : 0xFFFFFFFF);
	set_text(l->text_src, text.array, c->face, c->font_size, false, c->text_color);
	dstr_free(&name);
	dstr_free(&text);
	l->age = 0.0f;
	l->used = true;
	if (c->count < MAX_LINES)
		c->count++;
}

static void chat_tick(void *data, float seconds)
{
	struct chat_source *c = data;
	struct chat_msg *msgs = NULL;
	size_t n = 0;
	bool clear;
	pthread_mutex_lock(&c->mutex);
	clear = c->clear_pending;
	c->clear_pending = false;
	if (c->pending.num) {
		n = c->pending.num;
		msgs = c->pending.array;
		da_init(c->pending);
	}
	pthread_mutex_unlock(&c->mutex);

	if (clear) {
		for (int i = 0; i < MAX_LINES; i++)
			c->lines[i].used = false;
		c->count = 0;
	}
	for (size_t i = 0; i < n; i++) {
		show_msg(c, &msgs[i]);
		free_msg(&msgs[i]);
	}
	bfree(msgs);

	for (int i = 0; i < MAX_LINES; i++) {
		struct chat_line *l = &c->lines[i];
		if (!l->used)
			continue;
		l->age += seconds;
		if (c->hide_after > 0.0f && l->age > c->hide_after + 0.5f)
			l->used = false;
	}
}

static void draw_rect(uint32_t color, float alpha, float x, float y, float w, float h)
{
	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	struct vec4 col;
	vec4_from_rgba(&col, color);
	col.w *= alpha;
	gs_effect_set_vec4(gs_effect_get_param_by_name(solid, "color"), &col);
	gs_matrix_push();
	gs_matrix_translate3f(x, y, 0.0f);
	while (gs_effect_loop(solid, "Solid"))
		gs_draw_sprite(NULL, 0, (uint32_t)w, (uint32_t)h);
	gs_matrix_pop();
}

static void chat_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct chat_source *c = data;
	if (c->head < 0)
		return;
	float pad = (float)(c->font_size / 2);
	float y = (float)c->cy;
	uint32_t shown = 0;
	for (int k = 0; k < MAX_LINES && shown < c->max_lines; k++) {
		int i = (c->head - k + MAX_LINES) % MAX_LINES;
		struct chat_line *l = &c->lines[i];
		if (!l->used)
			break;
		uint32_t nh = obs_source_get_height(l->name_src), th = obs_source_get_height(l->text_src);
		uint32_t tw = obs_source_get_width(l->text_src), nw = obs_source_get_width(l->name_src);
		float h = nh + th + pad * 1.5f;
		if (y - h < 0.0f)
			break;
		y -= h;
		/* slide up and fade in when new, fade out before hiding */
		float a = fminf(1.0f, l->age / 0.25f);
		if (c->hide_after > 0.0f)
			a = fminf(a, fmaxf(0.0f, (c->hide_after + 0.5f - l->age) / 0.5f));
		float slide = (1.0f - a) * 12.0f * (k == 0);
		float w = (float)((tw > nw ? tw : nw)) + pad * 2.0f;
		if (w > c->cx)
			w = (float)c->cx;
		gs_matrix_push();
		gs_matrix_translate3f(0.0f, slide, 0.0f);
		if (a > 0.0f) {
			draw_rect(c->box_color, a, 0.0f, y, w, h - pad * 0.5f);
			/* text sources have no opacity of their own: fade by skipping them near zero */
			if (a > 0.3f) {
				gs_matrix_push();
				gs_matrix_translate3f(pad, y + pad * 0.5f, 0.0f);
				obs_source_video_render(l->name_src);
				gs_matrix_translate3f(0.0f, (float)nh, 0.0f);
				obs_source_video_render(l->text_src);
				gs_matrix_pop();
			}
		}
		gs_matrix_pop();
		shown++;
	}
}

static void chat_enum(void *data, obs_source_enum_proc_t cb, void *param)
{
	struct chat_source *c = data;
	for (int i = 0; i < MAX_LINES; i++) {
		cb(c->self, c->lines[i].name_src, param);
		cb(c->self, c->lines[i].text_src, param);
	}
}

static bool test_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	calldata_t cd = {0};
	calldata_set_string(&cd, "name", "myobs");
	calldata_set_string(&cd, "text", obs_module_text("Chat.TestMessage"));
	calldata_set_int(&cd, "color", 0xFF4AB0FF);
	calldata_set_string(&cd, "badges", "");
	proc_add(data, &cd);
	calldata_free(&cd);
	return false;
}

static obs_properties_t *chat_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_text(props, "info", obs_module_text("Chat.Info"), OBS_TEXT_INFO);
	obs_properties_add_int(props, "width", obs_module_text("Chat.Width"), 100, 3840, 10);
	obs_properties_add_int(props, "height", obs_module_text("Chat.Height"), 100, 2160, 10);
	obs_properties_add_int_slider(props, "max_lines", obs_module_text("Chat.MaxLines"), 1, MAX_LINES, 1);
	obs_properties_add_text(props, "font_face", obs_module_text("LT.Font"), OBS_TEXT_DEFAULT);
	obs_properties_add_int_slider(props, "font_size", obs_module_text("LT.FontSize"), 12, 96, 1);
	obs_properties_add_color(props, "text_color", obs_module_text("Chat.TextColor"));
	obs_properties_add_color_alpha(props, "box_color", obs_module_text("LT.BarColor"));
	obs_property_t *h =
		obs_properties_add_float(props, "hide_after", obs_module_text("Chat.HideAfter"), 0.0, 600.0, 1.0);
	obs_property_float_set_suffix(h, " s");
	obs_property_set_long_description(h, obs_module_text("LT.AutoHide.Tip"));
	obs_properties_add_bool(props, "show_badges", obs_module_text("Chat.Badges"));
	obs_properties_add_button2(props, "test", obs_module_text("Chat.Test"), test_clicked, data);
	return props;
}

static void chat_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "width", 600);
	obs_data_set_default_int(s, "height", 700);
	obs_data_set_default_int(s, "max_lines", 10);
#ifdef _WIN32
	obs_data_set_default_string(s, "font_face", "Segoe UI");
#else
	obs_data_set_default_string(s, "font_face", "Sans Serif");
#endif
	obs_data_set_default_int(s, "font_size", 30);
	obs_data_set_default_int(s, "text_color", 0xFFFFFFFF);
	obs_data_set_default_int(s, "box_color", 0xB0201A16);
	obs_data_set_default_double(s, "hide_after", 0.0);
	obs_data_set_default_bool(s, "show_badges", true);
}

struct obs_source_info myobs_chat_source = {
	.id = "myobs_chat",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW,
	.icon_type = OBS_ICON_TYPE_TEXT,
	.get_name = chat_name,
	.create = chat_create,
	.destroy = chat_destroy,
	.update = chat_update,
	.get_defaults = chat_defaults,
	.get_properties = chat_properties,
	.get_width = chat_width,
	.get_height = chat_height,
	.video_tick = chat_tick,
	.video_render = chat_render,
	.enum_active_sources = chat_enum,
};
