/* myobs: categories for the filter "Add" menu, the Add Source dialog type list and the
 * command palette. The filter menu gets a search box, a "Recently used" section and one
 * submenu per category (AI, VFX and Motion, Retro / NTSC, ...). A filter can be in more
 * than one category (AI Noise Removal is in AI and Audio).
 *
 * Hooks in upstream files (one line each):
 *   OBSBasicFilters::CreateAddFilterPopupMenu -> CategorizeFilterMenu(popup)
 *   OBSBasicSourceSelect::rebuildSourceTypeList -> CategorizeSourceTypeList(list, roles)
 *   MyobsCommandPalette Collect -> CollectCategoryEntries
 *
 * Dev test: MYOBS_CATEGORIES_TEST=step,step,... (1.5 s apart, PNGs to MYOBS_UITEST_OUT).
 * Steps: log (every filter/source id with its categories), filters:<sourceName>[:async],
 * filtersub:<sourceName>:<category index>, filtersearch:<sourceName>:<text>, addsource,
 * addsourcesearch:<text>, palette:<text>, recent:<filter id>. */
#include "Myobs.hpp"
#include "MyobsCategories.hpp"

#include <obs-frontend-api.h>

#include <QAbstractButton>
#include <QDialog>
#include <QApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <vector>

using namespace std;

