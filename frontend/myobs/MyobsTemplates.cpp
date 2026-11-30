/* myobs: Scene Collection > New from Template. A small gallery of ready-made scene collections
 * (Just Chatting, Gaming, Podcast, Tutorial). Each creates a new scene collection with a few
 * scenes, the chosen webcam and screen, and myobs filters (Shape mask, Looks, Key light, Enhance,
 * Auto Level) when the myobs-filters plugin is loaded. Plain OBS sources are used otherwise. */
#include "Myobs.hpp"

#include <obs-frontend-api.h>
#include <qt-wrappers.hpp>

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QVBoxLayout>

#include <functional>

using namespace std;

namespace myobs {

namespace {

/* colors for OBS sources are ABGR */
constexpr uint32_t ABGR(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255)
{
	return uint32_t(a) << 24 | uint32_t(b) << 16 | uint32_t(g) << 8 | r;
}

bool HasType(const char *id)
{
	return obs_source_get_display_name(id) != nullptr;
}

QString UniqueSourceName(const QString &base)
{
	QString name = base;
	for (int i = 2;; i++) {
		OBSSourceAutoRelease existing = obs_get_source_by_name(name.toUtf8().constData());
		if (!existing)
			return name;
		name = QString("%1 %2").arg(base).arg(i);
	}
}

class Builder {
public:
	float cx, cy;
	QString webcamId, screenId;

	Builder()
	{
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		cx = float(ovi.base_width);
		cy = float(ovi.base_height);
	}

	OBSScene Scene(const char *key)
	{
		OBSSceneAutoRelease s = obs_scene_create(UniqueSourceName(T(key)).toUtf8().constData());
		scenes.push_back(s.Get());
		return s.Get();
	}

	OBSSource Create(const char *unversionedId, const QString &name, obs_data_t *settings)
	{
		const char *id = obs_get_latest_input_type_id(unversionedId);
		if (!id)
			return nullptr;
		OBSSourceAutoRelease src = obs_source_create(id, UniqueSourceName(name).toUtf8().constData(), settings, nullptr);
		return src.Get();
	}

	OBSSource Color(const char *key, uint32_t color, float w = 1.0f, float h = 1.0f)
	{
		OBSDataAutoRelease s = obs_data_create();
		obs_data_set_int(s, "color", color);
		obs_data_set_int(s, "width", (int)(cx * w));
		obs_data_set_int(s, "height", (int)(cy * h));
		return Create("color_source", T(key), s);
	}

	OBSSource Text(const char *nameKey, const QString &text, int size, uint32_t color = ABGR(255, 255, 255))
	{
		OBSDataAutoRelease s = obs_data_create();
		OBSDataAutoRelease font = obs_data_create();
		obs_data_set_string(font, "face", "Segoe UI");
		obs_data_set_string(font, "style", "Bold");
		obs_data_set_int(font, "size", int(size * cy / 1080.0f));
		obs_data_set_int(font, "flags", 1);
		obs_data_set_obj(s, "font", font);
		obs_data_set_string(s, "text", text.toUtf8().constData());
		obs_data_set_int(s, "color", color);
		(void)nameKey;
		return Create("text_gdiplus", text, s); /* named after its text, eg. "Starting soon" */
	}

	/* one shared background per collection */
	OBSSource Background(uint32_t color)
	{
		if (!background)
			background = Color("Myobs.Templates.Background", color);
		return background;
	}

	OBSSource Webcam()
	{
		if (webcamId.isEmpty())
			return nullptr;
		if (!webcam) {
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_string(s, "video_device_id", webcamId.toUtf8().constData());
			webcam = Create("dshow_input", T("Myobs.QuickStart.Webcam"), s);
		}
		return webcam;
	}

	OBSSource Screen()
	{
		if (screenId.isEmpty())
			return nullptr;
		if (!screen) {
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_string(s, "monitor_id", screenId.toUtf8().constData());
			screen = Create("monitor_capture", T("Myobs.QuickStart.Screen"), s);
		}
		return screen;
	}

