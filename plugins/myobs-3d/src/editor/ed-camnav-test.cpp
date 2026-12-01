/* MYOBS_3D_CAMNAV_TEST=<dir>: Lock Camera to View test. Opens the Studio, builds a small scene with an
 * active camera, enters camera view and drives the camera with the same input paths the user does
 * (MMB orbit, Shift+MMB pan, wheel dolly, RMB+W fly, Shift+F modal fly + Esc cancel), logging the
 * camera transform and undo position after each gesture. Saves the 3D output and the program output
 * before / after, then undoes every gesture and checks the transform is restored. */
#include "ed-editor.hpp"

#include <QApplication>
#include <QImage>
#include <QPointer>
#include <QTimer>
#include <obs-module.h>
#include <util/platform.h>
#include <cmath>

namespace ed {

static void camSaveImage(obs_source_t *src, const std::string &path)
{
	uint32_t w = src ? obs_source_get_width(src) : 0, h = src ? obs_source_get_height(src) : 0;
	if (!src) {
		struct obs_video_info ovi;
		if (obs_get_video_info(&ovi)) {
			w = ovi.base_width;
			h = ovi.base_height;
		}
	}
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
		if (src)
			obs_source_video_render(src);
		else
			obs_render_main_texture();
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
		blog(LOG_INFO, "[myobs-3d] camnav test: saved %s (%ux%u)", path.c_str(), w, h);
	}
}

struct CamState {
	V3 pos, eul, scl;
	float fov;
};

static CamState camState(Editor *ed)
{
	CamState c = {};
	m3d_id cam = ed->doc.activeCamera();
	Xf x;
	if (cam && ed->doc.local(cam, x)) {
		c.pos = x.pos;
		c.scl = x.scl;
		c.eul = eulerFromQuat(x.rot);
	}
	m3d_scene *s = ed->doc.scene();
	Lock l(s);
	m3d_node *n = m3d_scene_get_node(s, cam);
	c.fov = n && n->kind == M3D_NODE_CAMERA ? n->camera.fov : 0;
	return c;
}

static void logCam(Editor *ed, const char *what)
{
	CamState c = camState(ed);
	blog(LOG_INFO,
	     "[myobs-3d] camnav test: %-26s cam pos %7.3f %7.3f %7.3f rot %7.2f %7.2f %7.2f fov %.1f scale %.2f (undo %d/%d)",
	     what, c.pos.x, c.pos.y, c.pos.z, c.eul.x, c.eul.y, c.eul.z, c.fov, c.scl.x, ed->undo.pos(), ed->undo.size());
}

static bool sameCam(const CamState &a, const CamState &b)
{
	return len(a.pos - b.pos) < 1e-3f && len(a.eul - b.eul) < 0.05f && std::fabs(a.fov - b.fov) < 1e-4f;
}

