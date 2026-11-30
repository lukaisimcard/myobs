/* myobs: Source Record filter. Records one source (with its filters) to its own file, with its
 * own encoder: the parent is rendered in a private obs_view at the source's size, which feeds a
 * video encoder, an AAC encoder on a mixer track, and an ffmpeg_muxer output.
 * Starts and stops by hand (filter buttons, hotkeys) or together with the main recording and/or
 * stream. All starts and stops run on the UI thread; tasks carry a weak reference to the filter. */
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/dstr.h>
#include <util/platform.h>

#include <string.h>

#define S_MODE "mode"
#define S_PATH "path"
#define S_FORMAT "format"
#define S_ENCODER "encoder"
#define S_BITRATE "bitrate"
#define S_TRACK "audio_track"

enum mode { MODE_MANUAL, MODE_RECORDING, MODE_STREAMING, MODE_EITHER };

struct srec {
	obs_source_t *ctx;
	obs_view_t *view;
	video_t *video;
	obs_encoder_t *venc;
	obs_encoder_t *aenc;
	obs_output_t *out;
	obs_hotkey_pair_id hotkeys;

	int mode;
	char *path;
	char *format;
	char *encoder;
	int bitrate;
	int track; /* mixer track 1..6 (ffmpeg_muxer needs an audio track) */
	struct dstr file;
};

static const char *preferred_encoders[] = {"obs_nvenc_h264_tex", "jim_nvenc", "h264_texture_amf", "obs_qsv11_v2",
					   "obs_qsv11", "obs_x264"};

static bool encoder_usable(const char *id)
{
	const char *eid;
	for (size_t i = 0; obs_enum_encoder_types(i, &eid); i++)
		if (strcmp(eid, id) == 0)
			return (obs_get_encoder_caps(id) & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL)) ==
			       0;
	return false;
}

static const char *default_encoder(void)
{
	for (size_t i = 0; i < sizeof(preferred_encoders) / sizeof(preferred_encoders[0]); i++)
		if (encoder_usable(preferred_encoders[i]))
			return preferred_encoders[i];
	return "obs_x264";
}

/* ---- UI thread tasks with a weak reference ---- */

typedef void (*srec_task_fn)(struct srec *s);

struct task {
	obs_weak_source_t *weak;
	srec_task_fn fn;
};

static void run_task(void *param)
{
	struct task *t = param;
	obs_source_t *src = obs_weak_source_get_source(t->weak);
	if (src) {
		struct srec *s = obs_obj_get_data(src);
		if (s)
			t->fn(s);
		obs_source_release(src);
	}
	obs_weak_source_release(t->weak);
	bfree(t);
}

static void queue_ui(struct srec *s, srec_task_fn fn)
{
	struct task *t = bzalloc(sizeof(*t));
	t->weak = obs_source_get_weak_source(s->ctx);
	t->fn = fn;
	obs_queue_task(OBS_TASK_UI, run_task, t, false);
}

/* ---- recording ---- */

static bool recording(struct srec *s)
{
	return s->out != NULL;
}

static void output_stopped(void *data, calldata_t *cd);

static void teardown(struct srec *s)
{
	if (s->out) {
		signal_handler_t *sh = obs_output_get_signal_handler(s->out);
		signal_handler_disconnect(sh, "stop", output_stopped, s);
		obs_output_release(s->out);
		s->out = NULL;
	}
	obs_encoder_release(s->venc);
	obs_encoder_release(s->aenc);
	s->venc = s->aenc = NULL;
	if (s->view) {
		obs_view_remove(s->view);
		obs_view_set_source(s->view, 0, NULL);
		obs_view_destroy(s->view);
		s->view = NULL;
		s->video = NULL;
	}
}

static void stopped_task(struct srec *s)
{
	/* "stop" was signalled: the output may still report active for a moment, release anyway */
	if (!s->out)
		return;
	blog(LOG_INFO, "[myobs] source record: '%s' saved %s", obs_source_get_name(obs_filter_get_parent(s->ctx)),
	     s->file.array ? s->file.array : "");
	teardown(s);
}

static void output_stopped(void *data, calldata_t *cd)
{
	struct srec *s = data;
	int code = (int)calldata_int(cd, "code");
	if (code != OBS_OUTPUT_SUCCESS)
		blog(LOG_WARNING, "[myobs] source record: output stopped with code %d", code);
	queue_ui(s, stopped_task);
}