	OBSSource Game()
	{
		if (!game) {
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_string(s, "capture_mode", "any_fullscreen");
			game = Create("game_capture", T("Myobs.Templates.Game"), s);
		}
		return game;
	}

	/* fit into a box (in 0..1 canvas units), keeping aspect ratio */
	obs_sceneitem_t *Add(obs_scene_t *scene, obs_source_t *src, float x, float y, float w, float h)
	{
		if (!src)
			return nullptr;
		obs_sceneitem_t *item = obs_scene_add(scene, src);
		vec2 pos, bounds;
		vec2_set(&pos, x * cx, y * cy);
		vec2_set(&bounds, w * cx, h * cy);
		obs_sceneitem_set_alignment(item, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);
		obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
		obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
		obs_sceneitem_set_bounds(item, &bounds);
		obs_sceneitem_set_pos(item, &pos);
		return item;
	}

	/* fill the box, cropping the source (for a round webcam mask, which fits the smaller side) */
	obs_sceneitem_t *Fill(obs_scene_t *scene, obs_source_t *src, float x, float y, float w, float h)
	{
		obs_sceneitem_t *item = Add(scene, src, x, y, w, h);
		if (item) {
			obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_OUTER);
			obs_sceneitem_set_bounds_crop(item, true);
		}
		return item;
	}

	/* text centered at (x, y) */
	void AddCentered(obs_scene_t *scene, obs_source_t *src, float x, float y)
	{
		if (!src)
			return;
		obs_sceneitem_t *item = obs_scene_add(scene, src);
		vec2 pos;
		vec2_set(&pos, x * cx, y * cy);
		obs_sceneitem_set_alignment(item, OBS_ALIGN_CENTER);
		obs_sceneitem_set_pos(item, &pos);
	}

	static void Filter(obs_source_t *src, const char *id, const char *nameKey, function<void(obs_data_t *)> set)
	{
		if (!src || !HasType(id))
			return;
		QString name = T(nameKey);
		OBSSourceAutoRelease existing = obs_source_get_filter_by_name(src, name.toUtf8().constData());
		if (existing)
			return;
		OBSDataAutoRelease s = obs_data_create();
		if (set)
			set(s);
		OBSSourceAutoRelease f = obs_source_create(id, name.toUtf8().constData(), s, nullptr);
		if (f)
			obs_source_filter_add(src, f);
	}

	/* shape: 0 circle, 1 rounded rectangle, 2 hexagon, 3 squircle */
	static void ShapeMask(obs_source_t *src, int shape, uint32_t c1, uint32_t c2)
	{
		Filter(src, "myobs_shape_filter", "Myobs.Templates.Filter.Shape", [=](obs_data_t *s) {
			obs_data_set_int(s, "shape", shape);
			obs_data_set_int(s, "color1", c1);
			obs_data_set_int(s, "color2", c2);
		});
	}

	/* look: 0 Cinematic, 1 Film, 2 Teal & Orange, 3 Cyberpunk, 4 Noir, 5 Warm, 6 Cool, 7 Vintage, 8 Bleach */
	static void Look(obs_source_t *src, int look, double intensity)
	{
		Filter(src, "myobs_looks_filter", "Myobs.Templates.Filter.Look", [=](obs_data_t *s) {
			obs_data_set_int(s, "look", look);
			obs_data_set_double(s, "intensity", intensity);
		});
	}

	void Mic(double targetLufs)
	{
		OBSSourceAutoRelease mic = obs_get_output_source(3); /* Mic/Aux */
		if (!mic)
			return;
		Filter(mic, "noise_suppress_filter_v2", "Myobs.Templates.Filter.Noise",
		       [](obs_data_t *s) { obs_data_set_string(s, "method", "rnnoise"); });
		Filter(mic, "myobs_autolevel_filter", "Myobs.Templates.Filter.AutoLevel",
		       [=](obs_data_t *s) { obs_data_set_double(s, "target", targetLufs); });
	}

