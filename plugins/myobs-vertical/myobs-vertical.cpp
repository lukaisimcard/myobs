/*
 * myobs Vertical: a second canvas (1080x1920 by default) with its own scenes, a dock with its
 * scene list, sources and a live preview, plus its own Record and Stream outputs.
 *
 * - The canvas is a frontend canvas (obs_frontend_add_canvas), so its scenes are saved and
 *   loaded with the scene collection by the frontend itself. The current vertical scene is
 *   saved through a frontend save callback.
 * - Sources are shared with the main canvas: "Add from main" puts the same source (or a whole
 *   main scene) into the vertical scene, with quick layouts (fit, fill, top/bottom half).
 * - Outputs: own video encoder on the canvas video, AAC on the main audio mix. They can start
 *   and stop with the main stream / recording.
 * - Output settings (server, key, bitrate, encoder, folder) are global, in the module config.
 *
 * Test hook: MYOBS_VERTICAL_TEST=<dir> fills an empty vertical scene with the current main
 * scene, docks the panel on the right, records 3 s into <dir> and logs the file name.
 */

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <util/dstr.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-vertical", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs Vertical: second canvas with its own scenes, preview, recording and streaming";
}

#define T(x) QString::fromUtf8(obs_module_text(x))
#define CANVAS_NAME "Vertical"
#define SAVE_KEY "myobs-vertical"

/* ---- settings ------------------------------------------------------------ */

struct VSettings {
	int width = 1080;
	int height = 1920;
	std::string encoder;
	int vbitrate = 6000;
	int abitrate = 160;
	std::string server;
	std::string key;
	std::string rec_dir;
	std::string rec_format = "mkv";
	bool with_main_stream = false;
	bool with_main_record = false;
};

static VSettings g_set;

static std::string config_file()
{
	char *p = obs_module_config_path("vertical.json");
	std::string s = p ? p : "";
	bfree(p);
	return s;
}

static void load_settings()
{
	obs_data_t *d = obs_data_create_from_json_file_safe(config_file().c_str(), "bak");
	if (!d)
		d = obs_data_create();
	obs_data_set_default_int(d, "width", 1080);
	obs_data_set_default_int(d, "height", 1920);
	obs_data_set_default_int(d, "vbitrate", 6000);
	obs_data_set_default_int(d, "abitrate", 160);
	obs_data_set_default_string(d, "rec_format", "mkv");
	g_set.width = (int)obs_data_get_int(d, "width");
	g_set.height = (int)obs_data_get_int(d, "height");
	g_set.encoder = obs_data_get_string(d, "encoder");
	g_set.vbitrate = (int)obs_data_get_int(d, "vbitrate");
	g_set.abitrate = (int)obs_data_get_int(d, "abitrate");
	g_set.server = obs_data_get_string(d, "server");
	g_set.key = obs_data_get_string(d, "key");
	g_set.rec_dir = obs_data_get_string(d, "rec_dir");
	g_set.rec_format = obs_data_get_string(d, "rec_format");
	g_set.with_main_stream = obs_data_get_bool(d, "with_main_stream");
	g_set.with_main_record = obs_data_get_bool(d, "with_main_record");
	obs_data_release(d);
	if (g_set.width < 16 || g_set.width > 8192)
		g_set.width = 1080;
	if (g_set.height < 16 || g_set.height > 8192)
		g_set.height = 1920;
	if (g_set.rec_dir.empty()) {
		QString def = QDir::homePath() + "/Videos";
		g_set.rec_dir = def.toUtf8().constData();
	}
}

static void save_settings()
{
	char *dir = obs_module_config_path("");
	if (dir)
		os_mkdirs(dir);
	bfree(dir);
	obs_data_t *d = obs_data_create();
	obs_data_set_int(d, "width", g_set.width);
	obs_data_set_int(d, "height", g_set.height);
	obs_data_set_string(d, "encoder", g_set.encoder.c_str());
	obs_data_set_int(d, "vbitrate", g_set.vbitrate);
	obs_data_set_int(d, "abitrate", g_set.abitrate);
	obs_data_set_string(d, "server", g_set.server.c_str());
	obs_data_set_string(d, "key", g_set.key.c_str());
	obs_data_set_string(d, "rec_dir", g_set.rec_dir.c_str());
	obs_data_set_string(d, "rec_format", g_set.rec_format.c_str());
	obs_data_set_bool(d, "with_main_stream", g_set.with_main_stream);
	obs_data_set_bool(d, "with_main_record", g_set.with_main_record);
	obs_data_save_json_safe(d, config_file().c_str(), "tmp", "bak");
	obs_data_release(d);
}

/* video encoders usable for the vertical outputs, best first */
static std::vector<std::pair<std::string, std::string>> video_encoders()
{
	std::vector<std::pair<std::string, std::string>> list;
	const char *id;
	for (size_t i = 0; obs_enum_encoder_types(i, &id); i++) {
		if (obs_get_encoder_type(id) != OBS_ENCODER_VIDEO)
			continue;
		const uint32_t caps = obs_get_encoder_caps(id);
		if (caps & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL))
			continue;
		const char *codec = obs_get_encoder_codec(id);
		if (!codec || (strcmp(codec, "h264") != 0 && strcmp(codec, "hevc") != 0 && strcmp(codec, "av1") != 0))
			continue;
		list.emplace_back(id, obs_encoder_get_display_name(id));
	}
	return list;
}

static std::string pick_encoder()
{
	auto list = video_encoders();
	for (auto &e : list)
		if (e.first == g_set.encoder)
			return e.first;
	static const char *preferred[] = {"obs_nvenc_h264_tex", "jim_nvenc", "h264_texture_amf", "obs_qsv11_v2",
					  "obs_x264"};
	for (const char *p : preferred)
		for (auto &e : list)
			if (e.first == p)
				return e.first;
	return list.empty() ? "obs_x264" : list.front().first;
}

/* ---- canvas -------------------------------------------------------------- */

static std::mutex g_canvas_mutex;
static obs_canvas_t *g_canvas = nullptr; /* strong ref */
static std::string g_pending_scene;       /* scene name from the collection, applied on setup */

static obs_canvas_t *canvas_ref()
{
	std::lock_guard<std::mutex> lock(g_canvas_mutex);
	return g_canvas ? obs_canvas_get_ref(g_canvas) : nullptr;
}

static void canvas_video_info(obs_video_info *ovi)
{
	obs_get_video_info(ovi);
	ovi->base_width = (uint32_t)g_set.width;
	ovi->base_height = (uint32_t)g_set.height;
	ovi->output_width = (uint32_t)g_set.width;
	ovi->output_height = (uint32_t)g_set.height;
}

