/* myobs: master meter strip at the top of the Mixer dock. Shows the peak level of the mixed
 * program audio (one output track, Track 1 by default) and EBU R128 / ITU-R BS.1770 loudness:
 * momentary (400 ms), short-term (3 s) and gated integrated loudness in LUFS.
 * Integrated loudness restarts when streaming or recording starts, or from the right-click menu. */
#include "Myobs.hpp"

#include <obs-frontend-api.h>

#include <QAction>
#include <QBoxLayout>
#include <QContextMenuEvent>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QTimer>

#include <array>
#include <cmath>
#include <mutex>

using namespace std;

namespace myobs {

/* BS.1770 loudness meter for 48 kHz stereo float input. */
class LoudnessMeter {
public:
	static constexpr int Rate = 48000;
	static constexpr int SubBlock = Rate / 10; /* 100 ms */
	static constexpr int Bins = 1000;          /* integrated histogram, 0.1 LU from -70 LUFS */
	static constexpr double BinMin = -70.0, BinStep = 0.1;

	void Reset()
	{
		*this = LoudnessMeter();
	}

	void ResetIntegrated()
	{
		hist.fill({});
	}

	void Process(const float *const ch[2], uint32_t frames)
	{
		for (uint32_t i = 0; i < frames; i++) {
			for (int c = 0; c < 2; c++) {
				float s = ch[c][i];
				peak[c] = max(peak[c], fabsf(s));
				subSum += square(KWeight(c, s));
			}
			if (++subCount == SubBlock)
				EndSubBlock();
		}
	}

	/* -INFINITY when silent or not enough audio yet */
	double Momentary() const { return Loudness(4); }
	double ShortTerm() const { return Loudness(30); }

	double Integrated() const
	{
		double sum = 0;
		uint64_t n = 0;
		for (const Bin &b : hist) {
			sum += b.power;
			n += b.count;
		}
		if (!n)
			return -INFINITY;
		double gate = ToLufs(sum / n) - 10.0;
		sum = 0;
		n = 0;
		for (int i = 0; i < Bins; i++) {
			if (BinMin + (i + 1) * BinStep <= gate)
				continue;
			sum += hist[i].power;
			n += hist[i].count;
		}
		return n ? ToLufs(sum / n) : -INFINITY;
	}

	/* sample peak per channel since the last call */
	array<float, 2> TakePeak()
	{
		array<float, 2> p = peak;
		peak = {0, 0};
		return p;
	}

	/* number of 100 ms sub-blocks so far: the loudness values only change when it does */
	uint64_t Blocks() const { return blocks; }

private:
	struct Biquad {
		double b0, b1, b2, a1, a2;
		double z1 = 0, z2 = 0;
		double Run(double x)
		{
			double y = b0 * x + z1;
			z1 = b1 * x - a1 * y + z2;
			z2 = b2 * x - a2 * y;
			return y;
		}
	};
	/* K-weighting at 48 kHz: high shelf (head) then RLB high pass (BS.1770-4 table 1 and 2) */
	array<Biquad, 2> shelf{Biquad{1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241,
				      0.73248077421585},
			       Biquad{1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241,
				      0.73248077421585}};
	array<Biquad, 2> rlb{Biquad{1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621},
			     Biquad{1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621}};

	struct Bin {
		double power = 0;
		uint64_t count = 0;
	};

	array<double, 30> sub{}; /* mean square of the last 30 sub-blocks (ring) */
	int subPos = 0, subFilled = 0;
	double subSum = 0;
	int subCount = 0;
	array<Bin, Bins> hist{};
	array<float, 2> peak{0, 0};
	uint64_t blocks = 0;

	static double square(double v) { return v * v; }
	static double ToLufs(double power) { return power > 0 ? -0.691 + 10.0 * log10(power) : -INFINITY; }

	double KWeight(int c, double s) { return rlb[c].Run(shelf[c].Run(s)); }