	/* standard "Starting Soon" / "Be Right Back" scenes on a colored background */
	void TitleScene(const char *sceneKey, const char *textKey, uint32_t bg, obs_source_t *extra = nullptr)
	{
		OBSScene s = Scene(sceneKey);
		Add(s, Background(bg), 0, 0, 1, 1);
		AddCentered(s, Text("Myobs.Templates.Title", T(textKey), 110), 0.5f, extra ? 0.3f : 0.5f);
		if (extra)
			Add(s, extra, 0.35f, 0.42f, 0.3f, 0.3f); /* fit, so a framed webcam keeps its frame */
	}

	vector<OBSScene> scenes;

private:
	OBSSource webcam, screen, game, background;
};

struct Template {
	const char *id;
	function<void(Builder &)> build;
	function<void(QPainter &, const QRectF &)> preview;
};

/* tiny schematic previews */
void DrawBox(QPainter &p, const QRectF &r, float x, float y, float w, float h, QColor c, bool round = false)
{
	QRectF b(r.x() + x * r.width(), r.y() + y * r.height(), w * r.width(), h * r.height());
	QPainterPath path;
	if (round)
		path.addEllipse(b);
	else
		path.addRoundedRect(b, 4, 4);
	p.fillPath(path, c);
}

const QColor kCam(240, 170, 90), kScreen(90, 150, 230), kGame(110, 200, 120), kText(240, 240, 240);

vector<Template> Templates()
{
	return {
		{"JustChatting",
		 [](Builder &b) {
			 const uint32_t bg = ABGR(46, 26, 72), c1 = ABGR(180, 90, 255), c2 = ABGR(255, 120, 180);
			 OBSSource cam = b.Webcam();
			 Builder::ShapeMask(cam, 1, c1, c2);
			 Builder::Look(cam, 5, 60.0);
			 Builder::Filter(cam, "myobs_keylight_filter", "Myobs.Templates.Filter.KeyLight", nullptr);
			 b.TitleScene("Myobs.Templates.Scene.StartingSoon", "Myobs.Templates.Text.StartingSoon", bg);
			 OBSScene live = b.Scene("Myobs.Templates.Scene.Live");
			 b.Add(live, b.Background(bg), 0, 0, 1, 1);
			 b.Add(live, cam, 0.12f, 0.08f, 0.76f, 0.76f);
			 b.AddCentered(live, b.Text("Myobs.Templates.Title", T("Myobs.Templates.Text.Chatting"), 52), 0.5f,
				       0.92f);
			 b.TitleScene("Myobs.Templates.Scene.BRB", "Myobs.Templates.Text.BRB", bg, cam);
			 b.Mic(-14.0);
		 },
		 [](QPainter &p, const QRectF &r) {
			 p.fillRect(r, QColor(72, 26, 46));
			 DrawBox(p, r, 0.12f, 0.08f, 0.76f, 0.76f, kCam);
			 DrawBox(p, r, 0.35f, 0.88f, 0.3f, 0.06f, kText);
		 }},
		{"Gaming",
		 [](Builder &b) {
			 const uint32_t bg = ABGR(16, 22, 34), c1 = ABGR(0, 220, 200), c2 = ABGR(160, 80, 255);
			 OBSSource cam = b.Webcam();
			 Builder::ShapeMask(cam, 0, c1, c2);
			 b.TitleScene("Myobs.Templates.Scene.StartingSoon", "Myobs.Templates.Text.StartingSoon", bg);
			 OBSScene game = b.Scene("Myobs.Templates.Scene.Gameplay");
			 b.Add(game, b.Game(), 0, 0, 1, 1);
			 b.Fill(game, cam, 0.79f, 0.6f, 0.19f, 0.338f);
			 OBSScene chat = b.Scene("Myobs.Templates.Scene.Chatting");
			 b.Add(chat, b.Background(bg), 0, 0, 1, 1);
			 b.Fill(chat, cam, 0.3f, 0.12f, 0.4f, 0.711f);
			 b.TitleScene("Myobs.Templates.Scene.BRB", "Myobs.Templates.Text.BRB", bg);
			 b.Mic(-14.0);
		 },
		 [](QPainter &p, const QRectF &r) {
			 p.fillRect(r, kGame.darker(150));
			 DrawBox(p, r, 0.0f, 0.0f, 1.0f, 1.0f, kGame);
			 DrawBox(p, r, 0.79f, 0.6f, 0.19f, 0.338f, kCam, true);
		 }},
		{"Podcast",
		 [](Builder &b) {
			 const uint32_t bg = ABGR(24, 24, 28);
			 OBSSource cam = b.Webcam();
			 Builder::Look(cam, 1, 50.0);
			 Builder::Filter(cam, "myobs_enhance_filter", "Myobs.Templates.Filter.Enhance", nullptr);
			 OBSScene host = b.Scene("Myobs.Templates.Scene.Host");
			 b.Fill(host, cam, 0, 0, 1, 1);
			 /* lower third */
			 b.Add(host, b.Color("Myobs.Templates.LowerThird", ABGR(0, 0, 0, 170), 0.4f, 0.11f), 0.05f, 0.8f, 0.4f, 0.11f);
			 b.AddCentered(host, b.Text("Myobs.Templates.Title", T("Myobs.Templates.Text.ShowName"), 48), 0.25f,
				       0.855f);
			 OBSScene split = b.Scene("Myobs.Templates.Scene.HostScreen");
			 b.Add(split, b.Background(bg), 0, 0, 1, 1);
			 b.Add(split, b.Screen(), 0.02f, 0.14f, 0.62f, 0.72f);
			 b.Fill(split, cam, 0.66f, 0.27f, 0.32f, 0.46f);
			 b.TitleScene("Myobs.Templates.Scene.Break", "Myobs.Templates.Text.Break", bg);
			 b.Mic(-16.0);
		 },
		 [](QPainter &p, const QRectF &r) {
			 DrawBox(p, r, 0, 0, 1, 1, kCam);
			 DrawBox(p, r, 0.05f, 0.8f, 0.4f, 0.11f, QColor(0, 0, 0, 170));
			 DrawBox(p, r, 0.08f, 0.83f, 0.25f, 0.05f, kText);
		 }},
		{"Tutorial",
		 [](Builder &b) {
			 OBSSource cam = b.Webcam();
			 Builder::ShapeMask(cam, 1, ABGR(255, 255, 255), ABGR(255, 255, 255));
			 Builder::Filter(cam, "myobs_keylight_filter", "Myobs.Templates.Filter.KeyLight", nullptr);
			 OBSScene both = b.Scene("Myobs.Templates.Scene.ScreenCamera");
			 b.Add(both, b.Screen(), 0, 0, 1, 1);
			 b.Add(both, cam, 0.76f, 0.75f, 0.22f, 0.22f);
			 OBSScene screen = b.Scene("Myobs.Templates.Scene.Screen");
			 b.Add(screen, b.Screen(), 0, 0, 1, 1);
			 OBSScene camera = b.Scene("Myobs.Templates.Scene.Camera");
			 b.Fill(camera, cam, 0, 0, 1, 1);
			 b.Mic(-16.0);
		 },
		 [](QPainter &p, const QRectF &r) {
			 DrawBox(p, r, 0, 0, 1, 1, kScreen);
			 DrawBox(p, r, 0.76f, 0.75f, 0.22f, 0.22f, kCam);
		 }},
	};
}

QIcon PreviewIcon(const Template &t)
{
	QPixmap pm(192, 108);
	pm.fill(QColor(30, 30, 36));
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	t.preview(p, QRectF(0, 0, 192, 108));
	return QIcon(pm);
}

void FillDevices(QComboBox *combo, const char *sourceId, const char *prop)
{
	combo->addItem(T("Myobs.QuickStart.None"), QString());
	obs_properties_t *props = obs_get_source_properties(sourceId);
	if (!props)
		return;
	obs_property_t *p = obs_properties_get(props, prop);
	for (size_t i = 0; p && i < obs_property_list_item_count(p); i++) {
		const char *id = obs_property_list_item_string(p, i);
		if (!id || !*id || obs_property_list_item_disabled(p, i))
			continue;
		combo->addItem(QString::fromUtf8(obs_property_list_item_name(p, i)), QString::fromUtf8(id));
	}
	obs_properties_destroy(props);
	if (combo->count() > 1)
		combo->setCurrentIndex(1);
}

bool CreateFromTemplate(OBSBasic *main, const Template &t, const QString &name, const QString &webcamId,
			const QString &screenId)
{
	QString defaultScene = QTStr("Basic.Scene");
	if (!MyobsBridge::NewSceneCollection(main, name))
		return false;

	Builder b;
	b.webcamId = webcamId;
	b.screenId = screenId;
	t.build(b);

	/* new scenes are inserted after the selected one, so put them in template order */
	QListWidget *list = MyobsBridge::ui(main)->scenes;
	for (int i = 0; i < (int)b.scenes.size(); i++) {
		QString sceneName = obs_source_get_name(obs_scene_get_source(b.scenes[i]));
		for (int r = 0; r < list->count(); r++) {
			if (list->item(r)->text() == sceneName) {
				if (r != i)
					list->insertItem(i, list->takeItem(r));
				break;
			}
		}
	}
	/* first "live" scene: the one after "Starting Soon" if there is one */
	if (!b.scenes.empty()) {
		QString first = obs_source_get_name(obs_scene_get_source(b.scenes[0]));
		size_t pick = b.scenes.size() > 1 && first.startsWith(T("Myobs.Templates.Scene.StartingSoon")) ? 1 : 0;
		obs_frontend_set_current_scene(obs_scene_get_source(b.scenes[pick]));
	}

	/* drop the empty default scene of the new collection */
	OBSSourceAutoRelease def = obs_get_source_by_name(defaultScene.toUtf8().constData());
	if (def && obs_source_is_scene(def)) {
		bool empty = true;
		obs_scene_enum_items(
			obs_scene_from_source(def),
			[](obs_scene_t *, obs_sceneitem_t *, void *p) { return *static_cast<bool *>(p) = false; }, &empty);
		if (empty)
			obs_source_remove(def);
	}
	obs_frontend_save();
	blog(LOG_INFO, "[myobs] scene collection '%s' created from template %s (%zu scenes)", name.toUtf8().constData(),
	     t.id, b.scenes.size());
	return true;
}

class TemplateGallery : public QDialog {
public:
	TemplateGallery(OBSBasic *main) : QDialog(main), main(main), templates(Templates())
	{
		setObjectName("myobsTemplates");
		setWindowTitle(T("Myobs.Templates.Title"));
		setMinimumWidth(900);
		auto *layout = new QVBoxLayout(this);

		list = new QListWidget(this);
		list->setViewMode(QListView::IconMode);
		list->setIconSize(QSize(192, 108));
		list->setGridSize(QSize(212, 150));
		list->setMovement(QListView::Static);
		list->setResizeMode(QListView::Adjust);
		list->setWordWrap(true);
		list->setMinimumHeight(170);
		for (const Template &t : templates) {
			auto *item = new QListWidgetItem(PreviewIcon(t), T((string("Myobs.Templates.") + t.id).c_str()));
			item->setData(Qt::UserRole, QString(t.id));
			list->addItem(item);
		}
		layout->addWidget(list);

		desc = new QLabel(this);
		desc->setWordWrap(true);
		desc->setMinimumHeight(48);
		layout->addWidget(desc);

		auto *form = new QFormLayout();
		nameEdit = new QLineEdit(this);
		nameEdit->setObjectName("myobsTemplateName");
		webcam = new QComboBox(this);
		FillDevices(webcam, "dshow_input", "video_device_id");
		screen = new QComboBox(this);
		FillDevices(screen, "monitor_capture", "monitor_id");
		form->addRow(T("Myobs.Templates.Name"), nameEdit);
		form->addRow(T("Myobs.QuickStart.Webcam"), webcam);
		form->addRow(T("Myobs.QuickStart.Screen"), screen);
		layout->addLayout(form);

		filtersNote = new QLabel(this);
		filtersNote->setWordWrap(true);
		filtersNote->setStyleSheet("color: #999;");
		if (!HasType("myobs_shape_filter"))
			filtersNote->setText(T("Myobs.Templates.NoFilters"));
		layout->addWidget(filtersNote);

		auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
		create = buttons->addButton(T("Myobs.Templates.Create"), QDialogButtonBox::AcceptRole);
		create->setObjectName("myobsTemplateCreate");
		layout->addWidget(buttons);
		connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
		connect(create, &QPushButton::clicked, this, [this]() { Create(); });
		connect(list, &QListWidget::currentRowChanged, this, [this](int row) { Select(row); });
		connect(list, &QListWidget::itemDoubleClicked, this, [this]() { Create(); });
		list->setCurrentRow(0);
	}

private:
	OBSBasic *main;
	vector<Template> templates;
	QListWidget *list;
	QLabel *desc, *filtersNote;
	QLineEdit *nameEdit;
	QComboBox *webcam, *screen;
	QPushButton *create;