namespace myobs {

enum Cat {
	CatAI,
	CatVFX,
	CatRetro,
	CatColor,
	CatKeying,
	CatBlur,
	CatWebcam,
	CatTransform,
	CatAudio,
	CatOther,
	CatCapture,
	CatMedia,
	CatText,
	CatMyobsSources,
	CatScenes,
	CatCount
};

static const char *catKeys[CatCount] = {
	"Myobs.Cat.AI",      "Myobs.Cat.VFX",       "Myobs.Cat.Retro",     "Myobs.Cat.Color",
	"Myobs.Cat.Keying",  "Myobs.Cat.Blur",      "Myobs.Cat.Webcam",    "Myobs.Cat.Transform",
	"Myobs.Cat.Audio",   "Myobs.Cat.Other",     "Myobs.Cat.Capture",   "Myobs.Cat.Media",
	"Myobs.Cat.Text",    "Myobs.Cat.MyobsSources", "Myobs.Cat.Scenes",
};

static const int filterOrder[] = {CatAI,     CatVFX,       CatRetro, CatColor, CatKeying,
				  CatBlur,   CatWebcam,    CatTransform, CatAudio, CatOther};
static const int sourceOrder[] = {CatCapture, CatMedia, CatText, CatMyobsSources, CatScenes, CatOther};

struct Mapping {
	const char *id;
	vector<int> cats;
};

/* every filter registered in plugins/ (upstream and myobs). Unlisted ids fall back to:
 * myobs_ai_* -> AI, audio filters -> Audio, everything else -> Other. */
static const Mapping filterMap[] = {
	/* myobs-ai */
	{"myobs_ai_background_filter", {CatAI, CatKeying, CatWebcam}},
	{"myobs_ai_denoise_filter", {CatAI, CatAudio}},
	{"myobs_ai_detect_filter", {CatAI}},
	{"myobs_ai_face_filter", {CatAI, CatWebcam}},
	{"myobs_ai_lowlight_filter", {CatAI, CatWebcam}},
	{"myobs_ai_upscale_filter", {CatAI, CatWebcam}},
	/* NVIDIA Broadcast (AI models) */
	{"nv_greenscreen_filter", {CatAI, CatKeying}},
	{"nv_blur_filter", {CatAI, CatBlur}},
	{"nv_background_blur_filter", {CatAI, CatBlur}},
	{"nvidia_audiofx_filter", {CatAI, CatAudio}},
	/* myobs-captions */
	{"myobs_captions_filter", {CatAI, CatAudio}},
	/* myobs-vfx */
	{"myobs_advmask_filter", {CatVFX, CatKeying}},
	{"myobs_animate_filter", {CatVFX, CatTransform}},
	{"myobs_move_source_filter", {CatVFX, CatTransform}},
	{"myobs_move_value_filter", {CatVFX}},
	{"myobs_bloom_filter", {CatVFX, CatColor}},
	{"myobs_glitch_filter", {CatVFX, CatRetro}},
	{"myobs_vhs_filter", {CatVFX, CatRetro}},
	{"myobs_pixelate_filter", {CatRetro, CatBlur}},
	{"myobs_sgs_filter", {CatVFX}},
	{"myobs_shader_filter", {CatVFX}},
	{"myobs_shake_filter", {CatVFX}},
	{"myobs_timewarp_filter", {CatVFX}},
	{"myobs_transform3d_filter", {CatVFX, CatTransform}},
	{"myobs_scale_sound_filter", {CatVFX, CatTransform}},
	{"myobs_mouse_zoom_filter", {CatTransform}},
	/* myobs-ntsc */
	{"myobs_ntsc_filter", {CatRetro}},
	/* myobs-filters */
	{"myobs_autolevel_filter", {CatAudio}}, /* audio AGC */
	{"myobs_blur_filter", {CatBlur}},
	{"myobs_enhance_filter", {CatWebcam, CatColor}},
	{"myobs_greenscreen_filter", {CatKeying, CatWebcam}},
	{"myobs_keylight_filter", {CatWebcam, CatColor}},
	{"myobs_looks_filter", {CatColor}},
	{"myobs_motionblur_filter", {CatVFX, CatBlur}},
	{"myobs_shape_filter", {CatKeying, CatVFX}},
	{"myobs_upscale_filter", {CatWebcam, CatBlur}},
	/* myobs-sources / myobs-record */
	{"myobs_freeze_filter", {CatVFX}},
	{"myobs_source_record", {CatOther}},
	/* obs-filters */
	{"chroma_key_filter", {CatKeying}},
	{"color_key_filter", {CatKeying}},
	{"luma_key_filter", {CatKeying}},
	{"mask_filter", {CatKeying}},
	{"color_filter", {CatColor}},
	{"clut_filter", {CatColor}},
	{"hdr_tonemap_filter", {CatColor}},
	{"sdr_on_hdr_filter", {CatColor}},
	{"sharpness_filter", {CatBlur}},
	{"crop_filter", {CatTransform}},
	{"scale_filter", {CatTransform}},
	{"scroll_filter", {CatTransform}},
	{"async_delay_filter", {CatOther}},
	{"gpu_delay", {CatOther}},
	{"compressor_filter", {CatAudio}},
	{"basic_eq_filter", {CatAudio}},
	{"expander_filter", {CatAudio}},
	{"upward_compressor_filter", {CatAudio}},
	{"gain_filter", {CatAudio}},
	{"invert_polarity_filter", {CatAudio}},
	{"limiter_filter", {CatAudio}},
	{"noise_gate_filter", {CatAudio}},
	{"noise_suppress_filter", {CatAudio}},
	{"vst_filter", {CatAudio}},
	{"vst3_filter", {CatAudio}},
};

/* every input type in plugins/ (all platforms). Unlisted: myobs_* -> myobs Sources,
 * audio-only -> Capture, everything else -> Other. */
static const Mapping sourceMap[] = {
	/* Windows */
	{"monitor_capture", {CatCapture}},
	{"window_capture", {CatCapture}},
	{"game_capture", {CatCapture}},
	{"dshow_input", {CatCapture}},
	{"wasapi_input_capture", {CatCapture}},
	{"wasapi_output_capture", {CatCapture}},
	{"wasapi_process_output_capture", {CatCapture}},
	{"asio_input", {CatCapture}},
	{"decklink-input", {CatCapture}},
	{"aja_source", {CatCapture}},
	/* Linux / macOS */
	{"xshm_input", {CatCapture}},
	{"xshm_input_v2", {CatCapture}},
	{"xcomposite_input", {CatCapture}},
	{"pipewire-camera-source", {CatCapture}},
	{"pipewire-desktop-capture-source", {CatCapture}},
	{"pipewire-window-capture-source", {CatCapture}},
	{"pipewire-screen-capture-source", {CatCapture}},
	{"v4l2_input", {CatCapture}},
	{"pulse_input_capture", {CatCapture}},
	{"pulse_output_capture", {CatCapture}},
	{"alsa_input_capture", {CatCapture}},
	{"jack_output_capture", {CatCapture}},
	{"oss_input_capture", {CatCapture}},
	{"sndio_output_capture", {CatCapture}},
	{"coreaudio_input_capture", {CatCapture}},
	{"coreaudio_output_capture", {CatCapture}},
	{"screen_capture", {CatCapture}},
	{"display_capture", {CatCapture}},
	{"window_capture", {CatCapture}},
	{"av_capture_input", {CatCapture}},
	{"macos-avcapture", {CatCapture}},
	{"macos-avcapture-fast", {CatCapture}},
	{"syphon-input", {CatCapture}},
	/* media */
	{"ffmpeg_source", {CatMedia}},
	{"vlc_source", {CatMedia}},
	{"image_source", {CatMedia}},
	{"slideshow", {CatMedia}},
	/* text and graphics */
	{"text_gdiplus", {CatText}},
	{"text_ft2_source", {CatText}},
	{"color_source", {CatText}},
	{"browser_source", {CatText}},
	/* myobs */
	{"myobs_clone_source", {CatMyobsSources}},
	{"myobs_replay_source", {CatMyobsSources, CatMedia}},
	{"myobs_timer_source", {CatMyobsSources, CatText}},
	{"myobs_gradient_source", {CatMyobsSources, CatText}},
	{"myobs_captions_source", {CatMyobsSources, CatText}},
	{"myobs_chat", {CatMyobsSources, CatText}},
	{"myobs_lower_third", {CatMyobsSources, CatText}},
	{"myobs_particles", {CatMyobsSources, CatText}},
	{"myobs_audio_visualizer", {CatMyobsSources, CatText}},
	/* scenes */
	{"scene", {CatScenes}},
	{"group", {CatScenes}},
};

static vector<int> Lookup(const Mapping *map, size_t n, const char *versionedId)
{
	/* "chroma_key_filter_v2" -> "chroma_key_filter" */
	string id = versionedId;
	size_t v = id.rfind("_v");
	if (v != string::npos && v + 2 < id.size() &&
	    all_of(id.begin() + v + 2, id.end(), [](char c) { return c >= '0' && c <= '9'; }))
		id.resize(v);
	for (size_t i = 0; i < n; i++)
		if (id == map[i].id)
			return map[i].cats;
	return {};
}

static vector<int> FilterCats(const char *id)
{
	vector<int> c = Lookup(filterMap, size(filterMap), id);
	if (!c.empty())
		return c;
	if (strncmp(id, "myobs_ai_", 9) == 0)
		return {CatAI};
	if (obs_get_source_output_flags(id) & OBS_SOURCE_AUDIO)
		return {CatAudio};
	return {CatOther};
}

static vector<int> SourceCats(const char *id)
{
	vector<int> c = Lookup(sourceMap, size(sourceMap), id);
	if (!c.empty())
		return c;
	if (strncmp(id, "myobs_", 6) == 0)
		return {CatMyobsSources};
	uint32_t flags = obs_get_source_output_flags(id);
	if ((flags & OBS_SOURCE_AUDIO) && !(flags & OBS_SOURCE_VIDEO))
		return {CatCapture};
	return {CatOther};
}

static QString CatName(int c)
{
	return T(catKeys[c]);
}

/* ---- recently used filters (user config, newest first) ---- */

static QStringList RecentFilters()
{
	const char *s = config_get_string(App()->GetUserConfig(), "Myobs", "RecentFilters");
	return QString::fromUtf8(s ? s : "").split(',', Qt::SkipEmptyParts);
}

static void AddRecentFilter(const QString &id)
{
	QStringList list = RecentFilters();
	list.removeAll(id);
	list.prepend(id);
	while (list.size() > 8)
		list.removeLast();
	config_set_string(App()->GetUserConfig(), "Myobs", "RecentFilters", list.join(',').toUtf8().constData());
}

/* ---- filter menu ---- */

class MenuSearch : public QObject {
public:
	QMenu *menu;
	QLineEdit *edit;
	QList<QAction *> browse;  /* recent section, category submenus: hidden while searching */
	QList<QAction *> results; /* flat list of every filter: shown while searching */
	QAction *noMatch = nullptr;