	void EndSubBlock()
	{
		sub[subPos] = subSum / SubBlock;
		subPos = (subPos + 1) % (int)sub.size();
		subFilled = min(subFilled + 1, (int)sub.size());
		subSum = 0;
		subCount = 0;
		blocks++;

		/* gating block: 400 ms with 75% overlap, ie. every 100 ms */
		if (subFilled >= 4) {
			double power = Power(4);
			double lufs = ToLufs(power);
			if (lufs > BinMin) {
				int bin = min(Bins - 1, (int)((lufs - BinMin) / BinStep));
				hist[bin].power += power;
				hist[bin].count++;
			}
		}
	}

	double Power(int blocks) const
	{
		double sum = 0;
		for (int i = 1; i <= blocks; i++)
			sum += sub[(subPos - i + sub.size()) % sub.size()];
		return sum / blocks;
	}

	double Loudness(int blocks) const { return subFilled >= blocks ? ToLufs(Power(blocks)) : -INFINITY; }
};

/* horizontal two-channel peak bar, -60..0 dBFS */
class MasterBar : public QWidget {
public:
	explicit MasterBar(QWidget *parent) : QWidget(parent)
	{
		setMinimumSize(120, 14);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	}

	void SetLevels(const array<float, 2> &peakDb, const array<float, 2> &holdDb)
	{
		if (peakDb == peak && holdDb == hold)
			return; /* silence or a steady level: nothing to repaint */
		peak = peakDb;
		hold = holdDb;
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		int w = width(), h = height();
		int barH = (h - 1) / 2;
		auto x = [w](float db) {
			return (int)(w * (max(-60.0f, min(0.0f, db)) + 60.0f) / 60.0f);
		};
		const int xYellow = x(-20.0f), xRed = x(-9.0f);
		for (int c = 0; c < 2; c++) {
			int y = c * (barH + 1);
			p.fillRect(0, y, w, barH, palette().color(QPalette::Button)); /* follows the theme */
			int xp = x(peak[c]);
			p.fillRect(0, y, min(xp, xYellow), barH, QColor(76, 200, 90));
			if (xp > xYellow)
				p.fillRect(xYellow, y, min(xp, xRed) - xYellow, barH, QColor(225, 200, 60));
			if (xp > xRed)
				p.fillRect(xRed, y, xp - xRed, barH, QColor(225, 70, 60));
			int xh = x(hold[c]);
			if (hold[c] > -60.0f)
				p.fillRect(max(0, xh - 2), y, 2, barH,
					   hold[c] >= -0.5f ? QColor(255, 60, 60) : QColor(230, 230, 230));
		}
		/* scale ticks every 10 dB */
		p.setPen(QColor(0, 0, 0, 120));
		for (int db = -50; db < 0; db += 10)
			p.drawLine(x((float)db), 0, x((float)db), h);
	}

private:
	array<float, 2> peak{-INFINITY, -INFINITY}, hold{-INFINITY, -INFINITY};
};

class MasterMeter : public QFrame {
public:
	explicit MasterMeter(OBSBasic *main) : QFrame(main)
	{
		setObjectName("myobsMasterMeter");
		setToolTip(T("Myobs.Master.Tooltip"));

		auto *layout = new QHBoxLayout(this);
		layout->setContentsMargins(6, 3, 6, 3);
		layout->setSpacing(8);
		title = new QLabel(this);
		bar = new MasterBar(this);
		lufs = new QLabel(this);
		lufs->setObjectName("myobsMasterLufs");
		lufs->setTextFormat(Qt::RichText);
		QFont mono = lufs->font();
		mono.setStyleHint(QFont::Monospace);
		mono.setFamily("Consolas");
		lufs->setFont(mono);
		layout->addWidget(title);
		layout->addWidget(bar, 1);
		layout->addWidget(lufs);

		track = (int)config_get_int(App()->GetUserConfig(), "myobs", "MasterTrack");
		if (track < 1 || track > MAX_AUDIO_MIXES)
			track = 1;
		target = config_has_user_value(App()->GetUserConfig(), "myobs", "LoudnessTarget")
				 ? config_get_double(App()->GetUserConfig(), "myobs", "LoudnessTarget")
				 : -14.0;
		UpdateTitle();
		Connect();

		connect(&timer, &QTimer::timeout, this, &MasterMeter::Tick);
		timer.start(50);
		obs_frontend_add_event_callback(OnEvent, this);
	}