static obs_source_t *current_vertical_scene()
{
	obs_canvas_t *c = canvas_ref();
	obs_source_t *s = c ? obs_canvas_get_channel(c, 0) : nullptr;
	obs_canvas_release(c);
	return s;
}

static void set_vertical_scene(obs_source_t *scene)
{
	obs_canvas_t *c = canvas_ref();
	if (c)
		obs_canvas_set_channel(c, 0, scene);
	obs_canvas_release(c);
}

static std::vector<obs_source_t *> vertical_scenes() /* new refs */
{
	std::vector<obs_source_t *> v;
	obs_canvas_t *c = canvas_ref();
	if (!c)
		return v;
	obs_canvas_enum_scenes(
		c,
		[](void *p, obs_source_t *s) {
			static_cast<std::vector<obs_source_t *> *>(p)->push_back(obs_source_get_ref(s));
			return true;
		},
		&v);
	obs_canvas_release(c);
	return v;
}

static void release_all(std::vector<obs_source_t *> &v)
{
	for (obs_source_t *s : v)
		obs_source_release(s);
	v.clear();
}

/* ---- outputs ------------------------------------------------------------- */

class VerticalDock;
static QPointer<VerticalDock> g_dock;

struct Outputs {
	obs_encoder_t *venc = nullptr;
	obs_encoder_t *aenc = nullptr;
	obs_output_t *record = nullptr;
	obs_output_t *stream = nullptr;
	obs_output_t *vcam = nullptr;
	obs_service_t *service = nullptr;
	std::string last_file;
	std::string last_error;
};
static Outputs g_out;

static void notify_dock();

static bool output_active(obs_output_t *o)
{
	return o && obs_output_active(o);
}

static void release_encoders_if_idle()
{
	if (output_active(g_out.record) || output_active(g_out.stream))
		return;
	obs_output_release(g_out.record);
	obs_output_release(g_out.stream);
	obs_service_release(g_out.service);
	obs_encoder_release(g_out.venc);
	obs_encoder_release(g_out.aenc);
	g_out.record = g_out.stream = nullptr;
	g_out.service = nullptr;
	g_out.venc = g_out.aenc = nullptr;
}

static bool ensure_encoders()
{
	if (g_out.venc && g_out.aenc)
		return true;
	obs_canvas_t *c = canvas_ref();
	video_t *video = c ? obs_canvas_get_video(c) : nullptr;
	obs_canvas_release(c);
	if (!video) {
		g_out.last_error = obs_module_text("Vertical.Error.NoCanvas");
		return false;
	}
	const std::string id = pick_encoder();
	obs_data_t *vs = obs_data_create();
	obs_data_set_string(vs, "rate_control", "CBR");
	obs_data_set_int(vs, "bitrate", g_set.vbitrate);
	obs_data_set_int(vs, "keyint_sec", 2);
	obs_data_set_string(vs, "preset", id == "obs_x264" ? "veryfast" : "p5");
	obs_data_set_string(vs, "preset2", "p5");
	g_out.venc = obs_video_encoder_create(id.c_str(), "myobs vertical video", vs, nullptr);
	obs_data_release(vs);
	if (!g_out.venc && id != "obs_x264") {
		obs_data_t *fs = obs_data_create();
		obs_data_set_string(fs, "rate_control", "CBR");
		obs_data_set_int(fs, "bitrate", g_set.vbitrate);
		obs_data_set_int(fs, "keyint_sec", 2);
		obs_data_set_string(fs, "preset", "veryfast");
		g_out.venc = obs_video_encoder_create("obs_x264", "myobs vertical video", fs, nullptr);
		obs_data_release(fs);
	}
	obs_data_t *as = obs_data_create();
	obs_data_set_int(as, "bitrate", g_set.abitrate);
	g_out.aenc = obs_audio_encoder_create("ffmpeg_aac", "myobs vertical audio", as, 0, nullptr);
	obs_data_release(as);
	if (!g_out.venc || !g_out.aenc) {
		g_out.last_error = obs_module_text("Vertical.Error.NoEncoder");
		obs_encoder_release(g_out.venc);
		obs_encoder_release(g_out.aenc);
		g_out.venc = g_out.aenc = nullptr;
		return false;
	}
	obs_encoder_set_video(g_out.venc, video);
	obs_encoder_set_audio(g_out.aenc, obs_get_audio());
	blog(LOG_INFO, "[myobs-vertical] encoders: %s at %d kbps, %dx%d", obs_encoder_get_id(g_out.venc),
	     g_set.vbitrate, g_set.width, g_set.height);
	return true;
}

static void output_stopped(void *, calldata_t *cd)
{
	const int code = (int)calldata_int(cd, "code");
	obs_output_t *o = static_cast<obs_output_t *>(calldata_ptr(cd, "output"));
	if (code != OBS_OUTPUT_SUCCESS) {
		const char *err = o ? obs_output_get_last_error(o) : nullptr;
		g_out.last_error = err && *err ? err : obs_module_text("Vertical.Error.Generic");
	}
	blog(LOG_INFO, "[myobs-vertical] %s stopped (code %d)", o ? obs_output_get_name(o) : "output", code);
	QMetaObject::invokeMethod(
		QCoreApplication::instance(),
		[]() {
			release_encoders_if_idle();
			notify_dock();
		},
		Qt::QueuedConnection);
}

static void output_started(void *, calldata_t *)
{
	QMetaObject::invokeMethod(QCoreApplication::instance(), []() { notify_dock(); }, Qt::QueuedConnection);
}

static void connect_output(obs_output_t *o)
{
	signal_handler_t *sh = obs_output_get_signal_handler(o);
	signal_handler_connect(sh, "stop", output_stopped, nullptr);
	signal_handler_connect(sh, "start", output_started, nullptr);
}

static std::string make_record_path()
{
	os_mkdirs(g_set.rec_dir.c_str());
	char *name = os_generate_formatted_filename(g_set.rec_format.c_str(), true, "Vertical %CCYY-%MM-%DD %hh-%mm-%ss");
	std::string path = g_set.rec_dir + "/" + (name ? name : "Vertical.mkv");
	bfree(name);
	return path;
}