	MenuSearch(QMenu *m, QLineEdit *e) : QObject(m), menu(m), edit(e) {}

	void Filter(const QString &text)
	{
		QString t = text.trimmed();
		bool searching = !t.isEmpty();
		for (QAction *a : browse)
			a->setVisible(!searching);
		int shown = 0;
		for (QAction *a : results) {
			bool match = searching && (a->text().contains(t, Qt::CaseInsensitive) ||
						   a->data().toString().contains(t, Qt::CaseInsensitive) ||
						   a->toolTip().contains(t, Qt::CaseInsensitive));
			a->setVisible(match);
			shown += match;
		}
		noMatch->setVisible(searching && !shown);
	}

	QAction *FirstResult()
	{
		for (QAction *a : results)
			if (a->isVisible())
				return a;
		return nullptr;
	}

	bool eventFilter(QObject *obj, QEvent *event) override
	{
		if (obj == edit && event->type() == QEvent::KeyPress) {
			auto *key = static_cast<QKeyEvent *>(event);
			if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
				if (QAction *a = FirstResult()) {
					QPointer<QAction> target = a;
					menu->close();
					QTimer::singleShot(0, qApp, [target]() {
						if (target)
							target->trigger();
					});
				}
				return true;
			}
			if (key->key() == Qt::Key_Down) {
				QAction *first = FirstResult();
				if (!first)
					for (QAction *a : browse)
						if (a->isVisible() && !a->isSeparator() && a->isEnabled()) {
							first = a;
							break;
						}
				if (first) {
					menu->setFocus();
					menu->setActiveAction(first);
				}
				return true;
			}
		}
		return QObject::eventFilter(obj, event);
	}
};