	~MasterMeter() override
	{
		obs_frontend_remove_event_callback(OnEvent, this);
		Disconnect();
	}

	LoudnessMeter &Meter() { return meter; }
	mutex &Lock() { return lock; }
	QString Summary() const { return lastSummary; }

protected:
	/* no 20 Hz timer while the mixer is closed (the meter keeps integrating on the audio thread) */
	void showEvent(QShowEvent *e) override
	{
		QFrame::showEvent(e);
		if (!timer.isActive() && obs_get_audio())
			timer.start(50);
	}
	void hideEvent(QHideEvent *e) override
	{
		QFrame::hideEvent(e);
		if (!summaryWanted)
			timer.stop();
	}

	void contextMenuEvent(QContextMenuEvent *e) override
	{
		QMenu menu(this);
		menu.addAction(T("Myobs.Master.Reset"), this, [this]() {
			lock_guard<mutex> l(lock);
			meter.ResetIntegrated();
		});
		menu.addSeparator();
		QMenu *tracks = menu.addMenu(T("Myobs.Master.Track"));
		for (int i = 1; i <= MAX_AUDIO_MIXES; i++) {
			QAction *a = tracks->addAction(T("Myobs.Master.TrackN").arg(i));
			a->setCheckable(true);
			a->setChecked(i == track);
			connect(a, &QAction::triggered, this, [this, i]() { SetTrack(i); });
		}
		QMenu *targets = menu.addMenu(T("Myobs.Master.Target"));
		static const struct {
			double lufs;
			const char *key;
		} presets[] = {{-14.0, "Myobs.Master.Target.Stream"},
			       {-16.0, "Myobs.Master.Target.Podcast"},
			       {-23.0, "Myobs.Master.Target.Broadcast"}};
		for (auto &t : presets) {
			QAction *a = targets->addAction(T(t.key));
			a->setCheckable(true);
			a->setChecked(fabs(t.lufs - target) < 0.01);
			double v = t.lufs;
			connect(a, &QAction::triggered, this, [this, v]() {
				target = v;
				config_set_double(App()->GetUserConfig(), "myobs", "LoudnessTarget", v);
			});
		}
		menu.exec(e->globalPos());
	}

private:
	LoudnessMeter meter;
	mutex lock;
	MasterBar *bar;
	QLabel *title, *lufs;
	QTimer timer;
	int track = 1;
	double target = -14.0;
	bool connected = false;
	array<float, 2> shown{-INFINITY, -INFINITY}, hold{-INFINITY, -INFINITY};
	array<int, 2> holdTicks{0, 0};
	QString lastSummary;
	uint64_t lastBlocks = UINT64_MAX;
	bool summaryWanted = !qEnvironmentVariableIsEmpty("MYOBS_UITEST");

	static void OnAudio(void *param, size_t, struct audio_data *data)
	{
		auto *self = static_cast<MasterMeter *>(param);
		const float *ch[2] = {(const float *)data->data[0], (const float *)data->data[1]};
		if (!ch[0] || !ch[1])
			return;
		lock_guard<mutex> l(self->lock);
		self->meter.Process(ch, data->frames);
	}

	static void OnEvent(enum obs_frontend_event event, void *param)
	{
		auto *self = static_cast<MasterMeter *>(param);
		if (event == OBS_FRONTEND_EVENT_STREAMING_STARTING || event == OBS_FRONTEND_EVENT_RECORDING_STARTING) {
			/* a fresh integrated value for each session, unless the other output is already running */
			if (!(obs_frontend_streaming_active() || obs_frontend_recording_active())) {
				lock_guard<mutex> l(self->lock);
				self->meter.ResetIntegrated();
			}
		} else if (event == OBS_FRONTEND_EVENT_EXIT) {
			self->Disconnect(); /* while libobs is still alive */
			self->timer.stop();
		}
	}

	void Connect()
	{
		if (connected || !obs_get_audio())
			return;
		audio_convert_info conv = {};
		conv.samples_per_sec = LoudnessMeter::Rate;
		conv.format = AUDIO_FORMAT_FLOAT_PLANAR;
		conv.speakers = SPEAKERS_STEREO;
		conv.allow_clipping = true;
		obs_add_raw_audio_callback(track - 1, &conv, OnAudio, this);
		connected = true;
	}

