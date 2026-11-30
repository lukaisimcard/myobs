/* myobs: theme helpers.
 * - Moves users on the old teal default (com.myobs.Yami.Myobs) or on myobs Black to the new default
 *   "myobs Aero Dark" once, unless they picked that theme by hand (myobs/ThemeByHand).
 * - Aero Glass (Tools menu, default on with Aero Dark, off with other themes): real DWM acrylic
 *   on window title bars (Win11) and blur behind popup menus (Win10/11). The main window client
 *   area stays opaque: a translucent main window would break the D3D preview swap chain.
 * - Glossy volume meters with Aero Dark (VolumeMeter reads the myobsGloss property).
 * - With myobs Black, dock titles are drawn in small caps (uppercase, slightly spaced). Qt style
 *   sheets can't transform text, so the dock font gets the capitalization and the dock contents
 *   are reset to mixed case.
 * - Dev hook MYOBS_THEMETEST=<dir>: saves screenshots of the main window, a menu, Studio Mode,
 *   Settings pages, Properties and Filters to <dir>, for checking the theme. */
#include "Myobs.hpp"

#include <obs-frontend-api.h>

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDockWidget>
#include <QFile>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QPointer>
#include <QStyle>
#include <QTimer>
#include <QToolTip>

#include <functional>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

using namespace std;