static char *sanitize(const char *name)
{
	char *out = bstrdup(name && *name ? name : "Source");
	for (char *p = out; *p; p++)
		if (strchr("\\/:*?\"<>|", *p))
			*p = '_';
	return out;
}

static void start(struct srec *s)
{
	if (recording(s))
		return;
	obs_source_t *parent = obs_filter_get_parent(s->ctx);
	if (!parent || !obs_source_enabled(s->ctx))
		return;
	const char *pname = obs_source_get_name(parent);

	struct obs_video_info ovi;
	if (!obs_get_video_info(&ovi))
		return;
	uint32_t cx = obs_source_get_width(parent), cy = obs_source_get_height(parent);
	if (!cx || !cy) {
		cx = ovi.base_width;
		cy = ovi.base_height;
	}
	cx &= ~1u;
	cy &= ~1u;
	ovi.base_width = ovi.output_width = cx;
	ovi.base_height = ovi.output_height = cy;

	/* file name: <dir>/<source> <date time>.<ext> */
	struct dstr dir = {0};
	if (s->path && *s->path) {
		dstr_copy(&dir, s->path);
	} else {
		char *rec = obs_frontend_get_current_record_output_path();
		dstr_copy(&dir, rec ? rec : ".");
		bfree(rec);
	}
	dstr_replace(&dir, "\\", "/");
	if (dstr_end(&dir) == '/')
		dstr_resize(&dir, dir.len - 1);
	os_mkdirs(dir.array);
	char *stamp = os_generate_formatted_filename(s->format && *s->format ? s->format : "mkv", true,
						     "%CCYY-%MM-%DD %hh-%mm-%ss");
	char *clean = sanitize(pname);
	dstr_printf(&s->file, "%s/%s %s", dir.array, clean, stamp);
	bfree(clean);
	bfree(stamp);
	dstr_free(&dir);

	s->view = obs_view_create();
	obs_view_set_source(s->view, 0, parent);
	s->video = obs_view_add2(s->view, &ovi);
	if (!s->video) {
		blog(LOG_WARNING, "[myobs] source record: '%s' could not create a video mix", pname);
		teardown(s);
		return;
	}

	struct dstr name = {0};
	dstr_printf(&name, "myobs source record: %s", pname);

	const char *enc = s->encoder && *s->encoder && encoder_usable(s->encoder) ? s->encoder : default_encoder();
	obs_data_t *vs = obs_encoder_defaults(enc);
	if (!vs)
		vs = obs_data_create();
	obs_data_set_string(vs, "rate_control", "CBR");
	obs_data_set_int(vs, "bitrate", s->bitrate);
	obs_data_set_int(vs, "keyint_sec", 2);
	if (strcmp(enc, "obs_x264") == 0)
		obs_data_set_string(vs, "preset", "veryfast");
	s->venc = obs_video_encoder_create(enc, name.array, vs, NULL);
	obs_data_release(vs);
	if (!s->venc && strcmp(enc, "obs_x264") != 0) {
		vs = obs_data_create();
		obs_data_set_string(vs, "rate_control", "CBR");
		obs_data_set_int(vs, "bitrate", s->bitrate);
		obs_data_set_string(vs, "preset", "veryfast");
		enc = "obs_x264";
		s->venc = obs_video_encoder_create(enc, name.array, vs, NULL);
		obs_data_release(vs);
	}
	if (!s->venc) {
		blog(LOG_WARNING, "[myobs] source record: '%s' could not create encoder", pname);
		dstr_free(&name);
		teardown(s);
		return;
	}
	obs_encoder_set_video(s->venc, s->video);

	{
		/* the muxer needs audio: record the picked mixer track (tip: a track nothing is routed to
		 * gives a silent file) */
		int track = s->track >= 1 && s->track <= MAX_AUDIO_MIXES ? s->track : 1;
		obs_data_t *as = obs_data_create();
		obs_data_set_int(as, "bitrate", 192);
		s->aenc = obs_audio_encoder_create("ffmpeg_aac", name.array, as, (size_t)(track - 1), NULL);
		obs_data_release(as);
		if (s->aenc)
			obs_encoder_set_audio(s->aenc, obs_get_audio());
	}

	obs_data_t *os = obs_data_create();
	obs_data_set_string(os, "path", s->file.array);
	s->out = obs_output_create("ffmpeg_muxer", name.array, os, NULL);
	obs_data_release(os);
	dstr_free(&name);
	if (!s->out) {
		teardown(s);
		return;
	}
	obs_output_set_video_encoder(s->out, s->venc);
	if (s->aenc)
		obs_output_set_audio_encoder(s->out, s->aenc, 0);
	signal_handler_connect(obs_output_get_signal_handler(s->out), "stop", output_stopped, s);

	if (!obs_output_start(s->out)) {
		const char *err = obs_output_get_last_error(s->out);
		blog(LOG_WARNING, "[myobs] source record: '%s' failed to start: %s", pname, err ? err : "unknown error");
		teardown(s);
		return;
	}
	blog(LOG_INFO, "[myobs] source record: '%s' -> %s (%ux%u, %s, %d kbps, audio track %d)", pname, s->file.array,
	     cx, cy, enc, s->bitrate, s->track >= 1 ? s->track : 1);
}

