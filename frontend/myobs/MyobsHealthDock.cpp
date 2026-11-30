/* myobs: Health dock. Shows CPU, rendering, encoding, network and disk state in plain words,
 * with one-click fixes (hardware encoder, faster preset, lower bitrate). */
#include "Myobs.hpp"

#include <util/platform.h>

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <functional>

using namespace std;

namespace myobs {

enum class Level { Ok, Warn, Bad, Idle };

class HealthRow {
public:
	QLabel *dot;
	QLabel *text;
	QPushButton *fix;
	function<void()> fixAction;

	HealthRow(QVBoxLayout *parent)
	{
		auto *row = new QHBoxLayout;
		dot = new QLabel(QString::fromUtf8("\u25CF"));
		dot->setFixedWidth(16);
		dot->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
		text = new QLabel;
		text->setWordWrap(true);
		text->setTextInteractionFlags(Qt::TextSelectableByMouse);
		fix = new QPushButton;
		fix->setVisible(false);
		fix->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
		auto *col = new QVBoxLayout;
		col->setSpacing(4);
		col->addWidget(text);
		col->addWidget(fix, 0, Qt::AlignLeft);
		row->addWidget(dot, 0, Qt::AlignTop);
		row->addLayout(col, 1);
		parent->addLayout(row);
		QObject::connect(fix, &QPushButton::clicked, fix, [this]() {
			auto action = fixAction; /* Set() may replace fixAction while it runs */
			if (action)
				action();
		});
	}

	void Set(Level level, const QString &msg, const QString &fixText = {}, function<void()> action = {})
	{
		const char *color = level == Level::Ok ? "#3fb950" : level == Level::Warn ? "#d29922"
							   : level == Level::Bad  ? "#f85149"
										  : "#8b949e";
		/* refreshed every 2 s: restyle / relayout only what changed */
		if ((int)level != shownLevel) {
			shownLevel = (int)level;
			dot->setStyleSheet(QString("color: %1; font-size: 14px;").arg(color));
		}
		if (text->text() != msg)
			text->setText(msg);
		fixAction = std::move(action);
		fix->setVisible(!fixText.isEmpty() && bool(fixAction));
		if (fix->text() != fixText)
			fix->setText(fixText);
	}
	int shownLevel = -1;
};

class HealthWidget : public QFrame {
	OBSBasic *main;
	os_cpu_usage_info_t *cpu;
	QLabel *summary;
	HealthRow *cpuRow, *renderRow, *encodeRow, *netRow, *diskRow, *gameRow;
	QTimer timer;

	uint32_t lastLagged = 0, lastRendered = 0;
	uint32_t lastSkipped = 0, lastEncoded = 0;
	int lastDropped = 0, lastStreamTotal = 0;
	uint64_t lastRecBytes = 0;
	uint64_t lastTick = 0;
	double recBytesPerSec = 0.0;

public:
	HealthWidget(OBSBasic *main_, QWidget *parent) : QFrame(parent), main(main_)
	{
		cpu = os_cpu_usage_info_start();
		auto *layout = new QVBoxLayout(this);
		layout->setContentsMargins(8, 8, 8, 8);
		layout->setSpacing(10);
		summary = new QLabel;
		QFont f = summary->font();
		f.setBold(true);
		summary->setFont(f);
		layout->addWidget(summary);
		cpuRow = new HealthRow(layout);
		renderRow = new HealthRow(layout);
		encodeRow = new HealthRow(layout);
		netRow = new HealthRow(layout);
		diskRow = new HealthRow(layout);
		gameRow = new HealthRow(layout);
		layout->addStretch();

		timer.setInterval(2000);
		QObject::connect(&timer, &QTimer::timeout, this, [this]() {
			/* closed dock or a game in front: nothing to show, catch up in showEvent / next tick */
			if (isVisible() && !GameModeEngaged())
				Update();
		});
		timer.start();
		QTimer::singleShot(0, this, [this]() { Update(); });
	}

	void showEvent(QShowEvent *e) override
	{
		QFrame::showEvent(e);
		Update();
	}

