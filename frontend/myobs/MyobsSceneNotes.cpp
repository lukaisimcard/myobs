/* myobs: Scene Notes dock (Docks > Scene Notes).
 * Rich text notes for every scene (talking points, links, reminders). The dock follows the program
 * scene, or the preview scene in Studio Mode. Notes live in the scene's private settings
 * ("myobs_notes", HTML), so they are saved in the scene collection and survive renames. */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>

#include <QColorDialog>
#include <QLabel>
#include <QPointer>
#include <QTextEdit>
#include <QTextList>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>

using namespace std;

namespace myobs {

namespace {

class NotesWidget;
QPointer<NotesWidget> notesInstance;

class NotesWidget : public QWidget {
	QLabel *title;
	QTextEdit *edit;
	QTimer saveTimer;
	OBSWeakSource scene;
	bool dirty = false;
	bool settingText = false;

public:
	NotesWidget(QWidget *parent) : QWidget(parent)
	{
		notesInstance = this;
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		v->setSpacing(4);

		title = new QLabel;
		title->setObjectName("myobsNotesTitle");
		QFont f = title->font();
		f.setBold(true);
		title->setFont(f);
		v->addWidget(title);

		auto *bar = new QToolBar;
		bar->setIconSize(QSize(16, 16));
		v->addWidget(bar);

		edit = new QTextEdit;
		edit->setObjectName("myobsNotesEdit");
		edit->setAcceptRichText(true);
		edit->setPlaceholderText(T("Myobs.Notes.Placeholder"));
		v->addWidget(edit, 1);

		auto addFmt = [&](const QString &text, const QString &tip, auto fn, bool checkable = false) {
			QAction *a = bar->addAction(text);
			a->setToolTip(tip);
			a->setCheckable(checkable);
			connect(a, &QAction::triggered, this, fn);
			return a;
		};
		QAction *bold = addFmt("B", T("Myobs.Notes.Bold"), [this](bool on) {
			edit->setFontWeight(on ? QFont::Bold : QFont::Normal);
		}, true);
		bold->setShortcut(QKeySequence::Bold);
		bold->setShortcutContext(Qt::WidgetWithChildrenShortcut);
		QAction *italic = addFmt("I", T("Myobs.Notes.Italic"), [this](bool on) { edit->setFontItalic(on); }, true);
		italic->setShortcut(QKeySequence::Italic);
		italic->setShortcutContext(Qt::WidgetWithChildrenShortcut);
		QAction *under = addFmt("U", T("Myobs.Notes.Underline"), [this](bool on) { edit->setFontUnderline(on); }, true);
		under->setShortcut(QKeySequence::Underline);
		under->setShortcutContext(Qt::WidgetWithChildrenShortcut);
		addAction(bold);
		addAction(italic);
		addAction(under);
		{
			QFont bf = bold->font();
			bf.setBold(true);
			bold->setFont(bf);
			QFont itf = italic->font();
			itf.setItalic(true);
			italic->setFont(itf);
			QFont uf = under->font();
			uf.setUnderline(true);
			under->setFont(uf);
		}
		bar->addSeparator();
		addFmt(QString::fromUtf8("\u2022"), T("Myobs.Notes.Bullets"), [this]() {
			QTextCursor c = edit->textCursor();
			if (QTextList *l = c.currentList()) {
				QTextBlockFormat bf;
				bf.setIndent(0);
				l->remove(c.block());
				c.setBlockFormat(bf);
			} else {
				c.createList(QTextListFormat::ListDisc);
			}
		});
		addFmt("A+", T("Myobs.Notes.Bigger"), [this]() { Resize(2); });
		addFmt("A-", T("Myobs.Notes.Smaller"), [this]() { Resize(-2); });
		addFmt(QString::fromUtf8("\u25A0"), T("Myobs.Notes.Color"), [this]() {
			QColor c = QColorDialog::getColor(edit->textColor(), this, T("Myobs.Notes.Color"));
			if (c.isValid())
				edit->setTextColor(c);
		});
		addFmt(QString::fromUtf8("\u232B"), T("Myobs.Notes.Clear"), [this]() {
			QTextCursor c = edit->textCursor();
			c.setCharFormat(QTextCharFormat());
			edit->setCurrentCharFormat(QTextCharFormat());
		});

		connect(edit, &QTextEdit::currentCharFormatChanged, this, [bold, italic, under](const QTextCharFormat &f) {
			bold->setChecked(f.fontWeight() >= QFont::Bold);
			italic->setChecked(f.fontItalic());
			under->setChecked(f.fontUnderline());
		});

		saveTimer.setSingleShot(true);
		saveTimer.setInterval(800);
		connect(&saveTimer, &QTimer::timeout, this, [this]() { Flush(); });
		connect(edit, &QTextEdit::textChanged, this, [this]() {
			if (settingText)
				return;
			dirty = true;
			saveTimer.start();
		});

		obs_frontend_add_event_callback(OnEvent, this);
		Follow();
	}