static void stop(struct srec *s)
{
	if (s->out && obs_output_active(s->out))
		obs_output_stop(s->out);
	else if (s->out)
		teardown(s);
}

static bool main_wants(struct srec *s)
{
	bool rec = obs_frontend_recording_active(), str = obs_frontend_streaming_active();
	return (s->mode == MODE_RECORDING && rec) || (s->mode == MODE_STREAMING && str) ||
	       (s->mode == MODE_EITHER && (rec || str));
}

static void sync_task(struct srec *s)
{
	if (s->mode == MODE_MANUAL)
		return;
	if (main_wants(s))
		start(s);
	else
		stop(s);
}

static void frontend_event(enum obs_frontend_event event, void *data)
{
	struct srec *s = data;
	switch (event) {
	case OBS_FRONTEND_EVENT_RECORDING_STARTED:
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
		sync_task(s);
		break;
	case OBS_FRONTEND_EVENT_RECORDING_STOPPING:
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
	case OBS_FRONTEND_EVENT_RECORDING_STOPPED:
	case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
		/* *_active() is still true while stopping: decide by what is stopping */
		if (s->mode == MODE_RECORDING && (event == OBS_FRONTEND_EVENT_RECORDING_STOPPING ||
						  event == OBS_FRONTEND_EVENT_RECORDING_STOPPED))
			stop(s);
		else if (s->mode == MODE_STREAMING && (event == OBS_FRONTEND_EVENT_STREAMING_STOPPING ||
						       event == OBS_FRONTEND_EVENT_STREAMING_STOPPED))
			stop(s);
		else if (s->mode == MODE_EITHER) {
			bool rec_stop = event == OBS_FRONTEND_EVENT_RECORDING_STOPPING ||
					event == OBS_FRONTEND_EVENT_RECORDING_STOPPED;
			bool other = rec_stop ? obs_frontend_streaming_active() : obs_frontend_recording_active();
			if (!other)
				stop(s);
		}
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
	case OBS_FRONTEND_EVENT_EXIT:
		teardown(s);
		break;
	default:
		break;
	}
}

/* ---- hotkeys and buttons ---- */

static void start_task(struct srec *s)
{
	start(s);
}
static void stop_task(struct srec *s)
{
	stop(s);
}

static bool hotkey_start(void *data, obs_hotkey_pair_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct srec *s = data;
	if (!pressed || recording(s))
		return false;
	queue_ui(s, start_task);
	return true;
}

static bool hotkey_stop(void *data, obs_hotkey_pair_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct srec *s = data;
	if (!pressed || !recording(s))
		return false;
	queue_ui(s, stop_task);
	return true;
}

static bool button_start(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	start(data);
	return false;
}

static bool button_stop(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	stop(data);
	return false;
}

/* ---- source callbacks ---- */

static const char *srec_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("SourceRecord");
}

static void srec_update(void *data, obs_data_t *settings)
{
	struct srec *s = data;
	s->mode = (int)obs_data_get_int(settings, S_MODE);
	bfree(s->path);
	bfree(s->format);
	bfree(s->encoder);
	s->path = bstrdup(obs_data_get_string(settings, S_PATH));
	s->format = bstrdup(obs_data_get_string(settings, S_FORMAT));
	s->encoder = bstrdup(obs_data_get_string(settings, S_ENCODER));
	s->bitrate = (int)obs_data_get_int(settings, S_BITRATE);
	s->track = (int)obs_data_get_int(settings, S_TRACK);
	/* e.g. "with recording" picked while the main recording runs */
	queue_ui(s, sync_task);
}

