/* MYOBS_3D_FX_TEST=<dir>: effects test. Opens the Studio, builds a small scene (ground, cubes, a light,
 * an active camera), then for each group of effect presets adds them through Editor::addEffect, waits a
 * few frames (the effects animate) and saves the 3D output (dir/fx-<group>.png). Also checks that a
 * mesh converts to fog and back, that picking prefers the solid cube inside a fog box, and that a
 * save / load round trip keeps the effect settings. */
#include "ed-editor.hpp"

#include <QApplication>
#include <QDockWidget>
#include <QMenu>
#include <QMenuBar>
#include <QImage>
#include <QPointer>
#include <QTimer>
#include <obs-module.h>
#include <util/platform.h>
#include <memory>
#include <vector>

namespace ed {

static void fxSaveImage(obs_source_t *src, const std::string &path)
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
		blog(LOG_INFO, "[myobs-3d] fx test: saved %s (%ux%u)", path.c_str(), w, h);
	}
}

static void logFx(Editor *ed, m3d_id id, const char *what)
{
	m3d_scene *s = ed->doc.scene();
	Lock l(s);
	m3d_node *n = m3d_scene_get_node(s, id);
	if (!n)
		return;
	const struct m3d_fxdata &f = n->mesh.fx;
	blog(LOG_INFO,
	     "[myobs-3d] fx test: %s '%s' type %d preset %d density %.2f intensity %.2f speed %.2f count %d life %.2f size %.3f",
	     what, n->name, f.type, f.preset, f.density, f.intensity, f.speed, f.count, f.lifetime, f.size);
}