static bool start_record()
{
	if (output_active(g_out.record))
		return true;
	g_out.last_error.clear();
	if (!ensure_encoders())
		return false;
	if (!g_out.record) {
		g_out.record = obs_output_create("ffmpeg_muxer", "myobs vertical recording", nullptr, nullptr);
		if (!g_out.record)
			return false;
		connect_output(g_out.record);
	}
	g_out.last_file = make_record_path();
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "path", g_out.last_file.c_str());
	obs_output_update(g_out.record, s);
	obs_data_release(s);
	obs_output_set_video_encoder(g_out.record, g_out.venc);
	obs_output_set_audio_encoder(g_out.record, g_out.aenc, 0);
	if (!obs_output_start(g_out.record)) {
		const char *err = obs_output_get_last_error(g_out.record);
		g_out.last_error = err && *err ? err : obs_module_text("Vertical.Error.Generic");
		blog(LOG_WARNING, "[myobs-vertical] recording failed to start: %s", g_out.last_error.c_str());
		return false;
	}
	blog(LOG_INFO, "[myobs-vertical] recording to %s", g_out.last_file.c_str());
	return true;
}

static bool start_stream()
{
	if (output_active(g_out.stream))
		return true;
	g_out.last_error.clear();
	if (g_set.server.empty()) {
		g_out.last_error = obs_module_text("Vertical.Error.NoServer");
		return false;
	}
	if (!ensure_encoders())
		return false;
	obs_service_release(g_out.service);
	obs_data_t *ss = obs_data_create();
	obs_data_set_string(ss, "server", g_set.server.c_str());
	obs_data_set_string(ss, "key", g_set.key.c_str());
	obs_data_set_bool(ss, "use_auth", false);
	g_out.service = obs_service_create_private("rtmp_custom", "myobs vertical service", ss);
	obs_data_release(ss);
	if (!g_out.stream) {
		g_out.stream = obs_output_create("rtmp_output", "myobs vertical stream", nullptr, nullptr);
		if (!g_out.stream)
			return false;
		connect_output(g_out.stream);
	}
	obs_output_set_video_encoder(g_out.stream, g_out.venc);
	obs_output_set_audio_encoder(g_out.stream, g_out.aenc, 0);
	obs_output_set_service(g_out.stream, g_out.service);
	obs_output_set_reconnect_settings(g_out.stream, 25, 2);
	if (!obs_output_start(g_out.stream)) {
		const char *err = obs_output_get_last_error(g_out.stream);
		g_out.last_error = err && *err ? err : obs_module_text("Vertical.Error.Generic");
		blog(LOG_WARNING, "[myobs-vertical] stream failed to start: %s", g_out.last_error.c_str());
		return false;
	}
	blog(LOG_INFO, "[myobs-vertical] streaming to %s", g_set.server.c_str());
	return true;
}

static void stop_output(obs_output_t *o)
{
	if (output_active(o))
		obs_output_stop(o);
}

/* Vertical virtual camera: the same shared-memory camera the main one uses, so only one of the two
 * can run. Off unless started from the dock. */
static bool start_vcam()
{
	if (output_active(g_out.vcam))
		return true;
	g_out.last_error.clear();
	obs_output_t *main_vcam = obs_frontend_get_virtualcam_output();
	const bool main_on = main_vcam && obs_output_active(main_vcam);
	obs_output_release(main_vcam);
	if (main_on) {
		g_out.last_error = obs_module_text("Vertical.Error.VcamBusy");
		return false;
	}
	obs_canvas_t *c = canvas_ref();
	video_t *video = c ? obs_canvas_get_video(c) : nullptr;
	obs_canvas_release(c);
	if (!video) {
		g_out.last_error = obs_module_text("Vertical.Error.NoCanvas");
		return false;
	}
	if (!g_out.vcam) {
		g_out.vcam = obs_output_create("virtualcam_output", "myobs vertical virtualcam", nullptr, nullptr);
		if (!g_out.vcam) {
			g_out.last_error = obs_module_text("Vertical.Error.NoVcam");
			return false;
		}
		connect_output(g_out.vcam);
	}
	obs_output_set_media(g_out.vcam, video, obs_get_audio());
	if (!obs_output_start(g_out.vcam)) {
		const char *err = obs_output_get_last_error(g_out.vcam);
		g_out.last_error = err && *err ? err : obs_module_text("Vertical.Error.Generic");
		return false;
	}
	blog(LOG_INFO, "[myobs-vertical] virtual camera started");
	return true;
}

static void force_stop_all()
{
	if (g_out.vcam) {
		if (obs_output_active(g_out.vcam))
			obs_output_force_stop(g_out.vcam);
		signal_handler_t *sh = obs_output_get_signal_handler(g_out.vcam);
		signal_handler_disconnect(sh, "stop", output_stopped, nullptr);
		signal_handler_disconnect(sh, "start", output_started, nullptr);
		obs_output_release(g_out.vcam);
		g_out.vcam = nullptr;
	}
	for (obs_output_t *o : {g_out.record, g_out.stream}) {
		if (!o)
			continue;
		if (obs_output_active(o))
			obs_output_force_stop(o);
		signal_handler_t *sh = obs_output_get_signal_handler(o);
		signal_handler_disconnect(sh, "stop", output_stopped, nullptr);
		signal_handler_disconnect(sh, "start", output_started, nullptr);
	}
	release_encoders_if_idle();
}

/* ---- preview ------------------------------------------------------------- */

class VerticalPreview : public QWidget {
public:
	explicit VerticalPreview(QWidget *parent) : QWidget(parent)
	{
		setAttribute(Qt::WA_PaintOnScreen);
		setAttribute(Qt::WA_StaticContents);
		setAttribute(Qt::WA_NoSystemBackground);
		setAttribute(Qt::WA_OpaquePaintEvent);
		setAttribute(Qt::WA_DontCreateNativeAncestors);
		setAttribute(Qt::WA_NativeWindow);
		setMinimumSize(90, 160);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	}
	~VerticalPreview() override { DestroyDisplay(); }

	QPaintEngine *paintEngine() const override { return nullptr; }

	void DestroyDisplay()
	{
		if (display) {
			obs_display_remove_draw_callback(display, Draw, this);
			obs_display_destroy(display);
			display = nullptr;
		}
	}

protected:
	void showEvent(QShowEvent *e) override
	{
		QWidget::showEvent(e);
		CreateDisplay();
		if (display)
			obs_display_set_enabled(display, true);
	}
	void hideEvent(QHideEvent *e) override
	{
		QWidget::hideEvent(e);
		/* a closed or tabbed away dock would still render the whole vertical canvas a
		 * second time every frame */
		if (display)
			obs_display_set_enabled(display, false);
	}
	void resizeEvent(QResizeEvent *e) override
	{
		QWidget::resizeEvent(e);
		if (display) {
			const qreal r = devicePixelRatioF();
			obs_display_resize(display, (uint32_t)(width() * r), (uint32_t)(height() * r));
		}
	}
	bool nativeEvent(const QByteArray &, void *, qintptr *) override { return false; }

private:
	obs_display_t *display = nullptr;