	~HealthWidget()
	{
		os_cpu_usage_info_destroy(cpu);
		for (HealthRow *r : {cpuRow, renderRow, encodeRow, netRow, diskRow, gameRow})
			delete r;
	}

private:
	void Done(const QString &what)
	{
		bool active = main->Active();
		Notify(main, QString(T(active ? "Myobs.Health.AppliedNext" : "Myobs.Health.Applied")).arg(what));
		Update();
	}

	/* fix for an overloaded CPU encoder: hardware encoder if possible, else a faster preset */
	void EncoderFix(HealthRow *row, Level level, const QString &msg)
	{
		QString hw = HardwareEncoder();
		if (UsingSoftwareEncoder(main) && !hw.isEmpty()) {
			QString label = HardwareEncoderLabel(hw);
			row->Set(level, msg, QString(T("Myobs.Health.Fix.Hw")).arg(label), [this]() {
				QString done = UseHardwareEncoder(main, false);
				if (!done.isEmpty())
					Done(done);
			});
		} else {
			row->Set(level, msg, T("Myobs.Health.Fix.Preset"), [this]() {
				QString done = FasterPreset(main);
				if (!done.isEmpty())
					Done(done);
			});
		}
	}

	static QString Size(uint64_t bytes)
	{
		double gb = double(bytes) / (1024.0 * 1024.0 * 1024.0);
		return gb >= 1.0 ? QString("%1 GB").arg(gb, 0, 'f', gb >= 100 ? 0 : 1)
				 : QString("%1 MB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 0);
	}

	void Update()
	{
		int problems = 0;
		uint64_t now = os_gettime_ns();
		double dt = lastTick ? double(now - lastTick) / 1e9 : 0.0;
		lastTick = now;

		/* CPU */
		double cpuPct = os_cpu_usage_info_query(cpu);
		if (cpuPct > 85.0) {
			problems++;
			EncoderFix(cpuRow, Level::Bad, QString(T("Myobs.Health.Cpu.High")).arg(int(cpuPct)));
		} else {
			cpuRow->Set(cpuPct > 65.0 ? Level::Warn : Level::Ok,
				    QString(T("Myobs.Health.Cpu.Ok")).arg(int(cpuPct)));
		}

		/* Rendering */
		uint32_t lagged = obs_get_lagged_frames();
		uint32_t rendered = obs_get_total_frames();
		uint32_t dLag = lagged - lastLagged, dRen = rendered - lastRendered;
		lastLagged = lagged;
		lastRendered = rendered;
		double renderPct = dRen ? 100.0 * dLag / dRen : 0.0;
		if (renderPct > 1.0) {
			problems++;
			renderRow->Set(renderPct > 5.0 ? Level::Bad : Level::Warn,
				       QString(T("Myobs.Health.Render.Bad")).arg(renderPct, 0, 'f', 1));
		} else {
			renderRow->Set(Level::Ok, T("Myobs.Health.Render.Ok"));
		}

		/* Encoding */
		video_t *video = obs_get_video();
		uint32_t skipped = video_output_get_skipped_frames(video);
		uint32_t encoded = video_output_get_total_frames(video);
		uint32_t dSkip = skipped - lastSkipped, dEnc = encoded - lastEncoded;
		lastSkipped = skipped;
		lastEncoded = encoded;
		double encPct = dEnc ? 100.0 * dSkip / dEnc : 0.0;
		if (!main->Active()) {
			encodeRow->Set(Level::Idle, T("Myobs.Health.Encode.Idle"));
		} else if (encPct > 0.5) {
			problems++;
			EncoderFix(encodeRow, encPct > 5.0 ? Level::Bad : Level::Warn,
				   QString(T("Myobs.Health.Encode.Bad")).arg(encPct, 0, 'f', 1));
		} else {
			encodeRow->Set(Level::Ok, T("Myobs.Health.Encode.Ok"));
		}

		/* Network */
		OBSOutputAutoRelease stream = obs_frontend_get_streaming_output();
		if (stream && obs_output_active(stream)) {
			int dropped = obs_output_get_frames_dropped(stream);
			int total = obs_output_get_total_frames(stream);
			int dDrop = dropped - lastDropped, dTot = total - lastStreamTotal;
			lastDropped = dropped;
			lastStreamTotal = total;
			double netPct = dTot > 0 ? 100.0 * dDrop / dTot : 0.0;
			if (netPct > 0.5) {
				problems++;
				int newRate = max(500, StreamBitrate(main) * 3 / 4 / 100 * 100);
				netRow->Set(netPct > 5.0 ? Level::Bad : Level::Warn,
					    QString(T("Myobs.Health.Net.Bad")).arg(netPct, 0, 'f', 1),
					    QString(T("Myobs.Health.Fix.Bitrate")).arg(newRate), [this, newRate]() {
						    Notify(main, QString(T("Myobs.Health.Applied"))
									 .arg(SetStreamBitrate(main, newRate)));
					    });
			} else {
				netRow->Set(Level::Ok, T("Myobs.Health.Net.Ok"));
			}
		} else {
			lastDropped = lastStreamTotal = 0;
			netRow->Set(Level::Idle, T("Myobs.Health.Net.Idle"));
		}

		/* Disk */
		const char *path = main->GetCurrentOutputPath();
		uint64_t freeBytes = path && *path ? os_get_free_disk_space(path) : 0;
		OBSOutputAutoRelease rec = obs_frontend_get_recording_output();
		if (rec && obs_output_active(rec)) {
			uint64_t bytes = obs_output_get_total_bytes(rec);
			if (dt > 0 && bytes >= lastRecBytes)
				recBytesPerSec = double(bytes - lastRecBytes) / dt;
			lastRecBytes = bytes;
		} else {
			lastRecBytes = 0;
			recBytesPerSec = 0.0;
		}
		const uint64_t GB = 1024ULL * 1024ULL * 1024ULL;
		if (!path || !*path || freeBytes == 0) {
			diskRow->Set(Level::Idle, QString(T("Myobs.Health.Disk.Ok")).arg("?"));
		} else if (freeBytes < 2 * GB) {
			problems++;
			diskRow->Set(Level::Bad, QString(T("Myobs.Health.Disk.Low")).arg(Size(freeBytes)));
		} else if (recBytesPerSec > 1.0) {
			double secs = double(freeBytes) / recBytesPerSec;
			int h = int(secs / 3600), m = int(secs / 60) % 60;
			QString left = h > 0 ? QString("%1 h %2 min").arg(h).arg(m) : QString("%1 min").arg(m);
			diskRow->Set(secs < 1800 ? Level::Warn : Level::Ok,
				     QString(T("Myobs.Health.Disk.OkRec")).arg(Size(freeBytes), left));
		} else {
			diskRow->Set(freeBytes < 10 * GB ? Level::Warn : Level::Ok,
				     QString(T("Myobs.Health.Disk.Ok")).arg(Size(freeBytes)));
		}

		/* Game Mode: state, and a hardware encoder so x264 does not take CPU from the game */
		QString hw = HardwareEncoder();
		if (GameModeArmed() && UsingSoftwareEncoder(main) && !hw.isEmpty()) {
			gameRow->Set(Level::Warn, GameModeStatus() + " " + T("Myobs.GameMode.X264"),
				     QString(T("Myobs.Health.Fix.Hw")).arg(HardwareEncoderLabel(hw)), [this]() {
					     QString done = UseHardwareEncoder(main, false);
					     if (!done.isEmpty())
						     Done(done);
				     });
		} else {
			gameRow->Set(GameModeArmed() ? Level::Ok : Level::Idle, GameModeStatus(),
				     GameModeArmed() ? QString() : T("Myobs.GameMode.TurnOn"),
				     [this]() { ToggleGameMode(main); Update(); });
		}

		summary->setText(problems ? QString(T("Myobs.Health.Problems")).arg(problems) : T("Myobs.Health.AllGood"));
	}
};

QDockWidget *CreateHealthDock(OBSBasic *main)
{
	auto *dock = new QDockWidget(main);
	dock->setObjectName("myobsHealthDock");
	dock->setWindowTitle(T("Myobs.Health"));
	dock->setWidget(new HealthWidget(main, dock));
	dock->setMinimumWidth(220);
	dock->setVisible(false);
	return dock;
}

} // namespace myobs
