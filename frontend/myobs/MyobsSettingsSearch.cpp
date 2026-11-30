/* myobs: search box in Settings. Typing filters the page list to pages that contain a matching
 * label, checkbox, button, group title or dropdown entry, highlights the matches and scrolls to
 * the first one. Enter jumps to the next match (across pages), Esc clears, Ctrl+F focuses.
 * The settings dialog is not modified: an application event filter adds the box when it opens. */
#include "Myobs.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QScrollArea>
#include <QShortcut>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

using namespace std;

namespace myobs {

namespace {

const char *kOrigStyle = "myobsOrigStyle";
const char *kHighlight = "background-color: rgba(255, 200, 40, 70); border: 1px solid rgba(255, 200, 40, 200);"
			 " border-radius: 3px;";

QString Clean(QString s)
{
	return s.remove('&').simplified();
}

bool Matches(const QString &text, const QStringList &words)
{
	if (text.isEmpty())
		return false;
	for (const QString &w : words)
		if (!text.contains(w, Qt::CaseInsensitive))
			return false;
	return true;
}

class SettingsSearch : public QObject {
public:
	SettingsSearch(QDialog *dlg, QListWidget *list, QStackedWidget *pages, QLineEdit *edit)
		: QObject(dlg),
		  dlg(dlg),
		  list(list),
		  pages(pages),
		  edit(edit)
	{
		connect(edit, &QLineEdit::textChanged, this, [this]() { Search(); });
		connect(edit, &QLineEdit::returnPressed, this, [this]() { Next(); });
		connect(list, &QListWidget::currentRowChanged, this, [this]() {
			/* page changes (by click or by us): show its matches */
			QTimer::singleShot(0, this, [this]() { HighlightCurrent(false); });
		});
		edit->installEventFilter(this);
		auto *focus = new QShortcut(QKeySequence::Find, dlg);
		connect(focus, &QShortcut::activated, edit, [this]() {
			this->edit->setFocus();
			this->edit->selectAll();
		});
	}

	/* exposed for the UI test */
	int MatchCount() const
	{
		int n = 0;
		for (auto &m : matches)
			n += (int)m.size();
		return n;
	}

protected:
	bool eventFilter(QObject *obj, QEvent *e) override
	{
		if (obj == edit && e->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(e)->key() == Qt::Key_Escape &&
		    !edit->text().isEmpty()) {
			edit->clear();
			return true; /* don't close the dialog */
		}
		return false;
	}

private:
	QDialog *dlg;
	QListWidget *list;
	QStackedWidget *pages;
	QLineEdit *edit;
	vector<vector<QPointer<QWidget>>> matches; /* per page */
	vector<QPointer<QWidget>> highlighted;
	int cursor = -1; /* index into the current page's matches for Enter */

	static QString TextOf(QWidget *w)
	{
		if (auto *l = qobject_cast<QLabel *>(w))
			return Clean(l->text());
		if (auto *b = qobject_cast<QAbstractButton *>(w))
			return Clean(b->text()) + " " + w->toolTip();
		if (auto *g = qobject_cast<QGroupBox *>(w))
			return Clean(g->title());
		if (auto *c = qobject_cast<QComboBox *>(w)) {
			QString s;
			for (int i = 0; i < c->count(); i++)
				s += c->itemText(i) + "\n";
			return s;
		}
		return QString();
	}

	void ClearHighlights()
	{
		for (auto &w : highlighted) {
			if (!w)
				continue;
			w->setStyleSheet(w->property(kOrigStyle).toString());
			w->setProperty(kOrigStyle, QVariant());
		}
		highlighted.clear();
	}

