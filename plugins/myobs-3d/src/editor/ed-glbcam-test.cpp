/* MYOBS_3D_GLBCAM_TEST=<dir> + MYOBS_3D_GLBCAM_FILE=<.glb>: glTF camera import test. Opens the Studio,
 * imports the file through Editor::importModel (re-centering + cameras as children), waits for the
 * cameras, logs name / FOV / clip / world transform of each and saves the 3D output through each one
 * (dir/cam-<name>.png), then logs which camera ended up active. */
#include "ed-editor.hpp"

#include <QApplication>
#include <QImage>
#include <QPointer>
#include <QTimer>
#include <obs-module.h>
#include <util/platform.h>
#include <cmath>
#include <memory>
#include <vector>

namespace ed {

static void glbSaveImage(obs_source_t *src, const std::string &path)
{
	uint32_t w = obs_source_get_width(src), h = obs_source_get_height(src);
	if (!w || !h)
		return;
	QImage img((int)w, (int)h, QImage::Format_ARGB32);
	bool ok = false;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	gs_stagesurf_t *st = gs_stagesurface_create(w, h, GS_BGRA);
	if (gs_texrender_begin(tr, w, h)) {
		struct vec4 bg;
		vec4_zero(&bg);
		gs_clear(GS_CLEAR_COLOR, &bg, 1.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		obs_source_video_render(src);
		gs_texrender_end(tr);
		gs_stage_texture(st, gs_texrender_get_texture(tr));
		uint8_t *data;
		uint32_t ls;
		if (gs_stagesurface_map(st, &data, &ls)) {
			for (uint32_t y = 0; y < h; y++)
				memcpy(img.scanLine((int)y), data + (size_t)y * ls, (size_t)w * 4);
			gs_stagesurface_unmap(st);
			ok = true;
		}
	}
	gs_stagesurface_destroy(st);
	gs_texrender_destroy(tr);
	obs_leave_graphics();
	if (ok) {
		img.convertToFormat(QImage::Format_RGB32).save(QString::fromStdString(path));
		blog(LOG_INFO, "[myobs-3d] glbcam test: saved %s (%ux%u)", path.c_str(), w, h);
	}
}

static std::vector<m3d_id> glbCameras(Editor *ed, m3d_id model)
{
	std::vector<m3d_id> out;
	m3d_scene *s = ed->doc.scene();
	Lock l(s);
	m3d_node *m = m3d_scene_get_node(s, model);
	if (!m)
		return out;
	for (size_t i = 0; i < m->children.num; i++) {
		m3d_node *c = m3d_scene_get_node(s, m->children.array[i]);
		if (c && c->kind == M3D_NODE_CAMERA)
			out.push_back(c->id);
	}
	return out;
}

static void runGlbCamTest(const std::string &dir, const std::string &file)
{
	os_mkdirs(dir.c_str());
	StudioWindow *w = OpenStudio(nullptr);
	if (!w) {
		blog(LOG_WARNING, "[myobs-3d] glbcam test: could not open the Studio");
		return;
	}
	w->resize(1500, 900);
	QPointer<StudioWindow> pw(w);
	Editor *ed = w->editor();
	m3d_id before = ed->doc.activeCamera();
	blog(LOG_INFO, "[myobs-3d] glbcam test: active camera before import %u", (unsigned)before);
	m3d_id model = ed->importModel(file.c_str());
	blog(LOG_INFO, "[myobs-3d] glbcam test: imported model node %u from %s", (unsigned)model, file.c_str());
	auto tries = std::make_shared<int>(0);
	auto cams = std::make_shared<std::vector<m3d_id>>();
	auto idx = std::make_shared<size_t>(0);
	auto *timer = new QTimer(qApp);
	QObject::connect(timer, &QTimer::timeout, timer, [=]() {
		if (!pw) {
			timer->stop();
			timer->deleteLater();
			return;
		}
		if (cams->empty()) {
			*cams = glbCameras(ed, model);
			if (cams->empty()) {
				if (++*tries > 40) {
					blog(LOG_WARNING, "[myobs-3d] glbcam test: no cameras imported");
					timer->stop();
					timer->deleteLater();
				}
				return;
			}
			Xf mx;
			ed->doc.local(model, mx);
			blog(LOG_INFO, "[myobs-3d] glbcam test: %zu camera(s); model re-centered to %.3f %.3f %.3f; active %u", cams->size(),
			     mx.pos.x, mx.pos.y, mx.pos.z, (unsigned)ed->doc.activeCamera());
			m3d_scene *s = ed->doc.scene();
			Lock l(s);
			m3d_scene_update_world(s);
			for (m3d_id id : *cams) {
				m3d_node *n = m3d_scene_get_node(s, id);
				const float *mw = &n->world.x.x;
				/* forward = -Z column of the world matrix */
				blog(LOG_INFO,
				     "[myobs-3d] glbcam test: camera '%s' active %d proj %d fov %.3f ortho %.3f near %.3f far %.1f "
				     "world pos %.3f %.3f %.3f fwd %.3f %.3f %.3f up %.3f %.3f %.3f",
				     n->name, (int)(s->active_camera == id), n->camera.projection, n->camera.fov, n->camera.ortho_size,
				     n->camera.znear, n->camera.zfar, mw[12], mw[13], mw[14], -mw[8], -mw[9], -mw[10], mw[4], mw[5],
				     mw[6]);
			}
			return;
		}
		if (*idx > cams->size()) {
			blog(LOG_INFO, "[myobs-3d] glbcam test: done");
			timer->stop();
			timer->deleteLater();
			return;
		}
		/* shot of the previously activated camera (one frame later), then activate the next */
		if (*idx > 0) {
			m3d_scene *s = ed->doc.scene();
			std::string name;
			{
				Lock l(s);
				m3d_node *n = m3d_scene_get_node(s, (*cams)[*idx - 1]);
				name = n ? n->name : "cam";
			}
			glbSaveImage(ed->doc.source(), dir + "/cam-" + name + ".png");
		}
		if (*idx < cams->size())
			ed->setActiveCamera((*cams)[*idx]);
		(*idx)++;
	});
	timer->start(500);
}

void GlbCamTestHook()
{
	const char *dir = getenv("MYOBS_3D_GLBCAM_TEST");
	const char *file = getenv("MYOBS_3D_GLBCAM_FILE");
	if (dir && *dir && file && *file) {
		std::string d = dir, f = file;
		QTimer::singleShot(2500, [d, f]() { runGlbCamTest(d, f); });
	}
}

} // namespace ed