static void runFxTest(const std::string &dir)
{
	os_mkdirs(dir.c_str());
	StudioWindow *w = OpenStudio(nullptr);
	if (!w) {
		blog(LOG_WARNING, "[myobs-3d] fx test: could not open the Studio");
		return;
	}
	w->resize(1500, 900);
	QPointer<StudioWindow> pw(w);
	Editor *ed = w->editor();
	Viewport *vp = w->viewport();

	/* View > Windows: Close All hides every dock, Show All brings them back */
	{
		QMenu *wins = nullptr;
		for (QMenu *m : w->menuBar()->findChildren<QMenu *>())
			if (m->title() == "&Windows")
				wins = m;
		auto run = [&](const char *text) {
			QMetaObject::invokeMethod(wins, "aboutToShow");
			for (QAction *a : wins->actions())
				if (a->text() == text)
					a->trigger();
		};
		QList<QDockWidget *> docks = w->findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly);
		int shown = 0, hidden = 0;
		if (wins) {
			run("Close All Windows");
			for (QDockWidget *d : docks)
				hidden += d->isHidden();
			run("Show All Windows");
			for (QDockWidget *d : docks)
				shown += !d->isHidden();
		}
		blog(LOG_INFO, "[myobs-3d] fx test: windows menu %s, %d docks, closed %d, reopened %d -> %s",
		     wins ? "found" : "MISSING", (int)docks.size(), hidden, shown,
		     wins && docks.size() >= 4 && hidden == (int)docks.size() && shown == (int)docks.size() ? "OK" : "FAIL");
	}

	/* base scene */
	ed->cursor = V3(0, 0, 0);
	m3d_id ground = ed->addPrimitive(M3D_PRIM_PLANE);
	Xf x;
	ed->doc.local(ground, x);
	x.scl = V3(14, 1, 14);
	ed->doc.setLocal(ground, x);
	ed->cursor = V3(-2.5f, 0.5f, 0);
	m3d_id cube = ed->addPrimitive(M3D_PRIM_CUBE);
	ed->cursor = V3(2.5f, 0.5f, -1);
	ed->addPrimitive(M3D_PRIM_SPHERE);
	ed->cursor = V3();
	ed->addLight(M3D_LIGHT_DIRECTIONAL);
	vec3_set(&vp->nav.target, 0, 1.2f, 0);
	vp->nav.distance = 11;
	vp->nav.yaw = 20;
	vp->nav.pitch = 18;
	m3d_id cam = ed->addCamera();
	ed->setActiveCamera(cam);
	ed->commit("fx test scene");

	struct Group {
		const char *name;
		std::vector<std::pair<const char *, V3>> items;
	};
	auto groups = std::make_shared<std::vector<Group>>(std::vector<Group>{
		{"none", {}},
		{"fog", {{"fog", V3(0, 0, 0)}}},
		{"mist", {{"mist", V3(0, 0, 0)}}},
		{"smoke-fire", {{"fire", V3(-1.2f, 0, 1.5f)}, {"smoke", V3(1.2f, 0, 1.5f)}, {"torch", V3(0, 0, 3)}}},
		{"steam", {{"steam", V3(0, 0, 1.5f)}}},
		{"sparks-embers", {{"sparks", V3(-1.2f, 0, 1.5f)}, {"embers", V3(1.2f, 0, 1.5f)}}},
		{"snow", {{"snow", V3(0, 0, 0)}}},
		{"rain", {{"rain", V3(0, 0, 0)}}},
		{"dust-fireflies", {{"dust", V3(0, 0, 0)}, {"fireflies", V3(0, 0, 0)}}},
		{"confetti-bubbles", {{"confetti", V3(0, 0, 0)}, {"bubbles", V3(0, 0, 2)}}},
		/* video layers with alpha inside fog: the fog behind them must not be drawn over them (left unlit,
		 * right lit by the scene lights) */
		{"fog-layer", {{"fog", V3(0, 0, -4.5f)}}},
	});
	auto idx = std::make_shared<size_t>(0);
	auto phase = std::make_shared<int>(0);
	auto added = std::make_shared<std::vector<m3d_id>>();
	auto *timer = new QTimer(qApp);
	QObject::connect(timer, &QTimer::timeout, timer, [=]() {
		if (!pw) {
			timer->stop();
			timer->deleteLater();
			return;
		}
		if (*idx < groups->size()) {
			const Group &g = (*groups)[*idx];
			if (*phase == 0) {
				for (m3d_id id : *added)
					ed->doc.remove(id);
				added->clear();
				for (auto &it : g.items) {
					ed->cursor = it.second;
					m3d_id id = ed->addEffect(it.first);
					added->push_back(id);
					logFx(ed, id, "added");
				}
				if (!strcmp(g.name, "fog-layer")) {
					for (int k = 0; k < 2; k++) {
						const char *nm = k ? "fx test layer lit" : "fx test layer";
						obs_data_t *cs = obs_data_create();
						obs_data_set_int(cs, "color", k ? 0xFFFFFFFF : 0xFF3060E0);
						obs_data_set_int(cs, "width", 640);
						obs_data_set_int(cs, "height", 480);
						obs_source_t *src = obs_source_create("color_source_v3", nm, cs, nullptr);
						obs_data_release(cs);
						if (!src)
							continue;
						static std::vector<obs_source_t *> keep;
						keep.push_back(src); /* layers look sources up by name */
						m3d_id lid = ed->doc.addLayer(nm, 0);
						Xf lx;
						ed->doc.local(lid, lx);
						lx.pos = V3(k ? 1.6f : -1.6f, 1.3f, 0.5f);
						ed->doc.setLocal(lid, lx);
						obs_data_t *d = obs_data_create();
						obs_data_set_bool(d, "alpha", true);
						obs_data_set_bool(d, "lit", k == 1);
						ed->doc.update(lid, d);
						obs_data_release(d);
						added->push_back(lid);
					}
					for (m3d_id id : *added) { /* a big fog box behind and around the layers */
						const NodeInfo *n = ed->find(id);
						if (!n || n->kind != M3D_NODE_MESH)
							continue;
						Xf fx;
						ed->doc.local(id, fx);
						fx.scl = V3(9, 3, 5); /* z -7..-2, well behind the layers */
						ed->doc.setLocal(id, fx);
					}
				}
				ed->cursor = V3();
				ed->commit("fx group");
				*phase = 1;
				return;
			}
			/* 1.5 s later: animated state */
			fxSaveImage(ed->doc.source(), dir + "/fx-" + g.name + ".png");
			if (!strcmp(g.name, "fog-layer")) {
				/* World > Lighting > Lights on OBS sources = all: the unlit layer is shaded too; round trip */
				obs_data_t *e = obs_data_create();
				obs_data_set_string(e, "sources_lit", "all");
				ed->doc.updateEnv(e);
				obs_data_release(e);
				std::string json = ed->doc.serialize();
				blog(LOG_INFO, "[myobs-3d] fx test: sources_lit all saved -> %s",
				     (json.find("\"sources_lit\":\"all\"") != std::string::npos || json.find("\"sources_lit\": \"all\"") != std::string::npos) ? "OK" : "FAIL");
				QTimer::singleShot(300, qApp, [ed, dir]() {
					fxSaveImage(ed->doc.source(), dir + "/fx-fog-layer-all-lit.png");
					obs_data_t *e2 = obs_data_create();
					obs_data_set_string(e2, "sources_lit", "layer");
					ed->doc.updateEnv(e2);
					obs_data_release(e2);
				});
			}
			*phase = 0;
			(*idx)++;
			return;
		}
		/* functional checks */
		for (m3d_id id : *added)
			ed->doc.remove(id);
		added->clear();
		ed->setSelection({cube}, cube);
		ed->setEffectSelected("fog");
		logFx(ed, cube, "converted");
		ed->setEffectSelected("none");
		logFx(ed, cube, "reverted");

		ed->cursor = V3(-2.5f, 0, 0);
		m3d_id fog = ed->addEffect("smoke");
		{
			Xf fx;
			ed->doc.local(fog, fx);
			fx.scl = V3(3, 2, 3); /* box around the cube */
			ed->doc.setLocal(fog, fx);
		}
		{
			obs_data_t *d = obs_data_create(), *f = obs_data_create();
			obs_data_set_double(f, "density", 3.25);
			obs_data_set_int(f, "seed", 77);
			obs_data_set_obj(d, "fx", f);
			ed->doc.update(fog, d);
			obs_data_release(f);
			obs_data_release(d);
		}
		std::string json = ed->doc.serialize();
		ed->doc.load(json);
		ed->refreshCache(true);
		logFx(ed, fog, "reloaded (expect smoke density 3.25)");
		{
			m3d_scene *s = ed->doc.scene();
			struct vec3 o, dvec;
			vec3_set(&o, -2.5f, 5.0f, 0.0f);
			vec3_set(&dvec, 0, -1, 0);
			struct m3d_pick_result r = {};
			bool hit = m3d_scene_pick_ray(s, &o, &dvec, 0, &r);
			blog(LOG_INFO, "[myobs-3d] fx test: pick through smoke hit %d id %u (cube %u, smoke %u) -> %s", hit,
			     (unsigned)r.id, (unsigned)cube, (unsigned)fog, r.id == cube ? "OK" : "FAIL");
			vec3_set(&o, -2.5f, 5.0f, 0.9f); /* next to the cube, through the smoke onto the floor: smoke */
			hit = m3d_scene_pick_ray(s, &o, &dvec, 0, &r);
			blog(LOG_INFO, "[myobs-3d] fx test: pick beside cube hit %d id %u -> %s", hit, (unsigned)r.id,
			     r.id == fog ? "OK" : "FAIL");
		}
		blog(LOG_INFO, "[myobs-3d] fx test: done");
		timer->stop();
		timer->deleteLater();
	});
	timer->start(1500);
}

void FxTestHook()
{
	const char *dir = getenv("MYOBS_3D_FX_TEST");
	if (dir && *dir) {
		std::string d = dir;
		QTimer::singleShot(2500, [d]() { runFxTest(d); });
	}
}

} // namespace ed