static void runCamNavTest(const std::string &dir)
{
	os_mkdirs(dir.c_str());
	StudioWindow *w = OpenStudio(nullptr);
	if (!w) {
		blog(LOG_WARNING, "[myobs-3d] camnav test: could not open the Studio");
		return;
	}
	w->resize(1500, 900);
	QPointer<StudioWindow> pw(w);
	Editor *ed = w->editor();
	Viewport *vp = w->viewport();
	auto steps = std::make_shared<std::vector<std::function<void()>>>();
	auto start = std::make_shared<CamState>();
	auto undo0 = std::make_shared<int>(0);
	auto prevUndo = std::make_shared<int>(0);
	auto gesture = [ed, prevUndo](const char *what) {
		logCam(ed, what);
		blog(LOG_INFO, "[myobs-3d] camnav test: %s added %d undo step(s)", what, ed->undo.pos() - *prevUndo);
		*prevUndo = ed->undo.pos();
	};

	steps->push_back([=]() {
		ed->cursor = V3(0, 0, 0);
		m3d_id ground = ed->addPrimitive(M3D_PRIM_PLANE);
		Xf x;
		ed->doc.local(ground, x);
		x.scl = V3(12, 1, 12);
		ed->doc.setLocal(ground, x);
		ed->cursor = V3(0, 0.5f, 0);
		ed->addPrimitive(M3D_PRIM_CUBE);
		ed->cursor = V3(-2.2f, 0.5f, 0.3f);
		ed->addPrimitive(M3D_PRIM_SPHERE);
		ed->cursor = V3(2.2f, 0.5f, -0.5f);
		ed->addPrimitive(M3D_PRIM_CYLINDER);
		ed->cursor = V3(-1.2f, 0.5f, -2.2f);
		ed->addPrimitive(M3D_PRIM_CONE);
		ed->cursor = V3();
		ed->addLight(M3D_LIGHT_DIRECTIONAL);
		vp->nav.yaw = 25;
		vp->nav.pitch = 22;
		vp->frameAll();
		m3d_id cam = ed->addCamera();
		ed->setActiveCamera(cam);
		ed->clearSelection();
		ed->commit("Camnav test scene");
		/* enter camera view (Numpad 0), lock on */
		vp->setLockCameraToView(true);
		vp->simKey(Qt::Key_0, Qt::KeypadModifier);
		blog(LOG_INFO, "[myobs-3d] camnav test: camera view %d locked %d", (int)vp->cameraView,
		     (int)vp->cameraLocked());
		*start = camState(ed);
		*undo0 = *prevUndo = ed->undo.pos();
		logCam(ed, "before");
	});
	steps->push_back([=]() {
		camSaveImage(ed->doc.source(), dir + "/output-before.png");
		camSaveImage(nullptr, dir + "/program-before.png");
		vp->saveImage((dir + "/viewport-before.png").c_str(), 0, 0);
	});
	steps->push_back([=]() {
		float cx = vp->width() * 0.5f, cy = vp->height() * 0.5f;
		/* MMB orbit, many moves = one gesture */
		vp->simButton(Qt::MiddleButton, true, cx, cy);
		for (int i = 1; i <= 10; i++)
			vp->simMove(cx + 14.0f * i, cy + 2.0f * i);
		blog(LOG_INFO, "[myobs-3d] camnav test: still in camera view during orbit %d (undo %d)", (int)vp->cameraView,
		     ed->undo.pos());
		vp->simButton(Qt::MiddleButton, false, cx + 140, cy + 20);
		gesture("after orbit");
		/* Shift+MMB pan */
		vp->simButton(Qt::MiddleButton, true, cx, cy, Qt::ShiftModifier);
		for (int i = 1; i <= 6; i++)
			vp->simMove(cx - 10.0f * i, cy + 5.0f * i);
		vp->simButton(Qt::MiddleButton, false, cx - 60, cy + 30);
		gesture("after pan");
		/* wheel dolly: a burst of ticks coalesces into one step */
		for (int i = 0; i < 3; i++)
			vp->simWheel(cx, cy, 120);
		gesture("after wheel dolly");
		/* Ctrl+MMB dolly drag */
		vp->simButton(Qt::MiddleButton, true, cx, cy, Qt::ControlModifier);
		vp->simMove(cx, cy - 40);
		vp->simButton(Qt::MiddleButton, false, cx, cy - 40);
		gesture("after ctrl-mmb dolly");
		/* RMB fly + W: forward with damping over the next step */
		vp->simButton(Qt::RightButton, true, cx, cy);
		vp->simMove(cx + 8, cy);
		vp->simKey(Qt::Key_W);
		blog(LOG_INFO, "[myobs-3d] camnav test: flying %d", (int)vp->flying());
	});
	steps->push_back([=]() {
		/* ~700 ms of flying happened on the fly timer */
		vp->simButton(Qt::RightButton, false, vp->width() * 0.5f + 8, vp->height() * 0.5f);
		gesture("after rmb fly + W");
		/* Shift+F modal fly: look around, then Esc cancels (no undo step, transform restored) */
		CamState pre = camState(ed);
		vp->simKey(Qt::Key_F, Qt::ShiftModifier);
		vp->simMove(vp->width() * 0.5f + 80, vp->height() * 0.5f);
		CamState mid = camState(ed);
		vp->simKey(Qt::Key_Escape);
		blog(LOG_INFO, "[myobs-3d] camnav test: shift+f look moved %d, esc restored %d, flying %d",
		     (int)!sameCam(pre, mid), (int)sameCam(pre, camState(ed)), (int)vp->flying());
		gesture("after shift+f esc");
		vp->rebuild();
	});
	steps->push_back([=]() {
		camSaveImage(ed->doc.source(), dir + "/output-after.png");
		camSaveImage(nullptr, dir + "/program-after.png");
		vp->saveImage((dir + "/viewport-after.png").c_str(), 0, 0);
		blog(LOG_INFO, "[myobs-3d] camnav test: fov unchanged %d", (int)(std::fabs(camState(ed).fov - start->fov) < 1e-4f));
		/* undo every gesture */
		int n = 0;
		while (ed->undo.pos() > *undo0 && n < 20) {
			ed->doUndo();
			n++;
		}
		logCam(ed, "after undo");
		blog(LOG_INFO, "[myobs-3d] camnav test: undid %d step(s), transform restored %d", n,
		     (int)sameCam(*start, camState(ed)));
		vp->rebuild();
	});
	steps->push_back([=]() {
		camSaveImage(ed->doc.source(), dir + "/output-undone.png");
		/* align: leave camera view, orbit the editor view, Ctrl+Alt+Numpad0 snaps the camera to it */
		vp->simKey(Qt::Key_0, Qt::KeypadModifier);
		float cx = vp->width() * 0.5f, cy = vp->height() * 0.5f;
		vp->simButton(Qt::MiddleButton, true, cx, cy);
		vp->simMove(cx - 200, cy);
		vp->simButton(Qt::MiddleButton, false, cx - 200, cy);
		struct m3d_transform t;
		m3d_nav_to_transform(&vp->nav, &t);
		vp->simKey(Qt::Key_0, Qt::KeypadModifier | Qt::ControlModifier | Qt::AltModifier);
		CamState c = camState(ed);
		blog(LOG_INFO, "[myobs-3d] camnav test: align camera to view: camera view %d, pos matches %d", (int)vp->cameraView,
		     (int)(len(c.pos - toV3(t.pos)) < 1e-3f));
		logCam(ed, "after align");
		/* unlocked: navigating leaves the camera view and the camera stays */
		vp->setLockCameraToView(false);
		CamState pre = camState(ed);
		vp->simWheel(cx, cy, 120);
		blog(LOG_INFO, "[myobs-3d] camnav test: unlocked wheel left camera view %d, camera unchanged %d",
		     (int)!vp->cameraView, (int)sameCam(pre, camState(ed)));
		vp->setLockCameraToView(true);
		blog(LOG_INFO, "[myobs-3d] camnav test: done");
	});

	auto idx = std::make_shared<size_t>(0);
	auto *timer = new QTimer(qApp);
	QObject::connect(timer, &QTimer::timeout, timer, [timer, steps, idx, pw]() {
		if (!pw || *idx >= steps->size()) {
			timer->stop();
			timer->deleteLater();
			return;
		}
		(*steps)[(*idx)++]();
	});
	timer->start(700);
}

void CamNavTestHook()
{
	const char *dir = getenv("MYOBS_3D_CAMNAV_TEST");
	if (dir && *dir) {
		std::string d = dir;
		QTimer::singleShot(2500, [d]() { runCamNavTest(d); });
	}
}

} // namespace ed