	void CreateDisplay()
	{
		if (display || !windowHandle() || !isVisible())
			return;
		const qreal r = devicePixelRatioF();
		gs_init_data info = {};
		info.cx = (uint32_t)(width() * r);
		info.cy = (uint32_t)(height() * r);
		info.format = GS_BGRA;
		info.zsformat = GS_ZS_NONE;
#ifdef _WIN32
		info.window.hwnd = (void *)winId();
#else
		return; /* the preview is Windows only for now */
#endif
		display = obs_display_create(&info, 0xFF161616);
		if (display)
			obs_display_add_draw_callback(display, Draw, this);
	}

	static void Draw(void *, uint32_t cx, uint32_t cy)
	{
		obs_canvas_t *c = canvas_ref();
		obs_video_info ovi;
		if (!c || !obs_canvas_get_video_info(c, &ovi) || !ovi.base_width || !ovi.base_height) {
			obs_canvas_release(c);
			return;
		}
		const float s = std::min((float)cx / ovi.base_width, (float)cy / ovi.base_height);
		const int w = (int)(ovi.base_width * s), h = (int)(ovi.base_height * s);
		const int x = ((int)cx - w) / 2, y = ((int)cy - h) / 2;

		gs_viewport_push();
		gs_projection_push();
		gs_ortho(0.0f, (float)ovi.base_width, 0.0f, (float)ovi.base_height, -100.0f, 100.0f);
		gs_set_viewport(x, y, w, h);
		/* black canvas area */
		gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
		struct vec4 black;
		vec4_set(&black, 0.0f, 0.0f, 0.0f, 1.0f);
		gs_effect_set_vec4(gs_effect_get_param_by_name(solid, "color"), &black);
		while (gs_effect_loop(solid, "Solid"))
			gs_draw_sprite(nullptr, 0, ovi.base_width, ovi.base_height);
		obs_canvas_render(c);
		gs_projection_pop();
		gs_viewport_pop();
		obs_canvas_release(c);
	}
};

/* ---- layouts ------------------------------------------------------------- */

enum Layout { LAYOUT_FIT, LAYOUT_FILL, LAYOUT_TOP, LAYOUT_BOTTOM, LAYOUT_CENTER };

static void apply_layout(obs_sceneitem_t *item, Layout l)
{
	const float W = (float)g_set.width, H = (float)g_set.height;
	struct vec2 pos, bounds, scale;
	obs_sceneitem_defer_update_begin(item);
	obs_sceneitem_set_alignment(item, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);
	obs_sceneitem_set_rot(item, 0.0f);
	switch (l) {
	case LAYOUT_CENTER:
		obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_NONE);
		vec2_set(&scale, 1.0f, 1.0f);
		obs_sceneitem_set_scale(item, &scale);
		obs_sceneitem_set_alignment(item, OBS_ALIGN_CENTER);
		vec2_set(&pos, W / 2, H / 2);
		break;
	case LAYOUT_TOP:
	case LAYOUT_BOTTOM:
		obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_OUTER);
		vec2_set(&bounds, W, H / 2);
		obs_sceneitem_set_bounds(item, &bounds);
		obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
		obs_sceneitem_set_bounds_crop(item, true);
		vec2_set(&pos, 0.0f, l == LAYOUT_TOP ? 0.0f : H / 2);
		break;
	case LAYOUT_FILL:
		obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_OUTER);
		vec2_set(&bounds, W, H);
		obs_sceneitem_set_bounds(item, &bounds);
		obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
		obs_sceneitem_set_bounds_crop(item, true);
		vec2_set(&pos, 0.0f, 0.0f);
		break;
	case LAYOUT_FIT:
	default:
		obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
		vec2_set(&bounds, W, H);
		obs_sceneitem_set_bounds(item, &bounds);
		obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
		obs_sceneitem_set_bounds_crop(item, false);
		vec2_set(&pos, 0.0f, 0.0f);
		break;
	}
	obs_sceneitem_set_pos(item, &pos);
	obs_sceneitem_defer_update_end(item);
}

/* ---- settings dialog ----------------------------------------------------- */

static bool edit_settings(QWidget *parent)
{
	QDialog dlg(parent);
	dlg.setWindowTitle(T("Vertical.Settings"));
	auto *form = new QFormLayout();

	auto *w = new QSpinBox();
	w->setRange(16, 8192);
	w->setValue(g_set.width);
	auto *h = new QSpinBox();
	h->setRange(16, 8192);
	h->setValue(g_set.height);
	auto *res = new QHBoxLayout();
	res->addWidget(w);
	res->addWidget(new QLabel("x"));
	res->addWidget(h);
	form->addRow(T("Vertical.Resolution"), res);

	auto *enc = new QComboBox();
	const std::string cur = pick_encoder();
	for (auto &e : video_encoders()) {
		enc->addItem(QString::fromUtf8(e.second.c_str()), QString::fromUtf8(e.first.c_str()));
		if (e.first == cur)
			enc->setCurrentIndex(enc->count() - 1);
	}
	form->addRow(T("Vertical.Encoder"), enc);
	auto *vb = new QSpinBox();
	vb->setRange(500, 100000);
	vb->setSuffix(" kbps");
	vb->setValue(g_set.vbitrate);
	form->addRow(T("Vertical.VideoBitrate"), vb);
	auto *ab = new QComboBox();
	for (int b : {96, 128, 160, 192, 256, 320})
		ab->addItem(QString::number(b) + " kbps", b);
	ab->setCurrentIndex(std::max(0, ab->findData(g_set.abitrate)));
	form->addRow(T("Vertical.AudioBitrate"), ab);

	auto *server = new QLineEdit(QString::fromUtf8(g_set.server.c_str()));
	server->setPlaceholderText("rtmp://live.example.com/app");
	form->addRow(T("Vertical.Server"), server);
	auto *key = new QLineEdit(QString::fromUtf8(g_set.key.c_str()));
	key->setEchoMode(QLineEdit::Password);
	form->addRow(T("Vertical.Key"), key);

	auto *dir = new QLineEdit(QString::fromUtf8(g_set.rec_dir.c_str()));
	auto *browse = new QPushButton(T("Vertical.Browse"));
	QObject::connect(browse, &QPushButton::clicked, &dlg, [&]() {
		QString d = QFileDialog::getExistingDirectory(&dlg, T("Vertical.RecordFolder"), dir->text());
		if (!d.isEmpty())
			dir->setText(d);
	});
	auto *dirRow = new QHBoxLayout();
	dirRow->addWidget(dir);
	dirRow->addWidget(browse);
	form->addRow(T("Vertical.RecordFolder"), dirRow);
	auto *fmt = new QComboBox();
	for (const char *f : {"mkv", "mp4", "mov", "flv"})
		fmt->addItem(f, f);
	fmt->setCurrentIndex(std::max(0, fmt->findData(QString::fromUtf8(g_set.rec_format.c_str()))));
	form->addRow(T("Vertical.RecordFormat"), fmt);

	auto *withStream = new QCheckBox(T("Vertical.WithMainStream"));
	withStream->setChecked(g_set.with_main_stream);
	auto *withRecord = new QCheckBox(T("Vertical.WithMainRecord"));
	withRecord->setChecked(g_set.with_main_record);
	form->addRow(withStream);
	form->addRow(withRecord);

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
	QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	auto *lay = new QVBoxLayout(&dlg);
	lay->addLayout(form);
	lay->addWidget(buttons);

	if (dlg.exec() != QDialog::Accepted)
		return false;

	const bool res_changed = w->value() != g_set.width || h->value() != g_set.height;
	g_set.width = w->value();
	g_set.height = h->value();
	g_set.encoder = enc->currentData().toString().toUtf8().constData();
	g_set.vbitrate = vb->value();
	g_set.abitrate = ab->currentData().toInt();
	g_set.server = server->text().trimmed().toUtf8().constData();
	g_set.key = key->text().trimmed().toUtf8().constData();
	g_set.rec_dir = dir->text().trimmed().toUtf8().constData();
	g_set.rec_format = fmt->currentData().toString().toUtf8().constData();
	g_set.with_main_stream = withStream->isChecked();
	g_set.with_main_record = withRecord->isChecked();
	save_settings();

	const bool busy = output_active(g_out.record) || output_active(g_out.stream);
	if (busy) {
		QMessageBox::information(parent, T("Vertical.Settings"), T("Vertical.AppliesNext"));
	} else {
		release_encoders_if_idle(); /* new encoder settings next start */
		if (res_changed) {
			obs_canvas_t *c = canvas_ref();
			if (c) {
				obs_video_info ovi;
				canvas_video_info(&ovi);
				obs_canvas_reset_video(c, &ovi);
			}
			obs_canvas_release(c);
		}
	}
	return true;
}

