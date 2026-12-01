/* MYOBS_3D_RAM_TEST=<dir> + MYOBS_3D_RAM_FILE=<model>: memory test. Opens the Studio, imports the model and checks:
 *   - undo snapshots are stored compressed, undo / redo give back the exact scene text
 *   - the undo stack stays within Undo::kMaxSteps and Undo::kMaxBytes (250 commits)
 *   - a deleted model stays cached while undo can bring it back quickly, is freed once unused for the idle
 *     time, and loads again on undo
 * Writes dir/ram-results.txt (PASS / FAIL per check, summary on the last line). */
#include "ed-editor.hpp"

#include <QPointer>
#include <QTimer>
#include <obs-module.h>
#include <util/platform.h>
#include <cstdarg>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

extern "C" {
#include "asset/asset.h"
#include "render/renderer.h"
}

namespace ed {

namespace {
struct RamResults {
	std::vector<std::string> lines;
	int pass = 0, fail = 0;
	void check(bool ok, const char *name, const char *fmt = "", ...)
	{
		char detail[512] = "";
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(detail, sizeof(detail), fmt, ap);
		va_end(ap);
		(ok ? pass : fail)++;
		std::string l = std::string(ok ? "PASS " : "FAIL ") + name + (detail[0] ? std::string(": ") + detail : "");
		blog(ok ? LOG_INFO : LOG_WARNING, "[myobs-3d] ram test: %s", l.c_str());
		lines.push_back(l);
	}
};

bool nodeHasAsset(Editor *ed, m3d_id id)
{
	m3d_scene *s = ed->doc.scene();
	Lock l(s);
	m3d_node *n = m3d_scene_get_node(s, id);
	return n && m3d_node_asset(n, false) != nullptr;
}
} // namespace

static void runRamTest(const std::string &dir, const std::string &file)
{
	os_mkdirs(dir.c_str());
	StudioWindow *w = OpenStudio(nullptr);
	if (!w) {
		blog(LOG_WARNING, "[myobs-3d] ram test: could not open the Studio");
		return;
	}
	w->resize(1500, 900);
	QPointer<StudioWindow> pw(w);
	auto R = std::make_shared<RamResults>();
	auto model = std::make_shared<m3d_id>(0);
	auto cached = std::make_shared<size_t>(0);
	auto steps = std::make_shared<std::vector<std::function<void()>>>();

	steps->push_back([=]() {
		Editor *ed = pw->editor();
		*model = ed->importModel(file.c_str());
		R->check(*model != 0, "model imported", "%s id %u", file.c_str(), (unsigned)*model);
	});
	steps->push_back([]() {}); /* async load + centering */
	steps->push_back([=]() {
		Editor *ed = pw->editor();
		*cached = m3d_asset_cache_models();
		R->check(nodeHasAsset(ed, *model) && *cached >= 1, "model loaded", "cached models %zu", *cached);

		/* compressed snapshots, exact round trip */
		std::string s0 = ed->doc.serialize();
		Xf x;
		ed->doc.local(*model, x);
		x.pos.x += 1.0f;
		ed->doc.setLocal(*model, x);
		ed->commit("ram test move");
		std::string s1 = ed->doc.serialize();
		size_t text = 0;
		for (int i = 0; i < ed->undo.size(); i++)
			text += s0.size();
		R->check(ed->undo.bytes() < text, "undo is compressed", "%zu compressed bytes for %d steps of ~%zu text bytes",
			 ed->undo.bytes(), ed->undo.size(), s0.size());
		ed->doUndo();
		bool u = ed->doc.serialize() == s0;
		ed->doRedo();
		bool r = ed->doc.serialize() == s1;
		R->check(u && r, "undo / redo give the exact scene back", "undo %d redo %d", u, r);

		/* bounded stack */
		for (int i = 0; i < 250; i++) {
			x.pos.z += 0.01f;
			ed->doc.setLocal(*model, x);
			ed->commit("ram test step " + std::to_string(i));
		}
		R->check(ed->undo.size() <= (int)Undo::kMaxSteps && ed->undo.pos() == ed->undo.size() - 1 &&
				 ed->undo.bytes() <= Undo::kMaxBytes,
			 "undo stack bounded", "%d steps (max %zu), pos %d, %zu bytes (max %zu)", ed->undo.size(),
			 Undo::kMaxSteps, ed->undo.pos(), ed->undo.bytes(), Undo::kMaxBytes);
		std::string top = ed->doc.serialize();
		for (int i = 0; i < 5; i++)
			ed->doUndo();
		for (int i = 0; i < 5; i++)
			ed->doRedo();
		R->check(ed->doc.serialize() == top, "undo x5 / redo x5 round trip");

		/* byte cap with big snapshots (baked geometry): incompressible 4 MB states */
		{
			Undo u;
			std::string big(4u << 20, '\0');
			uint32_t seed = 0x12345678u;
			auto fill = [&]() {
				for (auto &c : big) {
					seed ^= seed << 13;
					seed ^= seed >> 17;
					seed ^= seed << 5;
					c = (char)(seed >> 24);
				}
			};
			fill();
			u.reset(big);
			std::string last;
			for (int i = 0; i < 20; i++) {
				fill();
				u.push(big, "big");
				if (i == 18)
					last = big;
			}
			const std::string *prev = u.undo();
			R->check(u.bytes() <= Undo::kMaxBytes && u.size() >= 2 && u.size() < 21 && prev && *prev == last,
				 "undo byte cap", "%d steps, %zu bytes (max %zu), undo exact %d", u.size(), u.bytes(),
				 Undo::kMaxBytes, prev && *prev == last);
		}

		/* delete the model: it stays cached during the idle time */
		ed->doc.remove(*model);
		ed->commit("ram test delete");
	});
	steps->push_back([=]() {
		/* the renderers dropped the node runtime by now */
		uint64_t now = os_gettime_ns();
		m3d_asset_cache_trim_now(now);
		m3d_asset_cache_trim_now(now + 5000000000ULL);
		size_t keep = m3d_asset_cache_models();
		R->check(keep == *cached, "deleted model kept while recently used", "cached %zu (was %zu)", keep, *cached);
		m3d_asset_cache_trim_now(now + 31000000000ULL);
		size_t after = m3d_asset_cache_models();
		R->check(after + 1 == *cached, "unused model freed after the idle time", "cached %zu (was %zu)", after,
			 *cached);
		pw->editor()->doUndo();
	});
	steps->push_back([=]() {
		/* the viewport / source renderers load it again in the background */
		size_t now = m3d_asset_cache_models();
		bool back = nodeHasAsset(pw->editor(), *model);
		R->check(back && now == *cached, "undo reloads the freed model", "node asset %d, cached %zu", back, now);
	});

	auto idx = std::make_shared<size_t>(0);
	QTimer *timer = new QTimer();
	QObject::connect(timer, &QTimer::timeout, [=]() {
		if (!pw) {
			timer->stop();
			timer->deleteLater();
			return;
		}
		if (*idx < steps->size()) {
			(*steps)[(*idx)++]();
			return;
		}
		std::string path = dir + "/ram-results.txt";
		FILE *f = os_fopen(path.c_str(), "w");
		if (f) {
			for (auto &l : R->lines)
				fprintf(f, "%s\n", l.c_str());
			fprintf(f, "%d passed, %d failed\n", R->pass, R->fail);
			fclose(f);
		}
		blog(LOG_INFO, "[myobs-3d] ram test: done, %d passed, %d failed (%s)", R->pass, R->fail, path.c_str());
		timer->stop();
		timer->deleteLater();
	});
	timer->start(1500);
}

void RamTestHook()
{
	const char *dir = getenv("MYOBS_3D_RAM_TEST");
	const char *file = getenv("MYOBS_3D_RAM_FILE");
	if (dir && *dir && file && *file) {
		std::string d = dir, f = file;
		QTimer::singleShot(2500, [d, f]() { runRamTest(d, f); });
	}
}

} // namespace ed
