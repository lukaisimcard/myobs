/* myobs: Compact Stats strip at the top of the Health dock: fps, render time, dropped (network)
 * and lagged (rendering) frames, encoder skipped frames, stream bitrate, recording write speed
 * and free disk. One second updates, colors turn yellow/red when something goes wrong.
 * Right click the strip to hide it (View again: right click the Health dock title > Stats). */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>
#include <util/platform.h>

#include <QBoxLayout>
#include <QContextMenuEvent>
#include <QGridLayout>
#include <QLabel>
#include <QMenu>
#include <QPointer>
#include <QTextDocument>
#include <QTimer>

using namespace std;

namespace myobs {

namespace {

config_t *Cfg()
{
	return App()->GetUserConfig();
}

struct Delta {
	uint64_t a = 0, b = 0;
	bool init = false;
	/* returns per-second change of a and b since last call */
	pair<double, double> Step(uint64_t na, uint64_t nb, double secs)
	{
		pair<double, double> r{0, 0};
		if (init && secs > 0 && na >= a && nb >= b)
			r = {(na - a) / secs, (nb - b) / secs};
		a = na;
		b = nb;
		init = true;
		return r;
	}
};

class CompactStats : public QFrame {
	OBSBasic *main;
	QLabel *cells[8];
	QTimer timer;
	uint64_t lastTime = 0;
	Delta lagged, skipped, dropped, streamBytes, recBytes;

	QLabel *Cell(QGridLayout *g, int i)
	{
		auto *l = new QLabel;
		l->setTextFormat(Qt::RichText);
		QFont f = l->font();
		f.setPointSizeF(f.pointSizeF() * 0.9);
		l->setFont(f);
		g->addWidget(l, i / 2, i % 2);
		return l;
	}

	static QString Put(const char *label, const QString &value, int level)
	{
		static const char *colors[] = {"#3cc864", "#e0b030", "#e05050", "#909090"};
		return QString("<span style='color:gray'>%1</span> <b style='color:%2'>%3</b>")
			.arg(T(label).toHtmlEscaped(), colors[level], value.toHtmlEscaped());
	}

public:
	CompactStats(OBSBasic *main_, QWidget *parent) : QFrame(parent), main(main_)
	{
		setObjectName("myobsCompactStats");
		setStyleSheet("#myobsCompactStats { background: transparent; border: 1px solid rgba(128,128,128,60); border-radius: 6px; }");
		auto *g = new QGridLayout(this);
		g->setContentsMargins(6, 4, 6, 4);
		g->setHorizontalSpacing(12);
		g->setVerticalSpacing(2);
		for (int i = 0; i < 8; i++)
			cells[i] = Cell(g, i);
		timer.setInterval(1000);
		connect(&timer, &QTimer::timeout, this, [this]() {
			if (isVisible()) /* the Health dock is often closed: no rich text work then */
				Update();
		});
		timer.start();
		Update();
	}

	void showEvent(QShowEvent *e) override
	{
		QFrame::showEvent(e);
		Update();
	}

	void contextMenuEvent(QContextMenuEvent *e) override
	{
		QMenu m(this);
		m.addAction(T("Myobs.Stats.Hide"), this, [this]() {
			config_set_bool(Cfg(), "myobs", "CompactStatsHidden", true);
			config_save_safe(Cfg(), "tmp", nullptr);
			hide();
		});
		m.exec(e->globalPos());
	}