static QAction *Proxy(QAction *orig, QObject *parent)
{
	auto *a = new QAction(QString(orig->text()).replace("&", "&&"), parent);
	a->setData(orig->data());
	a->setIcon(orig->icon());
	QPointer<QAction> target = orig;
	QObject::connect(a, &QAction::triggered, parent, [target]() {
		if (target)
			target->trigger();
	});
	return a;
}

/* small dimmed section title (themes draw QMenu sections as plain separators) */
static QAction *Header(QMenu *menu, const QString &text)
{
	auto *a = menu->addAction(text);
	a->setEnabled(false);
	QFont f = menu->font();
	f.setBold(true);
	a->setFont(f);
	return a;
}

static QWidgetAction *SearchBox(QMenu *menu, QLineEdit **out)
{
	auto *wa = new QWidgetAction(menu);
	auto *box = new QWidget;
	auto *lay = new QHBoxLayout(box);
	lay->setContentsMargins(6, 4, 6, 4);
	auto *edit = new QLineEdit;
	edit->setObjectName("myobsMenuSearch");
	edit->setPlaceholderText(T("Myobs.Cat.Search"));
	edit->setClearButtonEnabled(true);
	edit->setMinimumWidth(240);
	lay->addWidget(edit);
	wa->setDefaultWidget(box);
	*out = edit;
	return wa;
}

/* Turns the flat upstream list (actions with data = filter id) into search box +
 * Recently used + category submenus. The original actions stay connected to AddNewFilter;
 * everything in the new menu triggers them. */
QMenu *CategorizeFilterMenu(QMenu *popup)
{
	if (!popup)
		return popup;
	QList<QAction *> originals;
	for (QAction *a : popup->actions())
		if (!a->isSeparator() && !a->data().toString().isEmpty())
			originals << a;
	if (originals.size() < 2)
		return popup;
	for (QAction *a : originals) {
		popup->removeAction(a);
		QString id = a->data().toString();
		QObject::connect(a, &QAction::triggered, a, [id]() { AddRecentFilter(id); });
	}

	QLineEdit *edit;
	popup->addAction(SearchBox(popup, &edit));
	popup->addSeparator();
	auto *search = new MenuSearch(popup, edit);

	/* recently used */
	QStringList recent = RecentFilters();
	QList<QAction *> recentActions;
	for (const QString &id : recent)
		for (QAction *a : originals)
			if (a->data().toString() == id && recentActions.size() < 5)
				recentActions << a;
	if (!recentActions.isEmpty()) {
		search->browse << Header(popup, T("Myobs.Cat.Recent"));
		for (QAction *a : recentActions) {
			QAction *p = Proxy(a, popup);
			popup->addAction(p);
			search->browse << p;
		}
		search->browse << popup->addSeparator();
	}

	map<int, QList<QAction *>> byCat;
	for (QAction *a : originals)
		for (int c : FilterCats(a->data().toString().toUtf8().constData()))
			byCat[c] << a;
	for (int c : filterOrder) {
		auto it = byCat.find(c);
		if (it == byCat.end())
			continue;
		QMenu *sub = new QMenu(QString("%1  (%2)").arg(CatName(c)).arg(it->second.size()), popup);
		sub->setObjectName(QString("myobsCat_%1").arg(c));
		for (QAction *a : it->second)
			sub->addAction(Proxy(a, sub));
		search->browse << popup->addMenu(sub);
	}

	/* search results, flat, with the category as a hint */
	for (QAction *a : originals) {
		QAction *p = Proxy(a, popup);
		QStringList names;
		for (int c : FilterCats(a->data().toString().toUtf8().constData()))
			names << CatName(c);
		p->setToolTip(names.join(", "));
		p->setText(QString(a->text()).replace("&", "&&") + "    \u00b7 " + names.first());
		p->setVisible(false);
		popup->addAction(p);
		search->results << p;
	}
	search->noMatch = popup->addAction(T("Myobs.Cat.NoMatch"));
	search->noMatch->setEnabled(false);
	search->noMatch->setVisible(false);

	edit->installEventFilter(search);
	QObject::connect(edit, &QLineEdit::textChanged, search, [search](const QString &t) { search->Filter(t); });
	QObject::connect(popup, &QMenu::aboutToShow, edit, [edit]() {
		edit->clear();
		QTimer::singleShot(0, edit, [edit]() { edit->setFocus(); });
	});
	return popup;
}