	~NotesWidget() override { obs_frontend_remove_event_callback(OnEvent, this); }

	void Resize(int delta)
	{
		qreal size = edit->fontPointSize();
		if (size <= 0)
			size = edit->font().pointSizeF();
		edit->setFontPointSize(max<qreal>(6, size + delta));
	}

	static void OnEvent(enum obs_frontend_event event, void *data)
	{
		auto *w = static_cast<NotesWidget *>(data);
		switch (event) {
		case OBS_FRONTEND_EVENT_SCENE_CHANGED:
		case OBS_FRONTEND_EVENT_PREVIEW_SCENE_CHANGED:
		case OBS_FRONTEND_EVENT_STUDIO_MODE_ENABLED:
		case OBS_FRONTEND_EVENT_STUDIO_MODE_DISABLED:
		case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		case OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED: /* renames */
		case OBS_FRONTEND_EVENT_FINISHED_LOADING:
			w->Follow();
			break;
		case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		case OBS_FRONTEND_EVENT_EXIT:
			w->Flush();
			w->scene = nullptr;
			break;
		default:
			break;
		}
	}

	/* writes the pending text into the scene it was typed for */
	void Flush()
	{
		saveTimer.stop();
		if (!dirty)
			return;
		dirty = false;
		OBSSourceAutoRelease src = obs_weak_source_get_source(scene);
		if (!src)
			return;
		OBSDataAutoRelease priv = obs_source_get_private_settings(src);
		if (edit->toPlainText().trimmed().isEmpty())
			obs_data_erase(priv, "myobs_notes");
		else
			obs_data_set_string(priv, "myobs_notes", edit->toHtml().toUtf8().constData());
		obs_frontend_save();
	}

	void Follow()
	{
		OBSSourceAutoRelease cur = obs_frontend_preview_program_mode_active()
						   ? obs_frontend_get_current_preview_scene()
						   : obs_frontend_get_current_scene();
		OBSSourceAutoRelease old = obs_weak_source_get_source(scene);
		if (cur && old == cur) {
			title->setText(QString(T("Myobs.Notes.For")).arg(QString::fromUtf8(obs_source_get_name(cur))));
			return;
		}
		Flush();
		scene = cur ? OBSGetWeakRef(cur) : OBSWeakSource();
		settingText = true;
		if (cur) {
			OBSDataAutoRelease priv = obs_source_get_private_settings(cur);
			edit->setHtml(QString::fromUtf8(obs_data_get_string(priv, "myobs_notes")));
			title->setText(QString(T("Myobs.Notes.For")).arg(QString::fromUtf8(obs_source_get_name(cur))));
		} else {
			edit->clear();
			title->setText(QString());
		}
		edit->setEnabled(cur != nullptr);
		settingText = false;
	}

	/* test hook */
	void TestType(const QString &html)
	{
		edit->setHtml(html);
		Flush();
	}
	QString TestText() const { return edit->toPlainText(); }
};

} // namespace

QDockWidget *CreateSceneNotesDock(OBSBasic *main)
{
	auto *dock = new QDockWidget(main);
	dock->setObjectName("myobsSceneNotesDock");
	dock->setWindowTitle(T("Myobs.Notes"));
	dock->setWidget(new NotesWidget(dock));
	dock->setMinimumWidth(200);
	dock->setVisible(false);
	return dock;
}

/* uitest: notes:set:<html>, notes:log */
void NotesTest(const QString &arg)
{
	if (!notesInstance)
		return;
	QString cmd = arg.section(':', 0, 0), v = arg.section(':', 1);
	if (cmd == "set")
		notesInstance->TestType(v);
	blog(LOG_INFO, "[myobs] uitest notes: '%s'", notesInstance->TestText().toUtf8().constData());
}

} // namespace myobs