namespace {

constexpr const char *kOldDefault = "com.myobs.Yami.Myobs";
constexpr const char *kBlack = "com.myobs.Yami.Black";
constexpr const char *kAero = "com.myobs.Yami.Aero";

bool ThemeActive(const char *id)
{
	OBSTheme *t = App()->GetTheme();
	return t && t->id.startsWith(id);
}

bool BlackThemeActive()
{
	return ThemeActive(kBlack);
}

bool AeroThemeActive()
{
	return ThemeActive(kAero);
}

/* Aero Glass: user setting (default on), only effective with Aero Dark. Suspended while Game Mode
 * is engaged: DWM re-blurs the backdrop on every change behind the window (an animated wallpaper,
 * the game itself), which costs the game GPU time. */
bool g_glassSuspended = false;

bool GlassWanted()
{
	return !g_glassSuspended && AeroThemeActive() && config_get_bool(App()->GetUserConfig(), "myobs", "AeroGlass");
}

#ifdef _WIN32
/* DWM / user32 entry points loaded at runtime (no link changes, missing on old Windows is fine) */
using DwmSetWindowAttributeFn = HRESULT(WINAPI *)(HWND, DWORD, LPCVOID, DWORD);
struct AccentPolicy {
	int state;
	int flags;
	DWORD gradient; /* ABGR */
	int animation;
};
struct WinCompAttrData {
	int attrib;
	PVOID data;
	SIZE_T size;
};
using SetWindowCompositionAttributeFn = BOOL(WINAPI *)(HWND, WinCompAttrData *);

DwmSetWindowAttributeFn DwmSet()
{
	static DwmSetWindowAttributeFn fn = []() {
		HMODULE m = LoadLibraryW(L"dwmapi.dll");
		return m ? (DwmSetWindowAttributeFn)GetProcAddress(m, "DwmSetWindowAttribute") : nullptr;
	}();
	return fn;
}

SetWindowCompositionAttributeFn CompSet()
{
	static SetWindowCompositionAttributeFn fn = []() {
		HMODULE m = GetModuleHandleW(L"user32.dll");
		return m ? (SetWindowCompositionAttributeFn)GetProcAddress(m, "SetWindowCompositionAttribute")
			 : nullptr;
	}();
	return fn;
}

constexpr DWORD kDarkMode = 20;        /* DWMWA_USE_IMMERSIVE_DARK_MODE */
constexpr DWORD kBorderColor = 34;     /* DWMWA_BORDER_COLOR */
constexpr DWORD kBackdrop = 38;        /* DWMWA_SYSTEMBACKDROP_TYPE (Win11 22H2+) */
constexpr DWORD kColorDefault = 0xFFFFFFFF;

/* Title bar + frame of a normal top-level window: acrylic caption, Aero blue frame line */
void GlassCaption(QWidget *w, bool on)
{
	auto set = DwmSet();
	if (!set || !w->testAttribute(Qt::WA_WState_Created))
		return;
	if (w->property("myobsGlass").isValid() && w->property("myobsGlass").toBool() == on)
		return;
	w->setProperty("myobsGlass", on);
	HWND h = (HWND)w->winId();
	BOOL dark = TRUE;
	set(h, kDarkMode, &dark, sizeof(dark));
	int backdrop = on ? 3 /* DWMSBT_TRANSIENTWINDOW, acrylic */ : 0 /* auto */;
	HRESULT hr = set(h, kBackdrop, &backdrop, sizeof(backdrop));
	DWORD border = on ? RGB(0x6E, 0x6E, 0x6E) : kColorDefault;
	set(h, kBorderColor, &border, sizeof(border));
	if (w == App()->GetMainWindow())
		blog(LOG_INFO, "[myobs] Aero Glass caption %s (backdrop hr=0x%08lx)", on ? "on" : "off", (unsigned long)hr);
}

/* Popup menu: blur behind its (translucent) pixels, or an opaque fill when glass is off */
void GlassMenu(QWidget *menu, bool on)
{
	auto set = CompSet();
	if (!set || !menu->testAttribute(Qt::WA_TranslucentBackground))
		return;
	AccentPolicy a = {on ? 4 /* acrylic blur */ : 1 /* gradient fill */, 0,
			  on ? 0x30261E16u : 0xFF281E18u, 0};
	WinCompAttrData d = {19 /* WCA_ACCENT_POLICY */, &a, sizeof(a)};
	BOOL ok = set((HWND)menu->winId(), &d);
	static bool logged = false;
	if (!logged) {
		logged = true;
		blog(LOG_INFO, "[myobs] Aero Glass menu blur %s (%s)", on ? "on" : "off", ok ? "ok" : "failed");
	}
}
#else
void GlassCaption(QWidget *, bool) {}
void GlassMenu(QWidget *, bool) {}
#endif

bool IsPopupMenu(QObject *o)
{
	return o->isWidgetType() && o->inherits("QMenu");
}

bool IsFramedWindow(QWidget *w)
{
	if (!w->isWindow())
		return false;
	Qt::WindowType t = w->windowType();
	return t == Qt::Window || t == Qt::Dialog || t == Qt::Tool;
}

void ApplyGlassEverywhere()
{
	bool on = GlassWanted();
	for (QWidget *w : QApplication::topLevelWidgets()) {
		if (!w->testAttribute(Qt::WA_WState_Created))
			continue;
		if (IsPopupMenu(w))
			GlassMenu(w, on);
		else if (IsFramedWindow(w))
			GlassCaption(w, on);
	}
}

/* App-wide: glass for new windows and menus, gloss flag for volume meters */
class GlassFilter : public QObject {
public:
	using QObject::QObject;

protected:
	bool eventFilter(QObject *obj, QEvent *e) override
	{
		if (e->type() == QEvent::ChildAdded && obj->isWidgetType() &&
		    static_cast<QChildEvent *>(e)->child()->isWidgetType() && GlassWanted()) {
			/* menus with a parent: make them translucent before their native window exists */
			QPointer<QObject> child = static_cast<QChildEvent *>(e)->child();
			QTimer::singleShot(0, this, [child]() {
				if (child && IsPopupMenu(child)) {
					auto *m = static_cast<QWidget *>(child.data());
					if (!m->testAttribute(Qt::WA_WState_Created))
						m->setAttribute(Qt::WA_TranslucentBackground);
				}
			});
		} else if (e->type() == QEvent::Polish && obj->isWidgetType()) {
			auto *w = static_cast<QWidget *>(obj);
			if (IsPopupMenu(w) && !w->testAttribute(Qt::WA_WState_Created) && GlassWanted())
				w->setAttribute(Qt::WA_TranslucentBackground);
			else if (w->inherits("VolumeMeter"))
				w->setProperty("myobsGloss", AeroThemeActive());
		} else if (e->type() == QEvent::Show && obj->isWidgetType()) {
			auto *w = static_cast<QWidget *>(obj);
			if (IsPopupMenu(w))
				GlassMenu(w, GlassWanted());
			else if (IsFramedWindow(w))
				GlassCaption(w, GlassWanted());
		}
		return false;
	}
};

void UpdateMeterGloss()
{
	bool on = AeroThemeActive();
	for (QWidget *w : QApplication::allWidgets()) {
		if (w->inherits("VolumeMeter") && w->property("myobsGloss").toBool() != on) {
			w->setProperty("myobsGloss", on);
			w->update();
		}
	}
}

void InitGlass(OBSBasic *main)
{
	config_t *cfg = App()->GetUserConfig();
	config_set_default_bool(cfg, "myobs", "AeroGlass", true);
	qApp->installEventFilter(new GlassFilter(main));
	if (GlassWanted()) {
		/* menus built by setupUi before this filter existed */
		for (QMenu *m : main->findChildren<QMenu *>())
			if (!m->testAttribute(Qt::WA_WState_Created))
				m->setAttribute(Qt::WA_TranslucentBackground);
	}

	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	QAction *glass = new QAction(myobs::T("Myobs.AeroGlass"), main);
	glass->setObjectName("myobsAeroGlass");
	glass->setCheckable(true);
	glass->setToolTip(myobs::T("Myobs.AeroGlass.Tip"));
	glass->setStatusTip(myobs::T("Myobs.AeroGlass.Tip"));
	ui->menuTools->insertAction(ui->autoConfigure, glass);

	auto sync = [glass]() {
		QSignalBlocker block(glass);
		glass->setEnabled(AeroThemeActive());
		glass->setChecked(GlassWanted());
	};
	sync();
	QObject::connect(glass, &QAction::toggled, main, [sync](bool on) {
		config_t *c = App()->GetUserConfig();
		config_set_bool(c, "myobs", "AeroGlass", on);
		config_save_safe(c, "tmp", nullptr);
		blog(LOG_INFO, "[myobs] Aero Glass %s", on ? "on" : "off");
		ApplyGlassEverywhere();
		sync();
	});
	QObject::connect(App(), &OBSApp::StyleChanged, glass, [sync]() {
		sync();
		ApplyGlassEverywhere();
		UpdateMeterGloss();
	});
	QTimer::singleShot(0, main, []() {
		ApplyGlassEverywhere();
		UpdateMeterGloss();
	});
}

void StyleDockTitle(QDockWidget *dock, bool caps)
{
	if (dock->property("myobsCaps").toBool() == caps)
		return;
	dock->setProperty("myobsCaps", caps);
	QFont f = dock->font();
	f.setCapitalization(caps ? QFont::AllUppercase : QFont::MixedCase);
	f.setLetterSpacing(QFont::PercentageSpacing, caps ? 106 : 100);
	dock->setFont(f);
	if (QWidget *inner = dock->widget()) {
		QFont g = inner->font();
		g.setCapitalization(QFont::MixedCase);
		g.setLetterSpacing(QFont::PercentageSpacing, 100);
		inner->setFont(g);
	}
}

void StyleDocks(QMainWindow *main)
{
	bool caps = BlackThemeActive();
	for (QDockWidget *d : main->findChildren<QDockWidget *>())
		StyleDockTitle(d, caps);
}

class DockWatcher : public QObject {
	QMainWindow *main;
	bool pending = false;

public:
	explicit DockWatcher(QMainWindow *m) : QObject(m), main(m) {}