/* ---- Add Source dialog type list ---- */

void CategorizeSourceTypeList(QListWidget *list, int idRole, int deprecatedRole)
{
	QSignalBlocker block(list);
	vector<QListWidgetItem *> items;
	while (list->count())
		items.push_back(list->takeItem(0));

	QListWidgetItem *recent = nullptr, *deprecatedTitle = nullptr;
	vector<QListWidgetItem *> deprecated;
	map<int, vector<QListWidgetItem *>> byCat;
	for (QListWidgetItem *it : items) {
		QString id = it->data(idRole).toString();
		if (id == "_recent") {
			recent = it;
		} else if (it->data(deprecatedRole).toBool()) {
			deprecated.push_back(it);
		} else if (id.isEmpty()) {
			deprecatedTitle = it;
		} else {
			vector<int> cats = SourceCats(id.toUtf8().constData());
			byCat[cats[0]].push_back(it);
			for (size_t i = 1; i < cats.size(); i++)
				byCat[cats[i]].push_back(it->clone());
		}
	}

	if (recent)
		list->addItem(recent);
	QFont bold = list->font();
	bold.setBold(true);
	for (int c : sourceOrder) {
		auto found = byCat.find(c);
		if (found == byCat.end())
			continue;
		auto *header = new QListWidgetItem(CatName(c));
		header->setFlags(Qt::NoItemFlags);
		header->setFont(bold);
		header->setData(Qt::UserRole + 50, true); /* header marker */
		list->addItem(header);
		auto &v = found->second;
		sort(v.begin(), v.end(), [](auto *a, auto *b) { return a->text().localeAwareCompare(b->text()) < 0; });
		for (QListWidgetItem *it : v) {
			it->setData(Qt::UserRole + 51, c);
			list->addItem(it);
		}
	}
	if (!deprecated.empty() && deprecatedTitle) {
		deprecatedTitle->setFont(bold);
		list->addItem(deprecatedTitle);
	} else {
		delete deprecatedTitle;
	}
	for (QListWidgetItem *it : deprecated)
		list->addItem(it);
	if (recent)
		list->setCurrentItem(recent);

	/* search box above the list (made once per dialog) */
	QWidget *parent = list->parentWidget();
	auto *layout = parent ? qobject_cast<QBoxLayout *>(parent->layout()) : nullptr;
	if (!layout || parent->findChild<QLineEdit *>("myobsSourceTypeSearch"))
		return;
	auto *edit = new QLineEdit(parent);
	edit->setObjectName("myobsSourceTypeSearch");
	edit->setPlaceholderText(T("Myobs.Cat.SearchSources"));
	edit->setClearButtonEnabled(true);
	layout->insertWidget(layout->indexOf(list), edit);
	QPointer<QListWidget> lp = list;
	QObject::connect(edit, &QLineEdit::textChanged, list, [lp, idRole](const QString &text) {
		QString t = text.trimmed();
		QListWidgetItem *header = nullptr;
		bool headerHas = false;
		QListWidgetItem *first = nullptr;
		auto closeHeader = [&]() {
			if (header)
				header->setHidden(!headerHas);
		};
		for (int i = 0; i < lp->count(); i++) {
			QListWidgetItem *it = lp->item(i);
			if (it->data(Qt::UserRole + 50).toBool() || !(it->flags() & Qt::ItemIsEnabled)) {
				closeHeader();
				header = it;
				headerHas = false;
				continue;
			}
			bool isRecent = it->data(idRole).toString() == "_recent";
			bool match = t.isEmpty() || (!isRecent && it->text().contains(t, Qt::CaseInsensitive));
			it->setHidden(!match);
			headerHas |= match;
			if (match && !isRecent && !first)
				first = it;
		}
		closeHeader();
		if (!t.isEmpty() && first)
			lp->setCurrentItem(first);
	});
}