	void Search()
	{
		ClearHighlights();
		matches.assign(pages->count(), {});
		cursor = -1;
		QStringList words = edit->text().simplified().split(' ', Qt::SkipEmptyParts);

		int firstHit = -1;
		for (int i = 0; i < list->count(); i++) {
			QListWidgetItem *item = list->item(i);
			if (words.isEmpty()) {
				item->setHidden(false);
				item->setToolTip(QString());
				continue;
			}
			QWidget *page = pages->widget(i);
			if (page) {
				for (QWidget *w : page->findChildren<QWidget *>()) {
					/* skip widgets on hidden sub pages (eg. Simple vs Advanced output) */
					if (!w->isVisibleTo(page) && !w->isVisible())
						continue;
					if (Matches(TextOf(w), words))
						matches[i].push_back(w);
				}
			}
			bool pageNameHit = Matches(item->text(), words);
			bool hit = pageNameHit || !matches[i].empty();
			item->setHidden(!hit);
			item->setToolTip(hit ? T("Myobs.SettingsSearch.Matches").arg(matches[i].size()) : QString());
			if (hit && firstHit < 0)
				firstHit = i;
		}

		edit->setStyleSheet(!words.isEmpty() && firstHit < 0 ? "color: #ff7060;" : "");
		if (firstHit >= 0 && (list->currentRow() < 0 || list->item(list->currentRow())->isHidden()))
			list->setCurrentRow(firstHit);
		else
			HighlightCurrent(false);
		blog(LOG_DEBUG, "[myobs] settings search '%s': %d matches", edit->text().toUtf8().constData(),
		     MatchCount());
	}

	void HighlightCurrent(bool advance)
	{
		ClearHighlights();
		int row = list->currentRow();
		if (row < 0 || row >= (int)matches.size() || edit->text().trimmed().isEmpty())
			return;
		auto &m = matches[row];
		for (auto &w : m) {
			if (!w)
				continue;
			w->setProperty(kOrigStyle, w->styleSheet());
			/* type selector keeps the highlight off child widgets */
			w->setStyleSheet(w->styleSheet() + QString("\n%1 { %2 }").arg(w->metaObject()->className(), kHighlight));
			highlighted.push_back(w);
		}
		if (m.empty())
			return;
		if (!advance)
			cursor = 0;
		cursor = cursor % (int)m.size();
		QWidget *target = m[cursor];
		if (!target)
			return;
		for (QWidget *p = target->parentWidget(); p; p = p->parentWidget()) {
			if (auto *area = qobject_cast<QScrollArea *>(p)) {
				area->ensureWidgetVisible(target, 50, 80);
				break;
			}
		}
	}

	/* Enter: next match on this page, then the first match of the next matching page */
	void Next()
	{
		int row = list->currentRow();
		if (row >= 0 && row < (int)matches.size() && cursor + 1 < (int)matches[row].size()) {
			cursor++;
			HighlightCurrent(true);
			return;
		}
		for (int k = 1; k <= list->count(); k++) {
			int r = (row + k) % list->count();
			if (!list->item(r)->isHidden() && r < (int)matches.size() && !matches[r].empty()) {
				list->setCurrentRow(r);
				return;
			}
		}
	}
};

class SettingsWatcher : public QObject {
public:
	using QObject::QObject;

protected:
	bool eventFilter(QObject *obj, QEvent *e) override
	{
		if (e->type() == QEvent::Show && obj->isWidgetType() && obj->inherits("OBSBasicSettings") &&
		    !obj->property("myobsSearch").toBool()) {
			obj->setProperty("myobsSearch", true);
			Attach(static_cast<QDialog *>(obj));
		}
		return false;
	}

private:
	static void Attach(QDialog *dlg)
	{
		auto *list = dlg->findChild<QListWidget *>("listWidget");
		auto *pages = dlg->findChild<QStackedWidget *>("settingsPages");
		if (!list || !pages)
			return;
		QBoxLayout *row = nullptr;
		for (QBoxLayout *l : dlg->findChildren<QBoxLayout *>())
			if (l->indexOf(list) >= 0) {
				row = l;
				break;
			}
		if (!row)
			return;

		int idx = row->indexOf(list);
		row->removeWidget(list);
		auto *side = new QWidget(dlg);
		side->setObjectName("myobsSettingsSide");
		side->setMaximumWidth(list->maximumWidth());
		side->setSizePolicy(list->sizePolicy());
		auto *v = new QVBoxLayout(side);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(4);
		auto *edit = new QLineEdit(side);
		edit->setObjectName("myobsSettingsSearch");
		edit->setPlaceholderText(T("Myobs.SettingsSearch.Placeholder"));
		edit->setClearButtonEnabled(true);
		v->addWidget(edit);
		v->addWidget(list, 1);
		row->insertWidget(idx, side);
		new SettingsSearch(dlg, list, pages, edit);
	}
};

} // namespace

void InitSettingsSearch(OBSBasic *main)
{
	qApp->installEventFilter(new SettingsWatcher(main));
}

} // namespace myobs