	void Schedule()
	{
		if (pending)
			return;
		pending = true;
		QTimer::singleShot(0, this, [this]() {
			pending = false;
			StyleDocks(main);
		});
	}

protected:
	bool eventFilter(QObject *obj, QEvent *e) override
	{
		if (obj == main && e->type() == QEvent::ChildAdded)
			Schedule();
		return false;
	}
};

/* One-time move to Aero Dark for users on the old teal default or on myobs Black, unless they
 * picked that theme by hand. ThemeAuto remembers the theme myobs set itself; any other saved
 * theme seen later was chosen in Settings (ThemeByHand). Before ThemeByHand existed, a teal
 * theme after the Black migration could only have been picked by hand. */
void MigrateTheme()
{
	config_t *cfg = App()->GetUserConfig();
	if (config_get_bool(cfg, "myobs", "ThemeAeroMigrated"))
		return;
	bool blackMigrated = config_get_bool(cfg, "myobs", "ThemeBlackMigrated");
	config_set_bool(cfg, "myobs", "ThemeAeroMigrated", true);
	config_set_bool(cfg, "myobs", "ThemeBlackMigrated", true);
	config_save_safe(cfg, "tmp", nullptr);
	if (!config_has_user_value(cfg, "Appearance", "Theme"))
		return; /* follows DEFAULT_THEME (Aero Dark) already */
	if (config_get_bool(cfg, "myobs", "ThemeByHand"))
		return;
	const char *cur = config_get_string(cfg, "Appearance", "Theme");
	if (!cur)
		return;
	bool fromTeal = strcmp(cur, kOldDefault) == 0 && !blackMigrated;
	bool fromBlack = strcmp(cur, kBlack) == 0;
	if (!fromTeal && !fromBlack)
		return;
	config_set_string(cfg, "Appearance", "Theme", kAero);
	config_set_string(cfg, "myobs", "ThemeAuto", kAero);
	if (App()->SetTheme(kAero))
		blog(LOG_INFO, "[myobs] switched theme from %s to myobs Aero Dark",
		     fromTeal ? "the old myobs default" : "myobs Black");
	config_save_safe(cfg, "tmp", nullptr);
}

/* After a theme change: a saved theme other than the one myobs set means the user chose it */
void NoteThemeChoice()
{
	config_t *cfg = App()->GetUserConfig();
	if (config_get_bool(cfg, "myobs", "ThemeByHand") || !config_has_user_value(cfg, "Appearance", "Theme"))
		return;
	const char *cur = config_get_string(cfg, "Appearance", "Theme");
	const char *autoTheme = config_get_string(cfg, "myobs", "ThemeAuto");
	if (!cur || (autoTheme && strcmp(cur, autoTheme) == 0))
		return;
	config_set_bool(cfg, "myobs", "ThemeByHand", true);
	config_save_safe(cfg, "tmp", nullptr);
	blog(LOG_INFO, "[myobs] theme %s chosen by hand", cur);
}

/* Safety net: Qt silently drops the whole application style sheet when it can't parse it (the app
 * then looks like plain Yami). Probe-parse the active sheet on a throwaway widget; if it fails, reload
 * the theme from disk once (covers a theme file read while it was being rewritten), and if that
 * still fails, fall back to myobs Black for this session. */
QtMessageHandler g_prevHandler = nullptr;
bool g_parseFailed = false;

void ProbeHandler(QtMsgType type, const QMessageLogContext &ctx, const QString &msg)
{
	if (msg.contains("Could not parse"))
		g_parseFailed = true;
	if (g_prevHandler)
		g_prevHandler(type, ctx, msg);
}

bool StyleSheetParses()
{
	g_parseFailed = false;
	g_prevHandler = qInstallMessageHandler(ProbeHandler);
	{
		QWidget probe;
		probe.setStyleSheet(qApp->styleSheet());
		probe.ensurePolished();
	}
	qInstallMessageHandler(g_prevHandler);
	return !g_parseFailed;
}

void CheckStyleSheet()
{
	OBSTheme *t = App()->GetTheme();
	if (!t || qApp->styleSheet().isEmpty() || StyleSheetParses())
		return;
	QString id = t->id;
	blog(LOG_WARNING, "[myobs] style sheet of theme %s did not parse, reloading it", QT_TO_UTF8(id));
	if (App()->SetTheme(id) && StyleSheetParses()) {
		blog(LOG_INFO, "[myobs] theme %s reloaded fine", QT_TO_UTF8(id));
		return;
	}
	if (id != kBlack && App()->SetTheme(kBlack) && StyleSheetParses())
		blog(LOG_ERROR, "[myobs] theme %s style sheet is broken, using myobs Black for this session",
		     QT_TO_UTF8(id));
	else
		blog(LOG_ERROR, "[myobs] theme %s style sheet is broken", QT_TO_UTF8(id));
}

QWidget *FindTopByClass(const char *cls)
{
	for (QWidget *w : QApplication::topLevelWidgets())
		if (w->isVisible() && w->inherits(cls))
			return w;
	return nullptr;
}

void ThemeTest(OBSBasic *main)
{
	QString out = qEnvironmentVariable("MYOBS_THEMETEST");
	if (out.isEmpty())
		return;
	QString srcName = qEnvironmentVariable("MYOBS_THEMETEST_SOURCE", "Blue");
	{
		QFile f(out + "/composed.qss");
		if (f.open(QIODevice::WriteOnly))
			f.write(qApp->styleSheet().toUtf8());
		blog(LOG_INFO, "[myobs] themetest style sheet %d chars, parses: %s", (int)qApp->styleSheet().size(),
		     StyleSheetParses() ? "yes" : "NO");
	}
	auto shot = [out](QWidget *w, const QString &name) {
		bool ok = w && w->grab().save(out + "/" + name + ".png");
		blog(LOG_INFO, "[myobs] themetest shot %s: %s", name.toUtf8().constData(), ok ? "saved" : "FAILED");
	};
	auto t = make_shared<int>(4000);
	auto at = [main, t](int delay, function<void()> fn) {
		*t += delay;
		QTimer::singleShot(*t, main, fn);
	};

	at(0, [main, shot]() { shot(main, "main"); });

	/* Live look of the controls: stream + record + virtual camera marked active */
	at(300, [main, shot]() {
		for (const char *n : {"streamButton", "recordButton", "virtualCamButton"}) {
			if (auto *b = main->findChild<QWidget *>(n)) {
				b->setProperty("class", "state-active");
				b->style()->unpolish(b);
				b->style()->polish(b);
			}
		}
		if (QDockWidget *c = MyobsBridge::ControlsDock(main))
			QTimer::singleShot(200, c, [c, shot]() { shot(c, "controls_live"); });
	});
	at(500, [main]() {
		for (const char *n : {"streamButton", "recordButton", "virtualCamButton"}) {
			if (auto *b = main->findChild<QWidget *>(n)) {
				b->setProperty("class", "");
				b->style()->unpolish(b);
				b->style()->polish(b);
			}
		}
	});

	/* Every hidden myobs dock, floated so each is visible, one shot each */
	at(300, [main, shot]() {
		int i = 0;
		for (QDockWidget *d : main->findChildren<QDockWidget *>()) {
			if (d->isVisible())
				continue;
			d->setFloating(true);
			d->resize(360, 420);
			d->move(main->mapToGlobal(QPoint(40 + (i % 3) * 380, 60 + (i / 3 % 2) * 440)));
			d->show();
			QString name = d->objectName().isEmpty() ? QString::number(i) : d->objectName();
			QTimer::singleShot(900, d, [d, shot, name]() {
				shot(d, "dock_" + name);
				d->hide();
			});
			i++;
		}
	});
	at(1200, []() {});

	/* File menu, opened under the menu bar */
	at(500, [main]() {
		Ui::OBSBasic *ui = MyobsBridge::ui(main);
		QMenuBar *bar = main->menuBar();
		QRect r = bar->actionGeometry(ui->menu_File->menuAction());
		ui->menu_File->popup(bar->mapToGlobal(r.bottomLeft()));
	});
	at(1500, [main, shot]() {
		Ui::OBSBasic *ui = MyobsBridge::ui(main);
		shot(ui->menu_File, "menu");
		ui->menu_File->hide();
	});

	/* Tools menu (Aero Glass toggle) and a tooltip */
	at(300, [main]() {
		Ui::OBSBasic *ui = MyobsBridge::ui(main);
		QMenuBar *bar = main->menuBar();
		QRect r = bar->actionGeometry(ui->menuTools->menuAction());
		ui->menuTools->popup(bar->mapToGlobal(r.bottomLeft()));
	});
	at(1200, [main, shot]() {
		Ui::OBSBasic *ui = MyobsBridge::ui(main);
		shot(ui->menuTools, "menu_tools");
		ui->menuTools->hide();
		QToolTip::showText(main->mapToGlobal(QPoint(300, 200)), "Aero Dark tooltip: Ctrl+K opens the palette",
				   main);
	});
	at(600, [shot]() {
		for (QWidget *w : QApplication::topLevelWidgets())
			if (w->isVisible() && w->inherits("QTipLabel"))
				shot(w, "tooltip");
		QToolTip::hideText();
	});

	/* Studio Mode */
	at(500, []() { obs_frontend_set_preview_program_mode(true); });
	at(1500, [main, shot]() {
		shot(main, "studio");
		obs_frontend_set_preview_program_mode(false);
	});

	/* Properties and Filters of a test source */
	at(800, [srcName]() {
		OBSSourceAutoRelease src = obs_get_source_by_name(srcName.toUtf8().constData());
		if (src)
			obs_frontend_open_source_properties(src);
	});
	at(1500, [shot]() {
		QWidget *w = FindTopByClass("OBSBasicProperties");
		shot(w, "properties");
		if (w)
			w->close();
	});
	at(800, [srcName]() {
		OBSSourceAutoRelease src = obs_get_source_by_name(srcName.toUtf8().constData());
		if (!src)
			return;
		if (!obs_source_filter_count(src)) {
			for (const char *id : {"color_filter_v2", "sharpness_filter_v2", "crop_filter"}) {
				OBSSourceAutoRelease f = obs_source_create(id, obs_source_get_display_name(id),
									   nullptr, nullptr);
				if (f)
					obs_source_filter_add(src, f);
			}
		}
		obs_frontend_open_source_filters(src);
	});
	at(1500, [shot]() {
		QWidget *w = FindTopByClass("OBSBasicFilters");
		shot(w, "filters");
		if (w)
			w->close();
	});

	/* Settings: a few pages, then close */
	at(800, [main]() { QTimer::singleShot(0, main, [main]() { MyobsBridge::OpenSettings(main); }); });
	for (int i = 0; i < 9; i++) {
		at(i == 0 ? 2000 : 900, [shot, i]() {
			QWidget *s = FindTopByClass("OBSBasicSettings");
			auto *list = s ? s->findChild<QListWidget *>("listWidget") : nullptr;
			if (!list || i >= list->count())
				return;
			list->setCurrentRow(i);
			QString page = QString("settings_%1_%2").arg(i).arg(list->item(i)->text().replace(' ', '_'));
			QTimer::singleShot(400, [shot, page]() { shot(FindTopByClass("OBSBasicSettings"), page); });
		});
	}
	at(1200, []() {
		if (auto *d = qobject_cast<QDialog *>(FindTopByClass("OBSBasicSettings")))
			d->reject();
		blog(LOG_INFO, "[myobs] themetest done");
	});
}

} // namespace

void MyobsSuspendGlass(bool suspend)
{
	if (g_glassSuspended == suspend)
		return;
	g_glassSuspended = suspend;
	if (AeroThemeActive() && config_get_bool(App()->GetUserConfig(), "myobs", "AeroGlass"))
		ApplyGlassEverywhere();
}

void MyobsThemeInit(OBSBasic *main)
{
	if (qEnvironmentVariableIsSet("MYOBS_THEMETEST_BREAKQSS")) /* dev: simulate an unparsable sheet */
		qApp->setStyleSheet(qApp->styleSheet() + "\nQWidget { color: ");
	CheckStyleSheet();
	MigrateTheme();
	InitGlass(main);

	auto *watcher = new DockWatcher(main);
	main->installEventFilter(watcher);
	QObject::connect(App(), &OBSApp::StyleChanged, watcher, [watcher]() {
		watcher->Schedule();
		/* Settings saves the theme just before SetTheme, so the config is current here */
		QTimer::singleShot(0, watcher, []() { NoteThemeChoice(); });
	});
	watcher->Schedule();
	QTimer::singleShot(3000, watcher, [watcher]() { watcher->Schedule(); });

	ThemeTest(main);
}
