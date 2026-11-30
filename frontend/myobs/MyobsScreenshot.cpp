/* myobs: Better Screenshot. Tools > Screenshot, plus hotkeys. Takes a picture of the Program
 * output (everything, including downstream keyers) or of the selected source at its own size,
 * optionally lets you drag a rectangle to keep only part of it, saves a PNG next to your
 * recordings, copies it to the clipboard and shows a small note with an "Open folder" button. */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>
#include <util/platform.h>

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QTimer>
#include <QUrl>

using namespace std;

namespace myobs {

namespace {

/* renders the program (source == nullptr) or one source into an image, on the UI thread */
QImage Capture(obs_source_t *source)
{
	uint32_t cx, cy;
	if (source) {
		cx = obs_source_get_width(source);
		cy = obs_source_get_height(source);
	} else {
		obs_video_info ovi;
		if (!obs_get_video_info(&ovi))
			return {};
		cx = ovi.base_width;
		cy = ovi.base_height;
	}
	if (!cx || !cy)
		return {};

	QImage img;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	gs_stagesurf_t *stage = gs_stagesurface_create(cx, cy, GS_BGRA);
	if (gs_texrender_begin(tr, cx, cy)) {
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		if (source)
			obs_source_video_render(source);
		else
			obs_render_main_texture();
		gs_blend_state_pop();
		gs_texrender_end(tr);
		gs_stage_texture(stage, gs_texrender_get_texture(tr));
		uint8_t *data;
		uint32_t linesize;
		if (gs_stagesurface_map(stage, &data, &linesize)) {
			img = QImage(cx, cy, QImage::Format_ARGB32);
			for (uint32_t y = 0; y < cy; y++)
				memcpy(img.scanLine(y), data + (size_t)y * linesize, cx * 4);
			gs_stagesurface_unmap(stage);
		}
	}
	gs_stagesurface_destroy(stage);
	gs_texrender_destroy(tr);
	obs_leave_graphics();
	if (!source)
		img = img.convertToFormat(QImage::Format_RGB32); /* program has no transparency */
	return img;
}

/* lets the user drag a rectangle over the picture; returns the rect in image pixels */
class RegionPicker : public QDialog {
	QImage img;
	QPixmap shown;
	double scale = 1.0;
	QPoint a, b;
	bool dragging = false;

public:
	QRect result;