static void *srec_create(obs_data_t *settings, obs_source_t *ctx)
{
	struct srec *s = bzalloc(sizeof(*s));
	s->ctx = ctx;
	s->hotkeys = obs_hotkey_pair_register_source(ctx, "myobs_source_record.start", obs_module_text("Hotkey.Start"),
						     "myobs_source_record.stop", obs_module_text("Hotkey.Stop"),
						     hotkey_start, hotkey_stop, s, s);
	obs_frontend_add_event_callback(frontend_event, s);
	srec_update(s, settings);
	return s;
}

static void srec_destroy(void *data)
{
	struct srec *s = data;
	obs_frontend_remove_event_callback(frontend_event, s);
	teardown(s);
	bfree(s->path);
	bfree(s->format);
	bfree(s->encoder);
	dstr_free(&s->file);
	bfree(s);
}

static void srec_filter_remove(void *data, obs_source_t *parent)
{
	UNUSED_PARAMETER(parent);
	teardown(data);
}

static void srec_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_MODE, MODE_RECORDING);
	obs_data_set_default_string(settings, S_FORMAT, "mkv");
	obs_data_set_default_string(settings, S_ENCODER, default_encoder());
	obs_data_set_default_int(settings, S_BITRATE, 8000);
	obs_data_set_default_int(settings, S_TRACK, 1);
}

static obs_properties_t *srec_properties(void *data)
{
	struct srec *s = data;
	obs_properties_t *props = obs_properties_create();

	obs_property_t *p = obs_properties_add_list(props, S_MODE, obs_module_text("Mode"), OBS_COMBO_TYPE_LIST,
						    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Mode.Recording"), MODE_RECORDING);
	obs_property_list_add_int(p, obs_module_text("Mode.Streaming"), MODE_STREAMING);
	obs_property_list_add_int(p, obs_module_text("Mode.Either"), MODE_EITHER);
	obs_property_list_add_int(p, obs_module_text("Mode.Manual"), MODE_MANUAL);

	p = obs_properties_add_path(props, S_PATH, obs_module_text("Path"), OBS_PATH_DIRECTORY, NULL, NULL);
	obs_property_set_long_description(p, obs_module_text("Path.Tip"));

	p = obs_properties_add_list(props, S_FORMAT, obs_module_text("Format"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("Format.mkv"), "mkv");
	obs_property_list_add_string(p, "MP4", "mp4");
	obs_property_list_add_string(p, "MOV", "mov");

	p = obs_properties_add_list(props, S_ENCODER, obs_module_text("Encoder"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	const char *id;
	for (size_t i = 0; obs_enum_encoder_types(i, &id); i++) {
		if (obs_get_encoder_type(id) != OBS_ENCODER_VIDEO)
			continue;
		if (obs_get_encoder_caps(id) & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL))
			continue;
		obs_property_list_add_string(p, obs_encoder_get_display_name(id), id);
	}

	p = obs_properties_add_int(props, S_BITRATE, obs_module_text("Bitrate"), 500, 200000, 500);
	obs_property_int_set_suffix(p, " kbps");

	p = obs_properties_add_list(props, S_TRACK, obs_module_text("Audio"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_set_long_description(p, obs_module_text("Audio.Tip"));
	for (int i = 1; i <= MAX_AUDIO_MIXES; i++) {
		struct dstr t = {0};
		dstr_printf(&t, obs_module_text("Audio.Track"), i);
		obs_property_list_add_int(p, t.array, i);
		dstr_free(&t);
	}

	obs_properties_add_button2(props, "start", obs_module_text("Start"), button_start, s);
	obs_properties_add_button2(props, "stop", obs_module_text("Stop"), button_stop, s);
	obs_properties_add_text(props, "info", obs_module_text("Info"), OBS_TEXT_INFO);
	return props;
}

static void srec_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct srec *s = data;
	obs_source_skip_video_filter(s->ctx);
}

struct obs_source_info myobs_source_record_filter = {
	.id = "myobs_source_record",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = srec_name,
	.create = srec_create,
	.destroy = srec_destroy,
	.update = srec_update,
	.get_defaults = srec_defaults,
	.get_properties = srec_properties,
	.video_render = srec_render,
	.filter_remove = srec_filter_remove,
};