/* ---- command palette ---- */

static obs_source_t *SelectedSource()
{
	OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
	obs_scene_t *scene = obs_scene_from_source(cur);
	obs_source_t *found = nullptr;
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *p) {
			if (!obs_sceneitem_selected(item))
				return true;
			*static_cast<obs_source_t **>(p) = obs_sceneitem_get_source(item);
			return false;
		},
		&found);
	return found;
}

void CollectCategoryEntries(OBSBasic *main,
			    const function<void(const QString &, const QString &, function<void()>)> &add)
{
	const char *id;
	for (size_t i = 0; obs_enum_filter_types(i, &id); i++) {
		uint32_t caps = obs_get_source_output_flags(id);
		if (caps & (OBS_SOURCE_DEPRECATED | OBS_SOURCE_CAP_DISABLED | OBS_SOURCE_CAP_OBSOLETE))
			continue;
		QString name = QString::fromUtf8(obs_source_get_display_name(id));
		QString type = QString::fromUtf8(id);
		add(T("Myobs.Cat.PaletteFilter"), CatName(FilterCats(id)[0]) + " > " + name, [main, type, name]() {
			obs_source_t *src = SelectedSource();
			if (!src) {
				Notify(main, T("Myobs.Cat.SelectSourceFirst"), true);
				return;
			}
			QString fname = name;
			for (int n = 2; OBSSourceAutoRelease(obs_source_get_filter_by_name(src, fname.toUtf8().constData()));
			     n++)
				fname = QString("%1 %2").arg(name).arg(n);
			OBSSourceAutoRelease f =
				obs_source_create(type.toUtf8().constData(), fname.toUtf8().constData(), nullptr, nullptr);
			if (!f)
				return;
			obs_source_filter_add(src, f);
			AddRecentFilter(type);
			obs_frontend_open_source_filters(src);
		});
	}
	for (size_t i = 0; obs_enum_input_types(i, &id); i++) {
		uint32_t caps = obs_get_source_output_flags(id);
		if (caps & (OBS_SOURCE_DEPRECATED | OBS_SOURCE_CAP_DISABLED | OBS_SOURCE_CAP_OBSOLETE))
			continue;
		if (strcmp(id, "group") == 0 || strcmp(id, "scene") == 0)
			continue;
		QString name = QString::fromUtf8(obs_source_get_display_name(id));
		QString type = QString::fromUtf8(id);
		add(T("Myobs.Cat.PaletteSource"), CatName(SourceCats(id)[0]) + " > " + name, [type, name]() {
			OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
			obs_scene_t *scene = obs_scene_from_source(cur);
			if (!scene)
				return;
			QString sname = name;
			for (int n = 2; OBSSourceAutoRelease(obs_get_source_by_name(sname.toUtf8().constData())); n++)
				sname = QString("%1 %2").arg(name).arg(n);
			OBSSourceAutoRelease s =
				obs_source_create(type.toUtf8().constData(), sname.toUtf8().constData(), nullptr, nullptr);
			if (!s)
				return;
			obs_scene_add(scene, s);
			obs_frontend_open_source_properties(s);
		});
	}
}

/* ---- dev test ---- */

static QImage SideBySide(const QList<QImage> &parts)
{
	int w = 0, h = 0;
	for (const QImage &p : parts) {
		w += p.width() + 8;
		h = max(h, p.height());
	}
	QImage img(max(w, 1), max(h, 1), QImage::Format_RGB32);
	img.fill(QColor(20, 20, 24));
	QPainter painter(&img);
	int x = 0;
	for (const QImage &p : parts) {
		painter.drawImage(x, 0, p);
		x += p.width() + 8;
	}
	return img;
}