	RegionPicker(const QImage &img_, QWidget *parent) : QDialog(parent), img(img_)
	{
		setObjectName("myobsShotRegion");
		setWindowTitle(T("Myobs.Shot.PickArea"));
		QScreen *scr = parent ? parent->screen() : QGuiApplication::primaryScreen();
		QSize avail = scr->availableGeometry().size() * 0.85;
		QSize sz = img.size().scaled(avail, Qt::KeepAspectRatio);
		if (sz.width() > img.width())
			sz = img.size();
		scale = (double)sz.width() / img.width();
		shown = QPixmap::fromImage(img.scaled(sz, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
		setFixedSize(sz);
		setCursor(Qt::CrossCursor);
	}

	void SetForTest(const QRect &r)
	{
		a = QPoint(int(r.left() * scale), int(r.top() * scale));
		b = QPoint(int((r.right() + 1) * scale), int((r.bottom() + 1) * scale));
		dragging = true;
		update();
	}

	QRect Sel() const { return QRect(a, b).normalized(); }

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.drawPixmap(0, 0, shown);
		QRect s = Sel();
		QRegion dim(rect());
		if (dragging || !s.isEmpty())
			dim = dim.subtracted(QRegion(s));
		p.setClipRegion(dim);
		p.fillRect(rect(), QColor(0, 0, 0, 140));
		p.setClipping(false);
		if (!s.isEmpty()) {
			p.setPen(QPen(QColor(80, 170, 255), 2));
			p.drawRect(s.adjusted(0, 0, -1, -1));
			QString size = QString("%1 x %2").arg(int(s.width() / scale)).arg(int(s.height() / scale));
			p.setPen(Qt::white);
			p.drawText(s.topLeft() + QPoint(4, -6), size);
		} else {
			p.setPen(Qt::white);
			p.drawText(rect(), Qt::AlignCenter, T("Myobs.Shot.DragHint"));
		}
	}
	void mousePressEvent(QMouseEvent *e) override
	{
		a = b = e->position().toPoint();
		dragging = true;
		update();
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (dragging) {
			b = e->position().toPoint();
			update();
		}
	}
	void mouseReleaseEvent(QMouseEvent *e) override
	{
		b = e->position().toPoint();
		dragging = false;
		QRect s = Sel();
		if (s.width() < 4 || s.height() < 4) {
			update();
			return;
		}
		result = QRect(int(s.left() / scale), int(s.top() / scale), int(s.width() / scale),
			       int(s.height() / scale))
				 .intersected(img.rect());
		accept();
	}
};

/* a small note at the bottom right of the main window with an Open folder button */
QPointer<QWidget> toast;

void ShowToast(OBSBasic *main, const QString &path, const QImage &img)
{
	if (toast)
		toast->deleteLater();
	auto *w = new QFrame(main);
	toast = w;
	w->setObjectName("myobsShotToast");
	w->setStyleSheet("#myobsShotToast { background: rgba(30, 32, 38, 240); border: 1px solid #4a90d9; "
			 "border-radius: 6px; } QLabel { color: white; background: transparent; }");
	auto *h = new QHBoxLayout(w);
	h->setContentsMargins(8, 8, 8, 8);
	auto *thumb = new QLabel;
	thumb->setPixmap(QPixmap::fromImage(img.scaled(96, 54, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
	h->addWidget(thumb);
	auto *text = new QLabel(QString(T("Myobs.Shot.Saved")).arg(QFileInfo(path).fileName()));
	text->setWordWrap(true);
	text->setMaximumWidth(260);
	h->addWidget(text, 1);
	auto *open = new QPushButton(T("Myobs.Shot.OpenFolder"));
	open->setObjectName("myobsShotOpenFolder");
	h->addWidget(open);
	QObject::connect(open, &QPushButton::clicked, w, [path, w]() {
#ifdef _WIN32
		QProcess::startDetached("explorer.exe", {"/select,", QDir::toNativeSeparators(path)});
#else
		QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
#endif
		w->deleteLater();
	});
	w->adjustSize();
	QWidget *central = main->centralWidget();
	QPoint br = central ? central->mapTo(main, central->rect().bottomRight()) : main->rect().bottomRight();
	w->move(br - QPoint(w->width() + 12, w->height() + 12));
	w->show();
	w->raise();
	QTimer::singleShot(7000, w, [w]() { w->deleteLater(); });
}

QString lastShot;

QString Save(OBSBasic *main, const QImage &img, const QString &what)
{
	char *dir = obs_frontend_get_current_record_output_path();
	QString folder = dir && *dir ? QString::fromUtf8(dir) : QDir::homePath();
	bfree(dir);
	QString base = QString("Screenshot %1 %2").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd hh-mm-ss"), what);
	base.replace(QRegularExpression("[\\\\/:*?\"<>|]"), "_");
	QString path = QDir(folder).filePath(base + ".png");
	for (int i = 2; QFile::exists(path); i++)
		path = QDir(folder).filePath(QString("%1 (%2).png").arg(base).arg(i));
	if (!img.save(path, "PNG")) {
		Notify(main, QString(T("Myobs.Shot.Failed")).arg(path), true);
		return {};
	}
	QGuiApplication::clipboard()->setImage(img);
	blog(LOG_INFO, "[myobs] screenshot saved: %s (%dx%d)", path.toUtf8().constData(), img.width(), img.height());
	lastShot = path;
	ShowToast(main, path, img);
	return path;
}

/* source == nullptr: program. pick: ask for a region. testRect: region without asking. */
QString Shoot(OBSBasic *main, OBSSource source, bool pick, QRect testRect = {})
{
	QImage img = Capture(source);
	if (img.isNull()) {
		Notify(main, T("Myobs.Shot.Nothing"), true);
		return {};
	}
	if (pick || !testRect.isEmpty()) {
		RegionPicker picker(img, main);
		if (!testRect.isEmpty()) {
			picker.show();
			picker.SetForTest(testRect);
			QString out = qEnvironmentVariable("MYOBS_UITEST_OUT", ".");
			QApplication::processEvents();
			picker.grab().save(out + "/shot_picker.png");
			picker.result = testRect.intersected(img.rect());
			picker.hide();
		} else if (picker.exec() != QDialog::Accepted) {
			return {};
		}
		if (picker.result.isEmpty())
			return {};
		img = img.copy(picker.result);
	}
	return Save(main, img, source ? QString::fromUtf8(obs_source_get_name(source)) : T("Myobs.Shot.Program"));
}

OBSSource SelectedSource(OBSBasic *)
{
	OBSSourceAutoRelease sc = obs_frontend_preview_program_mode_active() ? obs_frontend_get_current_preview_scene()
									      : obs_frontend_get_current_scene();
	OBSSource found;
	obs_scene_enum_items(
		obs_scene_from_source(sc),
		[](obs_scene_t *, obs_sceneitem_t *item, void *p) {
			if (obs_sceneitem_selected(item)) {
				*static_cast<OBSSource *>(p) = obs_sceneitem_get_source(item);
				return false;
			}
			return true;
		},
		&found);
	return found;
}

void ShootSelected(OBSBasic *main, bool pick)
{
	OBSSource s = SelectedSource(main);
	if (!s) {
		Notify(main, T("Myobs.Shot.NoSource"), true);
		return;
	}
	Shoot(main, s, pick);
}

struct HotkeyDef {
	const char *name, *label;
	function<void(OBSBasic *)> fn;
};

vector<HotkeyDef> hotkeyDefs;
vector<obs_hotkey_id> hotkeyIds;

} // namespace

QImage CaptureImage(obs_source_t *source)
{
	return Capture(source);
}

void InitBetterScreenshot(OBSBasic *main)
{
	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	QMenu *menu = new QMenu(T("Myobs.Shot.Menu"), main);
	menu->setObjectName("myobsShotMenu");
	menu->addAction(T("Myobs.Shot.Program"), main, [main]() { Shoot(main, nullptr, false); });
	menu->addAction(T("Myobs.Shot.ProgramArea"), main, [main]() { Shoot(main, nullptr, true); });
	menu->addSeparator();
	menu->addAction(T("Myobs.Shot.Source"), main, [main]() { ShootSelected(main, false); });
	menu->addAction(T("Myobs.Shot.SourceArea"), main, [main]() { ShootSelected(main, true); });
	ui->menuTools->insertMenu(ui->autoConfigure, menu);

	hotkeyDefs = {
		{"myobs_shot_program", "Myobs.Shot.HotkeyProgram", [](OBSBasic *m) { Shoot(m, nullptr, false); }},
		{"myobs_shot_program_area", "Myobs.Shot.HotkeyProgramArea", [](OBSBasic *m) { Shoot(m, nullptr, true); }},
		{"myobs_shot_source", "Myobs.Shot.HotkeySource", [](OBSBasic *m) { ShootSelected(m, false); }},
		{"myobs_shot_source_area", "Myobs.Shot.HotkeySourceArea", [](OBSBasic *m) { ShootSelected(m, true); }},
	};
	for (size_t i = 0; i < hotkeyDefs.size(); i++) {
		obs_hotkey_id id = obs_hotkey_register_frontend(
			hotkeyDefs[i].name, T(hotkeyDefs[i].label).toUtf8().constData(),
			[](void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
				if (!pressed)
					return;
				size_t idx = (size_t)(uintptr_t)data;
				QMetaObject::invokeMethod(App()->GetMainWindow(), [idx]() {
					hotkeyDefs[idx].fn(static_cast<OBSBasic *>(App()->GetMainWindow()));
				});
			},
			(void *)(uintptr_t)i);
		hotkeyIds.push_back(id);
	}
	/* hotkey bindings live in the profile; load ours from the same place OBS keeps them */
	config_t *profile = main->Config();
	for (size_t i = 0; i < hotkeyIds.size(); i++) {
		const char *json = config_get_string(profile, "Hotkeys", hotkeyDefs[i].name);
		if (!json)
			continue;
		OBSDataAutoRelease d = obs_data_create_from_json(json);
		OBSDataArrayAutoRelease arr = obs_data_get_array(d, "bindings");
		obs_hotkey_load(hotkeyIds[i], arr);
	}
	obs_frontend_add_save_callback(
		[](obs_data_t *, bool saving, void *) {
			if (!saving)
				return;
			auto *m = static_cast<OBSBasic *>(App()->GetMainWindow());
			for (size_t i = 0; i < hotkeyIds.size(); i++) {
				OBSDataArrayAutoRelease arr = obs_hotkey_save(hotkeyIds[i]);
				OBSDataAutoRelease d = obs_data_create();
				obs_data_set_array(d, "bindings", arr);
				config_set_string(m->Config(), "Hotkeys", hotkeyDefs[i].name, obs_data_get_json(d));
			}
		},
		nullptr);
}

/* test hook: program | source:<name> | region:XxYxWxH (program) ; file moved to MYOBS_UITEST_OUT */
void ShotTest(OBSBasic *main, const QString &arg)
{
	QString cmd = arg.section(':', 0, 0), v = arg.section(':', 1);
	QString path;
	if (cmd == "program") {
		path = Shoot(main, nullptr, false);
	} else if (cmd == "source") {
		OBSSourceAutoRelease s = obs_get_source_by_name(v.toUtf8().constData());
		path = Shoot(main, s.Get(), false);
	} else if (cmd == "region") {
		QStringList n = v.split('x');
		path = Shoot(main, nullptr, false, QRect(n.value(0).toInt(), n.value(1).toInt(), n.value(2).toInt(),
							 n.value(3).toInt()));
	}
	QImage clip = QGuiApplication::clipboard()->image();
	blog(LOG_INFO, "[myobs] uitest shot %s: %s, clipboard %dx%d", cmd.toUtf8().constData(),
	     path.isEmpty() ? "(none)" : path.toUtf8().constData(), clip.width(), clip.height());
	if (!path.isEmpty()) {
		QString out = qEnvironmentVariable("MYOBS_UITEST_OUT", ".") + "/shot_" + cmd + ".png";
		QFile::remove(out);
		QFile::copy(path, out);
		QFile::remove(path);
	}
}

} // namespace myobs