/* ---- dock ---------------------------------------------------------------- */

class VerticalDock : public QWidget {
public:
	VerticalDock() : QWidget(nullptr)
	{
		auto *lay = new QVBoxLayout(this);
		lay->setContentsMargins(4, 4, 4, 4);

		auto *top = new QHBoxLayout();
		info = new QLabel();
		auto *settingsBtn = new QToolButton();
		settingsBtn->setText(T("Vertical.Settings"));
		top->addWidget(info, 1);
		top->addWidget(settingsBtn);
		lay->addLayout(top);

		preview = new VerticalPreview(this);
		lay->addWidget(preview, 3);

		lay->addWidget(new QLabel(T("Vertical.Scenes")));
		scenes = new QListWidget();
		scenes->setMaximumHeight(110);
		lay->addWidget(scenes);
		auto *srow = new QHBoxLayout();
		auto *addScene = new QToolButton();
		addScene->setText("+");
		addScene->setToolTip(T("Vertical.AddScene"));
		auto *delScene = new QToolButton();
		delScene->setText("-");
		delScene->setToolTip(T("Vertical.RemoveScene"));
		auto *renScene = new QToolButton();
		renScene->setText(T("Vertical.Rename"));
		srow->addWidget(addScene);
		srow->addWidget(delScene);
		srow->addWidget(renScene);
		srow->addStretch(1);
		lay->addLayout(srow);

		lay->addWidget(new QLabel(T("Vertical.Sources")));
		items = new QListWidget();
		items->setMaximumHeight(140);
		lay->addWidget(items);
		auto *irow = new QHBoxLayout();
		auto *addFromMain = new QToolButton();
		addFromMain->setText(T("Vertical.AddFromMain"));
		addFromMain->setPopupMode(QToolButton::InstantPopup);
		fromMainMenu = new QMenu(addFromMain);
		addFromMain->setMenu(fromMainMenu);
		auto *layoutBtn = new QToolButton();
		layoutBtn->setText(T("Vertical.Layout"));
		layoutBtn->setPopupMode(QToolButton::InstantPopup);
		auto *layoutMenu = new QMenu(layoutBtn);
		layoutBtn->setMenu(layoutMenu);
		auto *up = new QToolButton();
		up->setText("\xE2\x96\xB2");
		auto *down = new QToolButton();
		down->setText("\xE2\x96\xBC");
		auto *remove = new QToolButton();
		remove->setText("-");
		remove->setToolTip(T("Vertical.RemoveSource"));
		irow->addWidget(addFromMain);
		irow->addWidget(layoutBtn);
		irow->addWidget(up);
		irow->addWidget(down);
		irow->addWidget(remove);
		irow->addStretch(1);
		lay->addLayout(irow);

		auto *orow = new QHBoxLayout();
		streamBtn = new QPushButton(T("Vertical.StartStream"));
		recordBtn = new QPushButton(T("Vertical.StartRecord"));
		orow->addWidget(streamBtn);
		orow->addWidget(recordBtn);
		lay->addLayout(orow);
		vcamBtn = new QPushButton(T("Vertical.StartVcam"));
		lay->addWidget(vcamBtn);
		status = new QLabel();
		status->setWordWrap(true);
		lay->addWidget(status);

		connect(settingsBtn, &QToolButton::clicked, this, [this]() {
			edit_settings(this);
			Refresh();
		});
		connect(scenes, &QListWidget::currentRowChanged, this, [this](int row) {
			if (refreshing || row < 0)
				return;
			auto list = vertical_scenes();
			if (row < (int)list.size())
				set_vertical_scene(list[row]);
			release_all(list);
			RefreshItems();
		});
		connect(addScene, &QToolButton::clicked, this, [this]() {
			bool ok = false;
			QString name = QInputDialog::getText(this, T("Vertical.AddScene"), T("Vertical.SceneName"),
							     QLineEdit::Normal, T("Vertical.DefaultScene"), &ok);
			if (!ok || name.trimmed().isEmpty())
				return;
			obs_canvas_t *c = canvas_ref();
			if (c) {
				obs_scene_t *s = obs_canvas_scene_create(c, name.trimmed().toUtf8().constData());
				if (s) {
					obs_canvas_set_channel(c, 0, obs_scene_get_source(s));
					obs_scene_release(s);
				}
			}
			obs_canvas_release(c);
			Refresh();
		});
		connect(delScene, &QToolButton::clicked, this, [this]() {
			auto list = vertical_scenes();
			const int row = scenes->currentRow();
			if (list.size() > 1 && row >= 0 && row < (int)list.size()) {
				obs_source_t *victim = list[row];
				obs_source_t *next = list[row == 0 ? 1 : 0];
				set_vertical_scene(next);
				obs_canvas_scene_remove(obs_scene_from_source(victim));
			}
			release_all(list);
			Refresh();
		});
		connect(renScene, &QToolButton::clicked, this, [this]() {
			obs_source_t *s = current_vertical_scene();
			if (!s)
				return;
			bool ok = false;
			QString name = QInputDialog::getText(this, T("Vertical.Rename"), T("Vertical.SceneName"),
							     QLineEdit::Normal, QString::fromUtf8(obs_source_get_name(s)),
							     &ok);
			if (ok && !name.trimmed().isEmpty())
				obs_source_set_name(s, name.trimmed().toUtf8().constData());
			obs_source_release(s);
			Refresh();
		});
		connect(fromMainMenu, &QMenu::aboutToShow, this, [this]() { FillFromMainMenu(); });

		const std::pair<Layout, const char *> layouts[] = {{LAYOUT_FIT, "Vertical.Layout.Fit"},
								   {LAYOUT_FILL, "Vertical.Layout.Fill"},
								   {LAYOUT_TOP, "Vertical.Layout.Top"},
								   {LAYOUT_BOTTOM, "Vertical.Layout.Bottom"},
								   {LAYOUT_CENTER, "Vertical.Layout.Center"}};
		for (auto &l : layouts) {
			const Layout lay_id = l.first;
			layoutMenu->addAction(T(l.second), this, [this, lay_id]() {
				WithSelectedItem([lay_id](obs_sceneitem_t *it) { apply_layout(it, lay_id); });
			});
		}
		connect(up, &QToolButton::clicked, this, [this]() {
			WithSelectedItem([](obs_sceneitem_t *it) { obs_sceneitem_set_order(it, OBS_ORDER_MOVE_UP); });
			RefreshItems();
		});
		connect(down, &QToolButton::clicked, this, [this]() {
			WithSelectedItem([](obs_sceneitem_t *it) { obs_sceneitem_set_order(it, OBS_ORDER_MOVE_DOWN); });
			RefreshItems();
		});
		connect(remove, &QToolButton::clicked, this, [this]() {
			WithSelectedItem([](obs_sceneitem_t *it) { obs_sceneitem_remove(it); });
			RefreshItems();
		});
		connect(items, &QListWidget::itemChanged, this, [this](QListWidgetItem *li) {
			if (refreshing)
				return;
			obs_source_t *s = current_vertical_scene();
			obs_scene_t *scene = s ? obs_scene_from_source(s) : nullptr;
			obs_sceneitem_t *it = scene ? obs_scene_find_sceneitem_by_id(scene, li->data(Qt::UserRole).toLongLong())
						    : nullptr;
			if (it)
				obs_sceneitem_set_visible(it, li->checkState() == Qt::Checked);
			obs_source_release(s);
		});
		connect(items, &QListWidget::itemDoubleClicked, this, [](QListWidgetItem *li) {
			obs_source_t *s = current_vertical_scene();
			obs_scene_t *scene = s ? obs_scene_from_source(s) : nullptr;
			obs_sceneitem_t *it = scene ? obs_scene_find_sceneitem_by_id(scene, li->data(Qt::UserRole).toLongLong())
						    : nullptr;
			if (it)
				obs_frontend_open_source_properties(obs_sceneitem_get_source(it));
			obs_source_release(s);
		});
		connect(streamBtn, &QPushButton::clicked, this, [this]() {
			if (output_active(g_out.stream))
				stop_output(g_out.stream);
			else
				start_stream();
			Refresh();
		});
		connect(recordBtn, &QPushButton::clicked, this, [this]() {
			if (output_active(g_out.record))
				stop_output(g_out.record);
			else
				start_record();
			Refresh();
		});
		connect(vcamBtn, &QPushButton::clicked, this, [this]() {
			if (output_active(g_out.vcam))
				stop_output(g_out.vcam);
			else
				start_vcam();
			Refresh();
		});

		auto *timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this]() { RefreshStatus(); });
		timer->start(1000);
		Refresh();
	}

	void Refresh()
	{
		refreshing = true;
		scenes->clear();
		auto list = vertical_scenes();
		obs_source_t *cur = current_vertical_scene();
		for (size_t i = 0; i < list.size(); i++) {
			scenes->addItem(QString::fromUtf8(obs_source_get_name(list[i])));
			if (list[i] == cur)
				scenes->setCurrentRow((int)i);
		}
		obs_source_release(cur);
		release_all(list);
		refreshing = false;
		RefreshItems();
		RefreshStatus();
	}

	void RefreshItems()
	{
		refreshing = true;
		items->clear();
		obs_source_t *s = current_vertical_scene();
		obs_scene_t *scene = s ? obs_scene_from_source(s) : nullptr;
		if (scene) {
			std::vector<obs_sceneitem_t *> v;
			obs_scene_enum_items(
				scene,
				[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
					static_cast<std::vector<obs_sceneitem_t *> *>(p)->push_back(it);
					return true;
				},
				&v);
			/* top item first, like the main Sources list */
			for (auto it = v.rbegin(); it != v.rend(); ++it) {
				auto *li = new QListWidgetItem(
					QString::fromUtf8(obs_source_get_name(obs_sceneitem_get_source(*it))));
				li->setData(Qt::UserRole, (qlonglong)obs_sceneitem_get_id(*it));
				li->setFlags(li->flags() | Qt::ItemIsUserCheckable);
				li->setCheckState(obs_sceneitem_visible(*it) ? Qt::Checked : Qt::Unchecked);
				items->addItem(li);
			}
		}
		obs_source_release(s);
		refreshing = false;
	}

	void RefreshStatus()
	{
		obs_canvas_t *c = canvas_ref();
		obs_video_info ovi = {};
		const bool has = c && obs_canvas_get_video_info(c, &ovi);
		obs_canvas_release(c);
		info->setText(has ? QString("%1 x %2").arg(ovi.base_width).arg(ovi.base_height) : T("Vertical.NoCanvas"));
		const bool rec = output_active(g_out.record), str = output_active(g_out.stream);
		streamBtn->setText(str ? T("Vertical.StopStream") : T("Vertical.StartStream"));
		recordBtn->setText(rec ? T("Vertical.StopRecord") : T("Vertical.StartRecord"));
		vcamBtn->setText(output_active(g_out.vcam) ? T("Vertical.StopVcam") : T("Vertical.StartVcam"));
		QString st;
		if (rec)
			st += T("Vertical.Recording").arg(QString::fromUtf8(g_out.last_file.c_str()));
		if (str) {
			if (!st.isEmpty())
				st += "\n";
			st += T("Vertical.Streaming");
		}
		if (!g_out.last_error.empty()) {
			if (!st.isEmpty())
				st += "\n";
			st += QString::fromUtf8(g_out.last_error.c_str());
		}
		status->setText(st);
	}

	void DropDisplay() { preview->DestroyDisplay(); }

