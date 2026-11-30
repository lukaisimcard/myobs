/* myobs: command palette (Ctrl+K). Fuzzy search over scenes, sources, filters,
 * every menu action and the Settings pages. */
#include "Myobs.hpp"
#include "MyobsCategories.hpp"

#include <QDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <vector>

using namespace std;

namespace myobs {

struct PaletteEntry {
	QString kind;
	QString label;
	function<void()> run;
};

/* Subsequence match. Higher is better, -1 means no match. Rewards consecutive letters and
 * matches at word starts, so "src prop" finds "Source: Webcam - Properties". */
static int FuzzyScore(const QString &needle, const QString &hay)
{
	if (needle.isEmpty())
		return 0;
	int score = 0, hi = 0, run = 0;
	for (QChar c : needle) {
		if (c.isSpace())
			continue;
		bool found = false;
		while (hi < hay.size()) {
			QChar h = hay[hi];
			if (h.toLower() == c.toLower()) {
				bool wordStart = hi == 0 || !hay[hi - 1].isLetterOrNumber();
				score += 1 + (run > 0 ? 3 * run : 0) + (wordStart ? 6 : 0);
				run++;
				hi++;
				found = true;
				break;
			}
			run = 0;
			hi++;
		}
		if (!found)
			return -1;
	}
	return score * 100 / (100 + hay.size()); /* prefer shorter labels */
}

static void CollectMenu(QMenu *menu, const QString &path, vector<PaletteEntry> &out)
{
	for (QAction *a : menu->actions()) {
		if (a->isSeparator() || !a->isVisible())
			continue;
		QString text = a->text().remove('&');
		if (QMenu *sub = a->menu()) {
			CollectMenu(sub, path + " > " + text, out);
			continue;
		}
		if (text.isEmpty() || a->objectName() == "myobsCommandPalette")
			continue;
		QString label = path + " > " + text;
		if (a->isCheckable())
			label += a->isChecked() ? "  [on]" : "  [off]";
		QPointer<QAction> act = a;
		out.push_back({T("Myobs.Palette.Menu"), label, [act]() {
				       if (act && act->isEnabled())
					       act->trigger();
			       }});
	}
}

static vector<PaletteEntry> Collect(OBSBasic *main)
{
	vector<PaletteEntry> out;

	/* scenes */
	obs_frontend_source_list scenes = {};
	obs_frontend_get_scenes(&scenes);
	for (size_t i = 0; i < scenes.sources.num; i++) {
		OBSSource s = scenes.sources.array[i];
		out.push_back({T("Myobs.Palette.Scene"), QString::fromUtf8(obs_source_get_name(s)),
			       [s]() { obs_frontend_set_current_scene(s); }});
	}
	obs_frontend_source_list_free(&scenes);

	/* sources */
	vector<OBSSource> sources;
	obs_enum_sources(
		[](void *p, obs_source_t *src) {
			static_cast<vector<OBSSource> *>(p)->push_back(src);
			return true;
		},
		&sources);
	for (OBSSource &s : sources) {
		QString name = QString::fromUtf8(obs_source_get_name(s));
		out.push_back({T("Myobs.Palette.Source"), name + " - " + T("Properties"),
			       [s]() { obs_frontend_open_source_properties(s); }});
		out.push_back({T("Myobs.Palette.Filters"), name + " - " + T("Filters"),
			       [s]() { obs_frontend_open_source_filters(s); }});
	}

	/* settings pages */
	static const char *pages[] = {"Basic.Settings.General", "Basic.Settings.Appearance", "Basic.Settings.Stream",
				      "Basic.Settings.Output",  "Basic.Settings.Audio",      "Basic.Settings.Video",
				      "Basic.Settings.Hotkeys", "Basic.Settings.Accessibility",
				      "Basic.Settings.Advanced"};
	for (const char *page : pages)
		out.push_back({T("Myobs.Palette.Settings"), T(page),
			       [main, page]() { OpenSettingsPage(main, page); }});

	/* add filter / add source by category (MyobsCategories.cpp) */
	CollectCategoryEntries(main, [&out](const QString &kind, const QString &label, function<void()> run) {
		out.push_back({kind, label, run});
	});

	/* every menu entry */
	for (QAction *a : main->menuBar()->actions())
		if (a->menu())
			CollectMenu(a->menu(), a->text().remove('&'), out);

	return out;
}

class CommandPalette : public QDialog {
	vector<PaletteEntry> entries;
	QLineEdit *edit;
	QListWidget *list;

public:
	CommandPalette(OBSBasic *main) : QDialog(main, Qt::Popup | Qt::FramelessWindowHint)
	{
		setAttribute(Qt::WA_DeleteOnClose);
		setObjectName("myobsCommandPalette");
		entries = Collect(main);

		auto *layout = new QVBoxLayout(this);
		layout->setContentsMargins(8, 8, 8, 8);
		edit = new QLineEdit;
		edit->setPlaceholderText(T("Myobs.Palette.Placeholder"));
		edit->setClearButtonEnabled(true);
		list = new QListWidget;
		list->setUniformItemSizes(true);
		layout->addWidget(edit);
		layout->addWidget(list);
		edit->installEventFilter(this);

		connect(edit, &QLineEdit::textChanged, this, [this](const QString &t) { Filter(t); });
		connect(edit, &QLineEdit::returnPressed, this, [this]() { Run(list->currentItem()); });
		connect(list, &QListWidget::itemActivated, this, [this](QListWidgetItem *it) { Run(it); });

		int w = min(640, main->width() - 40);
		resize(w, 420);
		QPoint topCenter = main->mapToGlobal(QPoint(main->width() / 2, 0));
		move(topCenter.x() - w / 2, topCenter.y() + 60);
		Filter({});
		edit->setFocus();
	}

private:
	void Filter(const QString &text)
	{
		vector<pair<int, int>> scored;
		for (int i = 0; i < (int)entries.size(); i++) {
			int s = FuzzyScore(text, entries[i].kind + ": " + entries[i].label);
			if (s >= 0)
				scored.push_back({s, i});
		}
		stable_sort(scored.begin(), scored.end(), [](auto &a, auto &b) { return a.first > b.first; });
		list->clear();
		for (size_t n = 0; n < scored.size() && n < 200; n++) {
			auto &e = entries[scored[n].second];
			auto *item = new QListWidgetItem(e.kind + ":  " + e.label, list);
			item->setData(Qt::UserRole, scored[n].second);
		}
		if (list->count())
			list->setCurrentRow(0);
	}

	void Run(QListWidgetItem *item)
	{
		if (!item)
			return;
		auto run = entries[item->data(Qt::UserRole).toInt()].run;
		close();
		/* run after the popup is gone, the action may open a modal dialog */
		QTimer::singleShot(0, App(), run);
	}

	bool eventFilter(QObject *obj, QEvent *event) override
	{
		if (obj == edit && event->type() == QEvent::KeyPress) {
			auto *key = static_cast<QKeyEvent *>(event);
			int row = list->currentRow();
			switch (key->key()) {
			case Qt::Key_Down:
				list->setCurrentRow(min(row + 1, list->count() - 1));
				return true;
			case Qt::Key_Up:
				list->setCurrentRow(max(row - 1, 0));
				return true;
			case Qt::Key_PageDown:
				list->setCurrentRow(min(row + 10, list->count() - 1));
				return true;
			case Qt::Key_PageUp:
				list->setCurrentRow(max(row - 10, 0));
				return true;
			case Qt::Key_Escape:
				close();
				return true;
			}
		}
		return QDialog::eventFilter(obj, event);
	}
};

void ShowCommandPalette(OBSBasic *main)
{
	auto *palette = new CommandPalette(main);
	palette->show();
	palette->activateWindow();
}

} // namespace myobs