static void Save(const QImage &img, const QString &name)
{
	QString out = qEnvironmentVariable("MYOBS_UITEST_OUT", ".");
	bool ok = img.save(out + "/" + name + ".png");
	blog(LOG_INFO, "[myobs] cattest shot %s: %s", name.toUtf8().constData(), ok ? "saved" : "FAILED");
}

static QWidget *FiltersWindow()
{
	for (QWidget *w : QApplication::topLevelWidgets())
		if (w->isVisible() && w->inherits("OBSBasicFilters"))
			return w;
	return nullptr;
}

static void CategoriesTest(OBSBasic *main)
{
	QString steps = qEnvironmentVariable("MYOBS_CATEGORIES_TEST");
	if (steps.isEmpty())
		return;
	int t = 6000;
	for (const QString &step : steps.split(',')) {
		QString name = step.section(':', 0, 0), arg = step.section(':', 1);
		auto at = [&](int delay, function<void()> fn) { QTimer::singleShot(t + delay, main, fn); };
		if (name == "log") {
			at(0, []() {
				const char *id;
				for (size_t i = 0; obs_enum_filter_types(i, &id); i++) {
					QStringList c;
					for (int k : FilterCats(id))
						c << CatName(k);
					bool mapped = !Lookup(filterMap, size(filterMap), id).empty();
					blog(LOG_INFO, "[myobs] cattest filter %s '%s': %s%s", id, obs_source_get_display_name(id),
					     c.join(", ").toUtf8().constData(), mapped ? "" : " (fallback)");
				}
				for (size_t i = 0; obs_enum_input_types(i, &id); i++) {
					QStringList c;
					for (int k : SourceCats(id))
						c << CatName(k);
					bool mapped = !Lookup(sourceMap, size(sourceMap), id).empty();
					blog(LOG_INFO, "[myobs] cattest source %s '%s': %s%s", id, obs_source_get_display_name(id),
					     c.join(", ").toUtf8().constData(), mapped ? "" : " (fallback)");
				}
			});
		} else if (name == "mkaudio") {
			/* audio-only source without a device (private run strips capture devices) */
			at(0, [arg]() {
				obs_source_t *s = obs_source_create("audio_line", arg.toUtf8().constData(), nullptr, nullptr);
				blog(LOG_INFO, "[myobs] cattest audio-only source '%s': %s", arg.toUtf8().constData(),
				     s ? "ok" : "FAILED"); /* kept for the whole test run */
			});
		} else if (name == "recent") {
			at(0, [arg]() { AddRecentFilter(arg); });
		} else if (name == "filters" || name == "filtersub" || name == "filtersearch" || name == "filteradd") {
			/* opens the source's filters window and its Add menu, grabs it, closes everything */
			QString src = arg.section(':', 0, 0), extra = arg.section(':', 1);
			bool async = name == "filters" && extra == "async";
			at(0, [src]() {
				OBSSourceAutoRelease s = obs_get_source_by_name(src.toUtf8().constData());
				blog(LOG_INFO, "[myobs] cattest filters window for '%s': %s", src.toUtf8().constData(),
				     s ? "ok" : "MISSING");
				if (s)
					obs_frontend_open_source_filters(s);
			});
			QString file = name == "filters" ? "cat_filters_" + src + (async ? "_async" : "")
					 : name == "filtersub" ? "cat_filtersub_" + extra
							       : "cat_filtersearch_" + QString(extra).replace(' ', '_');
			/* chained, each stage waits for the previous one (exec() runs a nested loop) */
			auto shoot = [file]() {
				auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
				QList<QImage> parts;
				QWidget *w = FiltersWindow();
				if (w)
					parts << w->grab().toImage();
				QMenu *root = menu;
				while (root && qobject_cast<QMenu *>(root->parentWidget()) &&
				       root->parentWidget()->isVisible())
					root = qobject_cast<QMenu *>(root->parentWidget());
				if (root)
					parts << root->grab().toImage();
				if (menu && menu != root)
					parts << menu->grab().toImage();
				Save(SideBySide(parts), file);
				while (QWidget *p = QApplication::activePopupWidget())
					p->close();
				if (w)
					QTimer::singleShot(300, w, &QWidget::close);
			};
			auto act = [name, src, extra, shoot]() {
				auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
				blog(LOG_INFO, "[myobs] cattest menu %s", menu ? "open" : "MISSING");
				if (menu && name == "filtersearch") {
					if (auto *e = menu->findChild<QLineEdit *>("myobsMenuSearch"))
						e->setText(extra);
				} else if (menu && name == "filtersub") {
					for (QAction *a : menu->actions())
						if (a->menu() && a->menu()->objectName() == "myobsCat_" + extra)
							menu->setActiveAction(a);
				} else if (menu && name == "filteradd") {
					/* picks the first entry of category <extra> like a user would, accepts the name dialog */
					QPointer<QMenu> sub;
					for (QAction *a : menu->actions())
						if (a->menu() && a->menu()->objectName() == "myobsCat_" + extra) {
							sub = a->menu();
							menu->setActiveAction(a);
						}
					QTimer::singleShot(700, qApp, [sub]() {
						if (!sub || sub->actions().isEmpty())
							return;
						sub->setActiveAction(sub->actions()[0]);
						blog(LOG_INFO, "[myobs] cattest picking '%s' (submenu %s)",
						     sub->actions()[0]->text().toUtf8().constData(),
						     sub->isVisible() ? "open" : "closed");
						QKeyEvent *press = new QKeyEvent(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
						QApplication::postEvent(sub, press);
					});
					QTimer::singleShot(1900, qApp, []() {
						if (auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
							d->accept();
					});
					QTimer::singleShot(2800, qApp, [src]() {
						OBSSourceAutoRelease s = obs_get_source_by_name(src.toUtf8().constData());
						QStringList names;
						obs_source_enum_filters(
							s,
							[](obs_source_t *, obs_source_t *f, void *p) {
								*static_cast<QStringList *>(p) << obs_source_get_name(f);
							},
							&names);
						blog(LOG_INFO, "[myobs] cattest filters on '%s': [%s], recent [%s]",
						     src.toUtf8().constData(), names.join(", ").toUtf8().constData(),
						     RecentFilters().join(", ").toUtf8().constData());
						if (QWidget *w = FiltersWindow())
							w->close();
					});
					return;
				}
				QTimer::singleShot(900, qApp, shoot);
			};
			at(1200, [async, act]() {
				QTimer::singleShot(800, qApp, act);
				QWidget *w = FiltersWindow();
				const char *btn = async ? "addAsyncFilter" : "addEffectFilter";
				auto *b = w ? w->findChild<QAbstractButton *>(btn) : nullptr;
				if (b && !b->isVisible())
					b = w->findChild<QAbstractButton *>("addAsyncFilter");
				blog(LOG_INFO, "[myobs] cattest add button %s", b ? "found" : "MISSING");
				if (b)
					QTimer::singleShot(0, b, &QAbstractButton::click); /* exec() blocks */
			});
			t += 3500;
		} else if (name == "addsource" || name == "addsourcesearch") {
			at(0, [main]() {
				if (auto *a = main->findChild<QAction *>("actionAddSource"))
					a->trigger();
			});
			at(1200, [name, arg]() {
				QWidget *d = nullptr;
				for (QWidget *w : QApplication::topLevelWidgets())
					if (w->isVisible() && w->inherits("OBSBasicSourceSelect"))
						d = w;
				blog(LOG_INFO, "[myobs] cattest add source dialog %s", d ? "open" : "MISSING");
				if (!d)
					return;
				if (name == "addsourcesearch")
					if (auto *e = d->findChild<QLineEdit *>("myobsSourceTypeSearch"))
						e->setText(arg);
				QTimer::singleShot(500, d, [d, name, arg]() {
					Save(d->grab().toImage(),
					     name == "addsource" ? "cat_addsource" : "cat_addsource_" + QString(arg).replace(' ', '_'));
					d->close();
				});
			});
			t += 1000;
		} else if (name == "palette") {
			at(0, [main, arg]() {
				ShowCommandPalette(main);
				for (QWidget *w : QApplication::topLevelWidgets())
					if (w->isVisible() && w->objectName() == "myobsCommandPalette")
						w->findChild<QLineEdit *>()->setText(arg);
			});
			at(800, [arg]() {
				for (QWidget *w : QApplication::topLevelWidgets())
					if (w->isVisible() && w->objectName() == "myobsCommandPalette") {
						Save(w->grab().toImage(), "cat_palette_" + QString(arg).replace(' ', '_'));
						w->close();
					}
			});
		}
		t += 1500;
	}
}

void InitCategories(OBSBasic *main)
{
	CategoriesTest(main);
}

} // namespace myobs
