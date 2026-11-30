/* myobs: Quick Start wizard (first run and Tools > Quick Start...).
 * Pick Stream / Record / Virtual camera, picks the hardware encoder, asks for screen, webcam and
 * microphone, then builds a starter scene with noise suppression on the mic. */
#include "Myobs.hpp"

#include <qt-wrappers.hpp>

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <algorithm>

using namespace std;

namespace myobs {

enum class Mode { Stream, Record, VirtualCam };

static void FillDevices(QComboBox *combo, const char *sourceId, const char *prop, bool allowNone, bool skipDefault)
{
	if (allowNone)
		combo->addItem(T("Myobs.QuickStart.None"), QString());
	obs_properties_t *props = obs_get_source_properties(sourceId);
	if (!props)
		return;
	obs_property_t *p = obs_properties_get(props, prop);
	size_t count = p ? obs_property_list_item_count(p) : 0;
	for (size_t i = 0; i < count; i++) {
		const char *id = obs_property_list_item_string(p, i);
		const char *name = obs_property_list_item_name(p, i);
		if (!id || !*id || obs_property_list_item_disabled(p, i))
			continue;
		if (skipDefault && strcmp(id, "default") == 0)
			continue;
		combo->addItem(QString::fromUtf8(name), QString::fromUtf8(id));
	}
	obs_properties_destroy(props);
	if (allowNone && combo->count() > 1)
		combo->setCurrentIndex(1);
}

static QString UniqueSourceName(const QString &base)
{
	QString name = base;
	for (int i = 2;; i++) {
		OBSSourceAutoRelease existing = obs_get_source_by_name(name.toUtf8().constData());
		if (!existing)
			return name;
		name = QString("%1 %2").arg(base).arg(i);
	}
}

/* fit a scene item into a box, keeping its aspect ratio, whatever size the source turns out to be */
static void PlaceInBox(obs_sceneitem_t *item, float x, float y, float w, float h)
{
	vec2 pos, bounds;
	vec2_set(&pos, x, y);
	vec2_set(&bounds, w, h);
	obs_sceneitem_set_alignment(item, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);
	obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
	obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
	obs_sceneitem_set_bounds(item, &bounds);
	obs_sceneitem_set_pos(item, &pos);
}

static void AddNoiseSuppression(obs_source_t *mic)
{
	const char *name = "Noise Suppression";
	OBSSourceAutoRelease existing = obs_source_get_filter_by_name(mic, name);
	if (existing)
		return;
	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_string(settings, "method", "rnnoise");
	OBSSourceAutoRelease filter = obs_source_create("noise_suppress_filter_v2", name, settings, nullptr);
	if (filter)
		obs_source_filter_add(mic, filter);
}

class QuickStart : public QDialog {
	OBSBasic *main;
	QStackedWidget *pages;
	QButtonGroup *modes;
	QComboBox *screen, *webcam, *mic;
	QCheckBox *noise;
	QLabel *summary;
	QPushButton *back, *next, *skip;
	QString hw;

public:
	QuickStart(OBSBasic *main_) : QDialog(main_), main(main_)
	{
		setObjectName("myobsQuickStart");
		setWindowTitle(T("Myobs.QuickStart.Title"));
		setMinimumWidth(560);
		hw = HardwareEncoder();

		auto *layout = new QVBoxLayout(this);
		pages = new QStackedWidget;
		layout->addWidget(pages);

		/* page 1: what for */
		auto *p1 = new QWidget;
		auto *l1 = new QVBoxLayout(p1);
		auto *title = new QLabel(T("Myobs.QuickStart.Welcome"));
		QFont tf = title->font();
		tf.setPointSizeF(tf.pointSizeF() * 1.6);
		tf.setBold(true);
		title->setFont(tf);
		l1->addWidget(title);
		l1->addWidget(new QLabel(T("Myobs.QuickStart.WhatFor")));
		modes = new QButtonGroup(this);
		auto addMode = [&](Mode m, const char *key) {
			auto *rb = new QRadioButton(T(key));
			QFont f = rb->font();
			f.setBold(true);
			rb->setFont(f);
			auto *desc = new QLabel(T((string(key) + ".Desc").c_str()));
			desc->setContentsMargins(24, 0, 0, 8);
			desc->setWordWrap(true);
			modes->addButton(rb, int(m));
			l1->addWidget(rb);
			l1->addWidget(desc);
		};
		addMode(Mode::Stream, "Myobs.QuickStart.Stream");
		addMode(Mode::Record, "Myobs.QuickStart.Record");
		addMode(Mode::VirtualCam, "Myobs.QuickStart.VirtualCam");
		modes->button(int(Mode::Stream))->setChecked(true);
		l1->addStretch();
		auto *full = new QPushButton(T("Myobs.QuickStart.FullWizard"));
		full->setFlat(true);
		full->setCursor(Qt::PointingHandCursor);
		connect(full, &QPushButton::clicked, this, [this]() {
			reject();
			QMetaObject::invokeMethod(main, [m = main]() { MyobsBridge::AutoConfigure(m); },
						  Qt::QueuedConnection);
		});
		l1->addWidget(full, 0, Qt::AlignLeft);
		pages->addWidget(p1);

		/* page 2: devices */
		auto *p2 = new QWidget;
		auto *l2 = new QVBoxLayout(p2);
		auto *t2 = new QLabel(T("Myobs.QuickStart.Devices"));
		t2->setFont(tf);
		l2->addWidget(t2);
		auto *form = new QFormLayout;
		screen = new QComboBox;
		webcam = new QComboBox;
		mic = new QComboBox;
		FillDevices(screen, "monitor_capture", "monitor_id", true, false);
		FillDevices(webcam, "dshow_input", "video_device_id", true, false);
		FillDevices(mic, "wasapi_input_capture", "device_id", true, false);
		form->addRow(T("Myobs.QuickStart.Screen"), screen);
		form->addRow(T("Myobs.QuickStart.Webcam"), webcam);
		form->addRow(T("Myobs.QuickStart.Mic"), mic);
		noise = new QCheckBox(T("Myobs.QuickStart.NoiseSuppression"));
		noise->setChecked(true);
		form->addRow(QString(), noise);
		auto *enc = new QLabel(hw.isEmpty() ? T("Myobs.QuickStart.EncoderSw")
						    : QString(T("Myobs.QuickStart.EncoderHw")).arg(HardwareEncoderLabel(hw)));
		enc->setWordWrap(true);
		form->addRow(T("Myobs.QuickStart.Encoder"), enc);
		l2->addLayout(form);
		l2->addStretch();
		pages->addWidget(p2);

		/* page 3: summary */
		auto *p3 = new QWidget;
		auto *l3 = new QVBoxLayout(p3);
		auto *t3 = new QLabel(T("Myobs.QuickStart.Ready"));
		t3->setFont(tf);
		l3->addWidget(t3);
		summary = new QLabel;
		summary->setWordWrap(true);
		summary->setTextFormat(Qt::RichText);
		l3->addWidget(summary);
		l3->addStretch();
		pages->addWidget(p3);

		/* buttons */
		auto *buttons = new QHBoxLayout;
		skip = new QPushButton(T("Myobs.QuickStart.Skip"));
		back = new QPushButton(T("Myobs.QuickStart.Back"));
		next = new QPushButton(T("Myobs.QuickStart.Next"));
		next->setObjectName("myobsNext");
		next->setDefault(true);
		buttons->addWidget(skip);
		buttons->addStretch();
		buttons->addWidget(back);
		buttons->addWidget(next);
		layout->addLayout(buttons);

		connect(skip, &QPushButton::clicked, this, &QDialog::reject);
		connect(back, &QPushButton::clicked, this, [this]() { Go(pages->currentIndex() - 1); });
		connect(next, &QPushButton::clicked, this, [this]() {
			if (pages->currentIndex() == pages->count() - 1)
				Finish();
			else
				Go(pages->currentIndex() + 1);
		});
		Go(0);
	}

private:
	Mode CurrentMode() const { return Mode(modes->checkedId()); }