private:
	QLabel *info, *status;
	VerticalPreview *preview;
	QListWidget *scenes, *items;
	QMenu *fromMainMenu;
	QPushButton *streamBtn, *recordBtn, *vcamBtn;
	bool refreshing = false;

	template<typename F> void WithSelectedItem(F f)
	{
		QListWidgetItem *li = items->currentItem();
		if (!li)
			return;
		obs_source_t *s = current_vertical_scene();
		obs_scene_t *scene = s ? obs_scene_from_source(s) : nullptr;
		obs_sceneitem_t *it = scene ? obs_scene_find_sceneitem_by_id(scene, li->data(Qt::UserRole).toLongLong())
					    : nullptr;
		if (it)
			f(it);
		obs_source_release(s);
	}

	void AddSource(obs_source_t *src, Layout l)
	{
		obs_source_t *s = current_vertical_scene();
		obs_scene_t *scene = s ? obs_scene_from_source(s) : nullptr;
		if (scene && src) {
			obs_sceneitem_t *it = obs_scene_add(scene, src);
			if (it)
				apply_layout(it, l);
		}
		obs_source_release(s);
		RefreshItems();
	}

public:
	/* copy every item of a main scene (same sources, visibility, crop, transform scaled to the
	 * vertical width and centered vertically), so the layout can then be rearranged freely */
	void CloneItems(obs_source_t *mainScene)
	{
		obs_scene_t *from = mainScene ? obs_scene_from_source(mainScene) : nullptr;
		obs_source_t *s = current_vertical_scene();
		obs_scene_t *to = s ? obs_scene_from_source(s) : nullptr;
		obs_video_info mvi;
		if (from && to && obs_get_video_info(&mvi) && mvi.base_width && mvi.base_height) {
			const float k = (float)g_set.width / (float)mvi.base_width;
			const float dy = ((float)g_set.height - mvi.base_height * k) / 2.0f;
			std::vector<obs_sceneitem_t *> v;
			obs_scene_enum_items(
				from,
				[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
					obs_sceneitem_addref(it);
					static_cast<std::vector<obs_sceneitem_t *> *>(p)->push_back(it);
					return true;
				},
				&v);
			for (obs_sceneitem_t *src_it : v) {
				obs_sceneitem_t *it = obs_scene_add(to, obs_sceneitem_get_source(src_it));
				if (it) {
					obs_transform_info ti;
					obs_sceneitem_get_info2(src_it, &ti);
					ti.pos.x *= k;
					ti.pos.y = ti.pos.y * k + dy;
					ti.scale.x *= k;
					ti.scale.y *= k;
					ti.bounds.x *= k;
					ti.bounds.y *= k;
					obs_sceneitem_crop crop;
					obs_sceneitem_get_crop(src_it, &crop);
					obs_sceneitem_defer_update_begin(it);
					obs_sceneitem_set_info2(it, &ti);
					obs_sceneitem_set_crop(it, &crop);
					obs_sceneitem_set_visible(it, obs_sceneitem_visible(src_it));
					obs_sceneitem_defer_update_end(it);
				}
				obs_sceneitem_release(src_it);
			}
			blog(LOG_INFO, "[myobs-vertical] cloned %zu items from '%s'", v.size(),
			     obs_source_get_name(mainScene));
		}
		obs_source_release(s);
		RefreshItems();
	}