	void Update()
	{
		uint64_t now = os_gettime_ns();
		double secs = lastTime ? (now - lastTime) / 1e9 : 0.0;
		lastTime = now;

		/* fps and render time */
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		double target = ovi.fps_den ? (double)ovi.fps_num / ovi.fps_den : 0.0;
		double fps = obs_get_active_fps();
		double renderMs = obs_get_average_frame_time_ns() / 1e6;
		double budget = target > 0 ? 1000.0 / target : 1000.0;
		cells[0]->setText(Put("Myobs.Stats.Fps", QString::number(fps, 'f', 1), fps < target * 0.95 ? 2 : 0));
		cells[1]->setText(Put("Myobs.Stats.Render", QString::number(renderMs, 'f', 1) + " ms",
				      renderMs > budget ? 2 : renderMs > budget * 0.7 ? 1 : 0));

		/* rendering lag: frames that missed their slot */
		auto lag = lagged.Step(obs_get_lagged_frames(), obs_get_total_frames(), secs);
		uint32_t lagTotal = obs_get_lagged_frames();
		double lagPct = obs_get_total_frames() ? 100.0 * lagTotal / obs_get_total_frames() : 0.0;
		cells[2]->setText(Put("Myobs.Stats.Lagged", QString("%1 (%2%)").arg(lagTotal).arg(lagPct, 0, 'f', 1),
				      lag.first > 0 ? 2 : lagTotal ? 1 : 0));

		/* encoder overload: frames the encoder had to skip */
		video_t *video = obs_get_video();
		uint32_t skipTotal = video_output_get_skipped_frames(video);
		uint32_t videoTotal = video_output_get_total_frames(video);
		auto skip = skipped.Step(skipTotal, videoTotal, secs);
		bool encoding = obs_frontend_streaming_active() || obs_frontend_recording_active() ||
				obs_frontend_replay_buffer_active() || obs_frontend_virtualcam_active();
		double skipPct = skip.second > 0 ? 100.0 * skip.first / skip.second : 0.0;
		cells[3]->setText(Put("Myobs.Stats.Encoder",
				      encoding ? QString(T("Myobs.Stats.Skipped")).arg(skipPct, 0, 'f', 1)
					       : T("Myobs.Stats.Idle"),
				      !encoding ? 3 : skipPct > 5 ? 2 : skipPct > 0 ? 1 : 0));

		/* stream: dropped frames and bitrate */
		OBSOutputAutoRelease stream = obs_frontend_get_streaming_output();
		if (stream && obs_output_active(stream)) {
			int d = obs_output_get_frames_dropped(stream), t = obs_output_get_total_frames(stream);
			auto dd = dropped.Step((uint64_t)max(d, 0), (uint64_t)max(t, 0), secs);
			double pct = t > 0 ? 100.0 * d / t : 0.0;
			cells[4]->setText(Put("Myobs.Stats.Dropped", QString("%1 (%2%)").arg(d).arg(pct, 0, 'f', 1),
					      dd.first > 0 ? 2 : d ? 1 : 0));
			auto bytes = streamBytes.Step(obs_output_get_total_bytes(stream), 0, secs);
			int kbps = (int)(bytes.first * 8 / 1000);
			cells[5]->setText(Put("Myobs.Stats.Bitrate", QString("%1 kb/s").arg(kbps), kbps == 0 ? 2 : 0));
		} else {
			dropped = Delta();
			streamBytes = Delta();
			cells[4]->setText(Put("Myobs.Stats.Dropped", "-", 3));
			cells[5]->setText(Put("Myobs.Stats.Bitrate", T("Myobs.Stats.NotLive"), 3));
		}

		/* recording: write speed and free space */
		OBSOutputAutoRelease rec = obs_frontend_get_recording_output();
		char *path = obs_frontend_get_current_record_output_path();
		uint64_t freeBytes = path ? os_get_free_disk_space(path) : 0;
		bfree(path);
		if (rec && obs_output_active(rec)) {
			auto bytes = recBytes.Step(obs_output_get_total_bytes(rec), 0, secs);
			cells[6]->setText(Put("Myobs.Stats.Disk", QString("%1 MB/s").arg(bytes.first / 1e6, 0, 'f', 1), 0));
		} else {
			recBytes = Delta();
			cells[6]->setText(Put("Myobs.Stats.Disk", T("Myobs.Stats.NotRecording"), 3));
		}
		double gb = freeBytes / (1024.0 * 1024.0 * 1024.0);
		cells[7]->setText(Put("Myobs.Stats.Free", QString("%1 GB").arg(gb, 0, 'f', 1), gb < 5 ? 2 : gb < 20 ? 1 : 0));
	}

	QString Summary()
	{
		QStringList parts;
		for (QLabel *l : cells) {
			QTextDocument d;
			d.setHtml(l->text());
			parts << d.toPlainText();
		}
		return parts.join(" | ");
	}
};

QPointer<CompactStats> statsInstance;

/* the Health dock is built by another file: add the strip once its layout exists */
void Attach(OBSBasic *main)
{
	if (statsInstance)
		return;
	auto *dock = main->findChild<QDockWidget *>("myobsHealthDock");
	auto *box = dock && dock->widget() ? qobject_cast<QBoxLayout *>(dock->widget()->layout()) : nullptr;
	if (!box) {
		QTimer::singleShot(1000, main, [main]() { Attach(main); });
		return;
	}
	statsInstance = new CompactStats(main, dock->widget());
	box->insertWidget(0, statsInstance);
	if (config_get_bool(Cfg(), "myobs", "CompactStatsHidden"))
		statsInstance->hide();

	/* a way back: Stats in the Health dock's title bar menu */
	dock->setContextMenuPolicy(Qt::CustomContextMenu);
	QObject::connect(dock, &QWidget::customContextMenuRequested, dock, [dock](const QPoint &p) {
		QMenu m(dock);
		QAction *a = m.addAction(T("Myobs.Stats.Show"));
		a->setCheckable(true);
		a->setChecked(statsInstance && statsInstance->isVisible());
		QObject::connect(a, &QAction::toggled, dock, [](bool on) {
			config_set_bool(Cfg(), "myobs", "CompactStatsHidden", !on);
			config_save_safe(Cfg(), "tmp", nullptr);
			if (statsInstance)
				statsInstance->setVisible(on);
		});
		m.exec(dock->mapToGlobal(p));
	});
}

} // namespace

void InitCompactStats(OBSBasic *main)
{
	QTimer::singleShot(0, main, [main]() { Attach(main); });
}

void StatsTest(const QString &)
{
	if (statsInstance) {
		statsInstance->Update();
		blog(LOG_INFO, "[myobs] uitest stats: %s", statsInstance->Summary().toUtf8().constData());
	}
}

} // namespace myobs