	QString SceneName() const
	{
		QString base = T("Myobs.QuickStart.SceneName");
		QString name = base;
		for (int i = 2;; i++) {
			OBSSourceAutoRelease s = obs_get_source_by_name(name.toUtf8().constData());
			if (!s)
				return name;
			name = QString("%1 %2").arg(base).arg(i);
		}
	}

	void Go(int page)
	{
		page = std::clamp(page, 0, pages->count() - 1);
		pages->setCurrentIndex(page);
		back->setEnabled(page > 0);
		bool last = page == pages->count() - 1;
		next->setText(T(last ? "Myobs.QuickStart.Finish" : "Myobs.QuickStart.Next"));
		if (last) {
			QStringList items;
			items << QString(T("Myobs.QuickStart.Summary.Scene")).arg(SceneName().toHtmlEscaped());
			if (!hw.isEmpty())
				items << QString(T("Myobs.QuickStart.Summary.Encoder")).arg(HardwareEncoderLabel(hw));
			if (CurrentMode() == Mode::Stream)
				items << T("Myobs.QuickStart.Summary.Stream");
			else if (CurrentMode() == Mode::Record)
				items << T("Myobs.QuickStart.Summary.Record");
			else
				items << T("Myobs.QuickStart.Summary.VirtualCam");
			summary->setText(T("Myobs.QuickStart.Summary") + "<ul><li>" + items.join("</li><li>") +
					 "</li></ul><p>" + T("Myobs.QuickStart.Summary.Later") + "</p>");
		}
	}

