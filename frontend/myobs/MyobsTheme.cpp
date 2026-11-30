/* myobs: theme helpers.
 * - Moves users who still run the old default theme (com.myobs.Yami.Myobs) to the new default
 *   "myobs Black" once. Anyone who picks the old theme again afterwards keeps it.
 * - With myobs Black, dock titles are drawn in small caps (uppercase, slightly spaced). Qt style
 *   sheets can't transform text, so the dock font gets the capitalization and the dock contents
 *   are reset to mixed case.
 * - Dev hook MYOBS_THEMETEST=<dir>: saves screenshots of the main window, a menu, Studio Mode,
 *   Settings pages, Properties and Filters to <dir>, for checking the theme. */
#include "Myobs.hpp"

#include <obs-frontend-api.h>

#include <QApplication>
#include <QDialog>
#include <QDockWidget>
#include <QListWidget>
#include <QMenuBar>
#include <QPointer>
#include <QStyle>
#include <QTimer>

#include <functional>

using namespace std;

namespace {

constexpr const char *kOldDefault = "com.myobs.Yami.Myobs";
constexpr const char *kBlack = "com.myobs.Yami.Black";

bool BlackThemeActive()
{
	OBSTheme *t = App()->GetTheme();
	return t && t->id.startsWith(kBlack);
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

void MigrateTheme()
{
	config_t *cfg = App()->GetUserConfig();
	if (config_get_bool(cfg, "myobs", "ThemeBlackMigrated"))
		return;
	config_set_bool(cfg, "myobs", "ThemeBlackMigrated", true);
	if (!config_has_user_value(cfg, "Appearance", "Theme"))
		return; /* follows DEFAULT_THEME already */
	const char *cur = config_get_string(cfg, "Appearance", "Theme");
	if (!cur || strcmp(cur, kOldDefault) != 0)
		return;
	config_set_string(cfg, "Appearance", "Theme", kBlack);
	if (App()->SetTheme(kBlack))
		blog(LOG_INFO, "[myobs] switched theme from the old myobs default to myobs Black");
	config_save_safe(cfg, "tmp", nullptr);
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
	at(700, [main, shot]() {
		Ui::OBSBasic *ui = MyobsBridge::ui(main);
		shot(ui->menu_File, "menu");
		ui->menu_File->hide();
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

void MyobsThemeInit(OBSBasic *main)
{
	MigrateTheme();

	auto *watcher = new DockWatcher(main);
	main->installEventFilter(watcher);
	QObject::connect(App(), &OBSApp::StyleChanged, watcher, [watcher]() { watcher->Schedule(); });
	watcher->Schedule();
	QTimer::singleShot(3000, watcher, [watcher]() { watcher->Schedule(); });

	ThemeTest(main);
}