private:
	void FillFromMainMenu()
	{
		fromMainMenu->clear();
		obs_source_t *main = obs_frontend_get_current_scene();
		if (main) {
			OBSWeakSourceHolder w(main);
			fromMainMenu->addAction(T("Vertical.WholeScene").arg(QString::fromUtf8(obs_source_get_name(main))),
						this, [this, w]() {
							obs_source_t *src = w.get();
							AddSource(src, LAYOUT_FILL);
							obs_source_release(src);
						});
			fromMainMenu->addAction(T("Vertical.CloneItems").arg(QString::fromUtf8(obs_source_get_name(main))),
						this, [this, w]() {
							obs_source_t *src = w.get();
							CloneItems(src);
							obs_source_release(src);
						});
			fromMainMenu->addSeparator();
			std::vector<obs_source_t *> v;
			obs_scene_enum_items(
				obs_scene_from_source(main),
				[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
					static_cast<std::vector<obs_source_t *> *>(p)->push_back(obs_sceneitem_get_source(it));
					return true;
				},
				&v);
			for (auto it = v.rbegin(); it != v.rend(); ++it) {
				OBSWeakSourceHolder ws(*it);
				fromMainMenu->addAction(QString::fromUtf8(obs_source_get_name(*it)), this, [this, ws]() {
					obs_source_t *src = ws.get();
					AddSource(src, LAYOUT_FIT);
					obs_source_release(src);
				});
			}
			obs_source_release(main);
		}
		QMenu *other = fromMainMenu->addMenu(T("Vertical.OtherScenes"));
		char **names = obs_frontend_get_scene_names();
		for (char **n = names; n && *n; n++) {
			std::string name = *n;
			other->addAction(QString::fromUtf8(name.c_str()), this, [this, name]() {
				obs_source_t *src = obs_get_source_by_name(name.c_str());
				AddSource(src, LAYOUT_FILL);
				obs_source_release(src);
			});
		}
		bfree(names);
	}

	/* small helper so menu lambdas never keep a source alive */
	struct OBSWeakSourceHolder {
		std::shared_ptr<obs_weak_source_t> weak;
		explicit OBSWeakSourceHolder(obs_source_t *s)
			: weak(obs_source_get_weak_source(s), [](obs_weak_source_t *w) { obs_weak_source_release(w); })
		{
		}
		obs_source_t *get() const { return obs_weak_source_get_source(weak.get()); }
	};
};

static void notify_dock()
{
	if (g_dock)
		g_dock->RefreshStatus();
}

/* ---- canvas setup and frontend glue -------------------------------------- */

static void drop_canvas()
{
	force_stop_all();
	std::lock_guard<std::mutex> lock(g_canvas_mutex);
	obs_canvas_release(g_canvas);
	g_canvas = nullptr;
}