	void Disconnect()
	{
		if (!connected)
			return;
		obs_remove_raw_audio_callback(track - 1, OnAudio, this);
		connected = false;
	}

	void SetTrack(int t)
	{
		Disconnect();
		track = t;
		{
			lock_guard<mutex> l(lock);
			meter.Reset();
		}
		config_set_int(App()->GetUserConfig(), "myobs", "MasterTrack", t);
		UpdateTitle();
		Connect();
	}

	void UpdateTitle()
	{
		title->setText(track == 1 ? T("Myobs.Master") : T("Myobs.Master") + QString(" %1").arg(track));
	}

	static QString Fmt(double v) { return isfinite(v) && v > -70.0 ? QString::number(v, 'f', 1) : "-inf"; }

	void Tick()
	{
		if (GameModeEngaged()) { /* the window is not repainted while a game is in front */
			lock_guard<mutex> l(lock);
			meter.TakePeak();
			return;
		}
		array<float, 2> peak;
		double m = 0, s = 0, i = 0;
		/* M / S / I only change every 100 ms sub-block: skip the 1000 bin integrated scan and the
		 * rich text relayout in between, and while the mixer is hidden */
		const bool visible = isVisible();
		bool loudness = false;
		{
			lock_guard<mutex> l(lock);
			peak = meter.TakePeak();
			if (meter.Blocks() != lastBlocks && (visible || summaryWanted)) {
				lastBlocks = meter.Blocks();
				loudness = true;
				m = meter.Momentary();
				s = meter.ShortTerm();
				i = meter.Integrated();
			}
		}
		for (int c = 0; c < 2; c++) {
			float db = peak[c] > 0 ? 20.0f * log10f(peak[c]) : -INFINITY;
			/* fall back at about 20 dB per second, hold the peak marker for 1.5 s */
			shown[c] = max(db, max(-60.0f, shown[c]) - 1.0f);
			if (db >= hold[c] || ++holdTicks[c] > 30) {
				hold[c] = db;
				holdTicks[c] = 0;
			}
		}
		bar->SetLevels(shown, hold);
		if (!loudness)
			return;

		QString hint, color = "#9aa0a6";
		if (isfinite(i) && i > -70.0) {
			if (i < target - 2.0) {
				hint = T("Myobs.Master.Quiet");
				color = "#e0c040";
			} else if (i > target + 2.0) {
				hint = T("Myobs.Master.Loud");
				color = "#e05a4a";
			} else {
				hint = T("Myobs.Master.Good");
				color = "#4cc85a";
			}
		}
		const QString text = QString("M %1&nbsp; S %2&nbsp; <b>I %3</b> LUFS%4")
					     .arg(Fmt(m), 5, QChar(0xA0))
					     .arg(Fmt(s), 5, QChar(0xA0))
					     .arg(Fmt(i), 5, QChar(0xA0))
					     .arg(hint.isEmpty() ? QString()
								 : QString("&nbsp; <span style='color:%1'>%2</span>")
									   .arg(color, hint.toHtmlEscaped()));
		if (text != lufs->text())
			lufs->setText(text);
		lastSummary = QString("peak %1/%2 dBFS, M %3, S %4, I %5 LUFS")
				      .arg(Fmt(hold[0]), Fmt(hold[1]), Fmt(m), Fmt(s), Fmt(i));
	}
};

void InitMasterMeter(OBSBasic *main)
{
	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	QWidget *mixer = ui->mixerDock->widget();
	auto *layout = mixer ? qobject_cast<QBoxLayout *>(mixer->layout()) : nullptr;
	if (!layout) {
		blog(LOG_WARNING, "[myobs] master meter: mixer layout not found");
		return;
	}
	layout->insertWidget(0, new MasterMeter(main));
}

QString MasterMeterSummary(OBSBasic *main)
{
	auto *m = main->findChild<QFrame *>("myobsMasterMeter");
	return m ? static_cast<MasterMeter *>(m)->Summary() : QString("no master meter");
}

} // namespace myobs