	void Select(int row)
	{
		if (row < 0 || row >= (int)templates.size())
			return;
		string key = string("Myobs.Templates.") + templates[row].id;
		desc->setText(T((key + ".Desc").c_str()));
		/* suggest a free collection name */
		QString base = T(key.c_str()), name = base;
		for (int i = 2; MyobsBridge::HasSceneCollection(main, name.toStdString()); i++)
			name = QString("%1 %2").arg(base).arg(i);
		nameEdit->setText(name);
	}

	void Create()
	{
		int row = list->currentRow();
		QString name = nameEdit->text().trimmed();
		if (row < 0 || name.isEmpty())
			return;
		if (MyobsBridge::HasSceneCollection(main, name.toStdString())) {
			OBSMessageBox::warning(this, T("Myobs.Templates.Title"), QTStr("NameExists.Text"));
			return;
		}
		QString cam = webcam->currentData().toString(), scr = screen->currentData().toString();
		const Template t = templates[row];
		accept();
		if (CreateFromTemplate(main, t, name, cam, scr))
			Notify(main, T("Myobs.Templates.Done").arg(name));
		else
			Notify(main, T("Myobs.Templates.Failed"), true);
	}
};

} // namespace

void ShowTemplateGallery(OBSBasic *main)
{
	auto *dlg = new TemplateGallery(main);
	dlg->setAttribute(Qt::WA_DeleteOnClose);
	dlg->show();
}

void InitTemplates(OBSBasic *main)
{
	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	QAction *a = new QAction(T("Myobs.Templates.Menu"), main);
	a->setObjectName("myobsNewFromTemplate");
	QList<QAction *> actions = ui->sceneCollectionMenu->actions();
	int idx = actions.indexOf(ui->actionNewSceneCollection);
	if (idx >= 0 && idx + 1 < actions.size())
		ui->sceneCollectionMenu->insertAction(actions[idx + 1], a);
	else
		ui->sceneCollectionMenu->addAction(a);
	QObject::connect(a, &QAction::triggered, main, [main]() { ShowTemplateGallery(main); });
}

} // namespace myobs