	void BuildScene()
	{
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		float cx = float(ovi.base_width), cy = float(ovi.base_height);

		QString sceneName = SceneName();
		OBSSceneAutoRelease scene = obs_scene_create(sceneName.toUtf8().constData());

		QString screenId = screen->currentData().toString();
		if (!screenId.isEmpty()) {
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_string(s, "monitor_id", screenId.toUtf8().constData());
			OBSSourceAutoRelease src = obs_source_create(
				"monitor_capture", UniqueSourceName(T("Myobs.QuickStart.Screen")).toUtf8().constData(), s,
				nullptr);
			if (src)
				PlaceInBox(obs_scene_add(scene, src), 0, 0, cx, cy);
		}

		QString camId = webcam->currentData().toString();
		if (!camId.isEmpty()) {
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_string(s, "video_device_id", camId.toUtf8().constData());
			OBSSourceAutoRelease src = obs_source_create(
				"dshow_input", UniqueSourceName(T("Myobs.QuickStart.Webcam")).toUtf8().constData(), s,
				nullptr);
			if (src) {
				float w = cx * 0.28f, h = w * 9.0f / 16.0f, m = cy * 0.03f;
				/* webcam alone fills the screen, with a screen it sits bottom-right */
				if (screenId.isEmpty())
					PlaceInBox(obs_scene_add(scene, src), 0, 0, cx, cy);
				else
					PlaceInBox(obs_scene_add(scene, src), cx - w - m, cy - h - m, w, h);
			}
		}

		QString micId = mic->currentData().toString();
		if (!micId.isEmpty()) {
			/* reuse the global Mic/Aux source if there is one, so the mic is not heard twice */
			OBSSourceAutoRelease aux = obs_get_output_source(3);
			OBSSource micSource;
			if (aux && strcmp(obs_source_get_unversioned_id(aux), "wasapi_input_capture") == 0) {
				OBSDataAutoRelease s = obs_source_get_settings(aux);
				obs_data_set_string(s, "device_id", micId.toUtf8().constData());
				obs_source_update(aux, s);
				micSource = aux.Get();
			} else {
				OBSDataAutoRelease s = obs_data_create();
				obs_data_set_string(s, "device_id", micId.toUtf8().constData());
				OBSSourceAutoRelease src = obs_source_create(
					"wasapi_input_capture",
					UniqueSourceName(T("Myobs.QuickStart.Mic")).toUtf8().constData(), s, nullptr);
				if (src) {
					obs_scene_add(scene, src);
					micSource = src.Get();
				}
			}
			if (micSource && noise->isChecked())
				AddNoiseSuppression(micSource);
		}

		obs_frontend_set_current_scene(obs_scene_get_source(scene));
	}

	void Finish()
	{
		if (main->Active()) {
			OBSMessageBox::warning(this, T("Myobs.QuickStart.Title"), T("Myobs.QuickStart.Active"));
			return;
		}
		Mode mode = CurrentMode();

		if (!hw.isEmpty())
			UseHardwareEncoder(main, mode == Mode::Record);
		if (mode == Mode::Stream) {
			if (config_get_int(main->Config(), "SimpleOutput", "VBitrate") < 4500)
				config_set_int(main->Config(), "SimpleOutput", "VBitrate", 6000);
			ApplyOutputChanges(main);
		}

		BuildScene();
		obs_frontend_save();

		if (mode == Mode::Stream)
			ApplyLayout(main, "Streamer");
		else if (mode == Mode::Record)
			ApplyLayout(main, "Recorder");

		accept();
		Notify(main, T("Myobs.QuickStart.Done"));

		if (mode == Mode::Stream)
			QMetaObject::invokeMethod(
				main, [m = main]() { OpenSettingsPage(m, "Basic.Settings.Stream"); }, Qt::QueuedConnection);
		else if (mode == Mode::VirtualCam)
			obs_frontend_start_virtualcam();
	}
};

void ShowQuickStart(OBSBasic *main)
{
	if (main->Active()) {
		OBSMessageBox::warning(main, T("Myobs.QuickStart.Title"), T("Myobs.QuickStart.Active"));
		return;
	}
	QuickStart dlg(main);
	dlg.exec();
}

} // namespace myobs