static void setup_canvas()
{
	obs_canvas_t *found = nullptr;
	obs_frontend_canvas_list list = {};
	obs_frontend_get_canvases(&list);
	for (size_t i = 0; i < list.canvases.num; i++) {
		obs_canvas_t *c = list.canvases.array[i];
		const char *n = obs_canvas_get_name(c);
		if (!found && n && strcmp(n, CANVAS_NAME) == 0 && !obs_canvas_removed(c))
			found = obs_canvas_get_ref(c);
	}
	obs_frontend_canvas_list_free(&list);

	obs_video_info ovi;
	canvas_video_info(&ovi);
	if (!found) {
		found = obs_frontend_add_canvas(CANVAS_NAME, &ovi, ACTIVATE | SCENE_REF);
		blog(LOG_INFO, "[myobs-vertical] created canvas %dx%d", g_set.width, g_set.height);
	} else {
		if (!obs_canvas_has_video(found))
			obs_canvas_reset_video(found, &ovi);
		blog(LOG_INFO, "[myobs-vertical] loaded canvas from the collection, %dx%d", g_set.width,
		     g_set.height);
	}
	if (!found) {
		blog(LOG_WARNING, "[myobs-vertical] could not create the canvas");
		return;
	}
	{
		std::lock_guard<std::mutex> lock(g_canvas_mutex);
		obs_canvas_release(g_canvas);
		g_canvas = found;
	}

	auto scenes = vertical_scenes();
	if (scenes.empty()) {
		obs_scene_t *s = obs_canvas_scene_create(found, obs_module_text("Vertical.DefaultScene"));
		if (s) {
			scenes.push_back(obs_source_get_ref(obs_scene_get_source(s)));
			obs_scene_release(s);
		}
	}
	obs_source_t *pick = nullptr;
	for (obs_source_t *s : scenes)
		if (!g_pending_scene.empty() && g_pending_scene == obs_source_get_name(s))
			pick = s;
	if (!pick && !scenes.empty())
		pick = scenes.front();
	obs_source_t *cur = obs_canvas_get_channel(found, 0);
	if (pick && cur != pick)
		obs_canvas_set_channel(found, 0, pick);
	obs_source_release(cur);
	blog(LOG_INFO, "[myobs-vertical] %zu vertical scene(s), showing '%s'", scenes.size(),
	     pick ? obs_source_get_name(pick) : "");
	release_all(scenes);
	if (g_dock)
		g_dock->Refresh();
}

static void save_cb(obs_data_t *save_data, bool saving, void *)
{
	if (saving) {
		obs_data_t *d = obs_data_create();
		obs_source_t *s = current_vertical_scene();
		obs_data_set_string(d, "scene", s ? obs_source_get_name(s) : "");
		obs_source_release(s);
		obs_data_set_obj(save_data, SAVE_KEY, d);
		obs_data_release(d);
	} else {
		obs_data_t *d = obs_data_get_obj(save_data, SAVE_KEY);
		g_pending_scene = d ? obs_data_get_string(d, "scene") : "";
		obs_data_release(d);
		setup_canvas();
	}
}

static void run_test(const std::string &dir)
{
	/* fill the vertical scene with the main scene if it is empty, then record 3 s */
	obs_source_t *v = current_vertical_scene();
	obs_scene_t *vs = v ? obs_scene_from_source(v) : nullptr;
	bool empty = true;
	if (vs)
		obs_scene_enum_items(
			vs, [](obs_scene_t *, obs_sceneitem_t *, void *p) { return *static_cast<bool *>(p) = false; },
			&empty);
	obs_source_t *main = obs_frontend_get_current_scene();
	if (vs && empty && main && g_dock)
		g_dock->CloneItems(main);
	obs_source_release(main);
	obs_source_release(v);
	if (g_dock) {
		g_dock->Refresh();
		auto *mw = static_cast<QMainWindow *>(obs_frontend_get_main_window());
		auto *dw = qobject_cast<QDockWidget *>(g_dock->parentWidget());
		if (mw && dw) {
			dw->setFloating(false);
			mw->addDockWidget(Qt::RightDockWidgetArea, dw);
			dw->setVisible(true);
			dw->raise();
		}
	}
	g_set.rec_dir = dir;
	if (!start_record())
		blog(LOG_WARNING, "[myobs-vertical] test: recording did not start: %s", g_out.last_error.c_str());
	QTimer::singleShot(3000, []() {
		stop_output(g_out.record);
		blog(LOG_INFO, "[myobs-vertical] test: recorded %s", g_out.last_file.c_str());
		obs_frontend_save(); /* so a second run can check that the vertical scenes persist */
	});
}

static void frontend_event(enum obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING: {
		obs_canvas_t *c = canvas_ref();
		if (!c)
			setup_canvas();
		obs_canvas_release(c);
		const char *test = getenv("MYOBS_VERTICAL_TEST");
		if (test && *test) {
			std::string dir = test;
			QTimer::singleShot(2000, [dir]() { run_test(dir); });
		}
		break;
	}
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		drop_canvas();
		if (g_dock)
			g_dock->Refresh();
		break;
	case OBS_FRONTEND_EVENT_CANVAS_REMOVED: {
		obs_canvas_t *c = canvas_ref();
		if (c && obs_canvas_removed(c))
			drop_canvas();
		obs_canvas_release(c);
		break;
	}
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
		if (g_set.with_main_stream)
			start_stream();
		notify_dock();
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
		if (g_set.with_main_stream)
			stop_output(g_out.stream);
		break;
	case OBS_FRONTEND_EVENT_RECORDING_STARTED:
		if (g_set.with_main_record)
			start_record();
		notify_dock();
		break;
	case OBS_FRONTEND_EVENT_RECORDING_STOPPING:
		if (g_set.with_main_record)
			stop_output(g_out.record);
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		if (g_dock)
			g_dock->DropDisplay();
		drop_canvas();
		break;
	default:
		break;
	}
}

bool obs_module_load(void)
{
	load_settings();
	auto *dock = new VerticalDock();
	g_dock = dock;
	if (!obs_frontend_add_dock_by_id("myobs_vertical", obs_module_text("Vertical.Title"), dock))
		blog(LOG_WARNING, "[myobs-vertical] could not add dock");
	obs_frontend_add_event_callback(frontend_event, nullptr);
	obs_frontend_add_save_callback(save_cb, nullptr);
	blog(LOG_INFO, "[myobs-vertical] loaded (%dx%d)", g_set.width, g_set.height);
	return true;
}

void obs_module_unload(void)
{
	obs_frontend_remove_save_callback(save_cb, nullptr);
	obs_frontend_remove_event_callback(frontend_event, nullptr);
	drop_canvas();
}
