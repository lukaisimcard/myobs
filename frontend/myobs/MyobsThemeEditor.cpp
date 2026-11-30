/* myobs: Theme Editor.
 *
 * Reads the variables of any installed theme (its whole .obt/.ovt chain), shows them grouped with
 * color pickers (alpha), number fields and quick controls (accent, darkness, roundness, density,
 * font), optional gradients and an "Extra QSS" box. Changes are previewed live by writing a hidden
 * preview .ovt and switching the app to it. Saving writes a normal variant theme
 * (id com.myobs.user.<slug>, extends the theme it started from) into <config>/obs-studio/themes,
 * which OBS scans at startup, and selects it. Export/import uses one JSON file (*.myobstheme)
 * holding the .ovt text, the user theme images it references and a preview screenshot.
 *
 * The editor state (quick controls, gradients, extra QSS) is stored base64 encoded in a comment
 * at the end of the generated .ovt, so reopening or importing a theme restores every control. */

#include "MyobsThemeEditor.hpp"
#include "Myobs.hpp"

#include <util/config-file.h>

#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <ui-config.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>

/* OBSApp befriends this class: the editor registers saved/imported themes in the theme table
 * without a restart (OBSApp::FindThemes can only run once, it rebuilds dependency lists). */
class MyobsThemeBridge {
public:
	static QHash<QString, OBSTheme> &Themes() { return App()->themes; }
	/* QHash insert/remove can move entries: re-point OBSApp::currentTheme at once */
	static void Repoint(const QString &id) { App()->currentTheme = App()->GetTheme(id); }
};

namespace myobs {
namespace {

constexpr double kPi = 3.14159265358979323846;
const QString kUserPrefix = QStringLiteral("com.myobs.user.");
const QString kPreviewId = QStringLiteral("com.myobs.user.__preview");
const QString kStateTag = QStringLiteral("myobs-theme-editor-state");
const QString kFallbackBase = QStringLiteral("com.obsproject.Yami");
constexpr qint64 kMaxPackage = 25 * 1024 * 1024;
constexpr qint64 kMaxAsset = 5 * 1024 * 1024;
constexpr qint64 kMaxAssets = 20 * 1024 * 1024;
constexpr qint64 kMaxThemeText = 1024 * 1024;

/* ---------------------------------------------------------------- files and theme table */

QString UserThemesDir()
{
	char buf[1024];
	if (GetAppConfigPath(buf, sizeof(buf), "obs-studio/themes") <= 0)
		return {};
	QString dir = QDir(QString::fromUtf8(buf)).absolutePath();
	QDir().mkpath(dir);
	return dir;
}

QString PreviewDir()
{
	char buf[1024];
	if (GetAppConfigPath(buf, sizeof(buf), "obs-studio/myobs-theme-preview") <= 0)
		return {};
	QString dir = QDir(QString::fromUtf8(buf)).absolutePath();
	QDir().mkpath(dir);
	return dir;
}

QString PathStr(const std::filesystem::path &p)
{
	return QString::fromStdWString(p.wstring());
}

QString ReadText(const QString &path, qint64 limit = 4 * 1024 * 1024)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly) || f.size() > limit)
		return {};
	return QString::fromUtf8(f.readAll());
}

bool WriteBytes(const QString &path, const QByteArray &data)
{
	QDir().mkpath(QFileInfo(path).absolutePath());
	QSaveFile f(path);
	if (!f.open(QIODevice::WriteOnly))
		return false;
	f.write(data);
	return f.commit();
}

QString CurrentThemeId()
{
	OBSTheme *t = App()->GetTheme();
	return t ? t->id : QString();
}

void SaveThemeChoice(const QString &id)
{
	config_t *cfg = App()->GetUserConfig();
	config_set_string(cfg, "Appearance", "Theme", id.toUtf8().constData());
	config_save_safe(cfg, "tmp", nullptr);
}

/* Inserting into the theme table can rehash it, which invalidates OBSApp::currentTheme. Every
 * caller switches the theme (SetTheme re-reads the pointer) right after changing the table. */
bool RegisterTheme(const QString &id, const QString &name, const QString &author, const QString &extends,
		   const QString &path, bool visible)
{
	OBSTheme *base = App()->GetTheme(extends);
	if (!base || base->isHighContrast)
		return false;
	OBSTheme t;
	t.id = id;
	t.name = name;
	t.author = author;
	t.extends = extends;
	t.parent = base->isBaseTheme ? base->id : base->parent;
	t.dependencies = base->dependencies;
	t.dependencies << base->id;
	std::filesystem::path p(path.toStdWString());
	t.location = std::filesystem::absolute(p);
	t.filename = p.stem();
	t.isDark = base->isDark;
	t.isVisible = visible;
	t.isBaseTheme = false;
	t.isHighContrast = false;
	const QString cur = CurrentThemeId();
	MyobsThemeBridge::Themes()[id] = std::move(t);
	MyobsThemeBridge::Repoint(cur);
	return true;
}

/* ---------------------------------------------------------------- theme text parsing */

QString StripComments(const QString &s)
{
	static const QRegularExpression re(R"(/\*.*?\*/)", QRegularExpression::DotMatchesEverythingOption);
	QString out = s;
	return out.remove(re);
}

QString Block(const QString &text, const QString &tag, qsizetype *start = nullptr, qsizetype *end = nullptr)
{
	qsizetype i = text.indexOf("@" + tag);
	if (i < 0)
		return {};
	qsizetype open = text.indexOf('{', i);
	qsizetype close = open < 0 ? -1 : text.indexOf('}', open);
	if (open < 0 || close < 0)
		return {};
	if (start)
		*start = i;
	if (end)
		*end = close + 1;
	return text.mid(open + 1, close - open - 1);
}

struct VarEntry {
	QString name, raw;
};

QList<VarEntry> ParseVars(const QString &text)
{
	QList<VarEntry> out;
	static const QRegularExpression editable(R"(\s*!\s*editable\s*$)");
	const QString body = Block(StripComments(text), "OBSThemeVars");
	for (QString stmt : body.split(';')) {
		stmt = stmt.trimmed();
		if (!stmt.startsWith("--"))
			continue;
		qsizetype c = stmt.indexOf(':');
		if (c < 0)
			continue;
		QString name = stmt.mid(2, c - 2).trimmed();
		QString raw = stmt.mid(c + 1).trimmed();
		raw.remove(editable);
#ifdef _WIN32
		const QString mine = "os_win_";
#elif __APPLE__
		const QString mine = "os_mac_";
#else
		const QString mine = "os_lin_";
#endif
		if (name.startsWith(mine))
			name = name.mid(mine.size());
		else if (name.startsWith("os_"))
			continue;
		if (name.isEmpty() || name.startsWith("obs") || raw.isEmpty())
			continue;
		out.append({name, raw});
	}
	return out;
}

QMap<QString, QString> ParseMeta(const QString &text)
{
	QMap<QString, QString> m;
	static const QRegularExpression re(R"re((\w+)\s*:\s*(?:'([^']*)'|"([^"]*)")\s*;)re");
	auto it = re.globalMatch(Block(StripComments(text), "OBSThemeMeta"));
	while (it.hasNext()) {
		auto mm = it.next();
		m[mm.captured(1)] = mm.capturedStart(2) >= 0 ? mm.captured(2) : mm.captured(3);
	}
	return m;
}

QString CleanMeta(QString s, int maxLen = 64)
{
	static const QRegularExpression bad(R"(['"\\;{}@*/\r\n\t])");
	s.remove(bad);
	return s.trimmed().left(maxLen);
}

QString BuildMeta(const QString &name, const QString &id, const QString &extends, const QString &author, bool dark)
{
	return QString("@OBSThemeMeta {\n    name: '%1';\n    id: '%2';\n    extends: '%3';\n    author: '%4';\n"
		       "    dark: '%5';\n}")
		.arg(CleanMeta(name), id, CleanMeta(extends, 128), CleanMeta(author), dark ? "true" : "false");
}

/* replaces the @OBSThemeMeta block (comments around it stay) */
QString ReplaceMeta(const QString &text, const QString &meta)
{
	qsizetype s = 0, e = 0;
	if (Block(text, "OBSThemeMeta", &s, &e).isNull())
		return meta + "\n\n" + text;
	return text.left(s) + meta + text.mid(e);
}

QJsonObject ReadState(const QString &text)
{
	static const QRegularExpression re("/\\* " + kStateTag + R"( ([A-Za-z0-9+/=]+) \*/)");
	auto m = re.match(text);
	if (!m.hasMatch())
		return {};
	return QJsonDocument::fromJson(QByteArray::fromBase64(m.captured(1).toLatin1())).object();
}

QString StateComment(const QJsonObject &o)
{
	return "/* " + kStateTag + " " +
	       QString::fromLatin1(QJsonDocument(o).toJson(QJsonDocument::Compact).toBase64()) + " */\n";
}

QString WithState(const QString &text, const QJsonObject &o)
{
	static const QRegularExpression re("/\\* " + kStateTag + R"( [A-Za-z0-9+/=]+ \*/\n?)");
	QString out = text;
	out.remove(re);
	if (!out.endsWith('\n'))
		out += '\n';
	return out + StateComment(o);
}

QString Slug(const QString &name)
{
	QString s;
	for (QChar c : name.toLower()) {
		if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
			s += c;
		else if (!s.endsWith('_'))
			s += '_';
	}
	while (s.startsWith('_'))
		s.remove(0, 1);
	while (s.endsWith('_'))
		s.chop(1);
	s = s.left(40);
	return s.isEmpty() ? QString("theme") : s;
}

QString UserThemePath(const QString &slug)
{
	return UserThemesDir() + "/myobs_user_" + slug + ".ovt";
}

QString SidecarPng(const QString &ovtPath)
{
	QFileInfo fi(ovtPath);
	return fi.absolutePath() + "/" + fi.completeBaseName() + ".png";
}

QString UniqueSlug(const QString &want)
{
	QString slug = want;
	for (int n = 2; App()->GetTheme(kUserPrefix + slug) || QFile::exists(UserThemePath(slug)); n++)
		slug = want + "_" + QString::number(n);
	return slug;
}

/* ---------------------------------------------------------------- colors */

QColor ParseColorRaw(QString raw)
{
	raw = raw.trimmed();
	if (raw.size() >= 2 && (raw.startsWith('\'') || raw.startsWith('"')) && raw.endsWith(raw[0]))
		raw = raw.mid(1, raw.size() - 2).trimmed();
	if (raw.compare("transparent", Qt::CaseInsensitive) == 0)
		return QColor(0, 0, 0, 0);
	if (raw.startsWith('#')) {
		QString h = raw.mid(1);
		if (h.size() == 8) {
			QColor c("#" + h.left(6));
			c.setAlpha(h.mid(6, 2).toInt(nullptr, 16));
			return c;
		}
		if (h.size() == 3 || h.size() == 6)
			return QColor(raw);
		return {};
	}
	static const QRegularExpression rgb(
		R"(^rgba?\(\s*([\d.]+)\s*,\s*([\d.]+)\s*,\s*([\d.]+)\s*(?:,\s*([\d.]+%?)\s*)?\)$)");
	auto m = rgb.match(raw);
	if (!m.hasMatch())
		return {};
	QColor c(qBound(0, m.captured(1).toInt(), 255), qBound(0, m.captured(2).toInt(), 255),
		 qBound(0, m.captured(3).toInt(), 255));
	if (m.capturedStart(4) >= 0) {
		QString a = m.captured(4);
		double v = a.endsWith('%') ? a.chopped(1).toDouble() / 100.0 : a.toDouble();
		if (v > 1.0)
			v /= 255.0;
		c.setAlphaF(qBound(0.0, v, 1.0));
	}
	return c;
}

/* theme variable value: #RRGGBB, or a quoted rgba() string (OBS colors have no alpha, strings are
 * pasted into the QSS as they are). Qt palette entries need real colors, so they stay opaque. */
QString ColorRaw(const QColor &c, const QString &name)
{
	if (c.alpha() == 255 || name.startsWith("palette_"))
		return c.name(QColor::HexRgb).toUpper();
	return QString("'rgba(%1, %2, %3, %4)'")
		.arg(c.red())
		.arg(c.green())
		.arg(c.blue())
		.arg(QString::number(c.alphaF(), 'f', 3));
}

QString ColorQss(const QColor &c)
{
	if (c.alpha() == 255)
		return c.name(QColor::HexRgb).toUpper();
	return QString("rgba(%1, %2, %3, %4)")
		.arg(c.red())
		.arg(c.green())
		.arg(c.blue())
		.arg(QString::number(c.alphaF(), 'f', 3));
}

QColor WithLightness(const QColor &c, double delta)
{
	float h, s, l, a;
	c.getHslF(&h, &s, &l, &a);
	return QColor::fromHslF(h, s, qBound(0.0, l + delta, 1.0), a);
}

QColor Mix(const QColor &a, const QColor &b, double t)
{
	return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t, a.greenF() + (b.greenF() - a.greenF()) * t,
				a.blueF() + (b.blueF() - a.blueF()) * t, 1.0);
}

QColor Darken(const QColor &c, int d)
{
	float h, s, l, a;
	c.getHslF(&h, &s, &l, &a);
	double nl = d > 0 ? l * (1.0 - d / 100.0) : l + (1.0 - l) * (-d / 100.0) * 0.6;
	return QColor::fromHslF(h, s, qBound(0.0, nl, 1.0), a);
}

QIcon SwatchIcon(const QColor &c, bool unset = false)
{
	QPixmap pm(30, 18);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	for (int y = 0; y < 18; y += 6)
		for (int x = 0; x < 30; x += 6)
			p.fillRect(x, y, 6, 6, ((x + y) / 6) % 2 ? QColor(200, 200, 200) : QColor(120, 120, 120));
	if (unset) {
		p.setPen(QPen(QColor(230, 60, 60), 2));
		p.drawLine(2, 16, 28, 2);
	} else if (c.isValid()) {
		p.fillRect(pm.rect(), c);
	}
	p.setPen(QColor(0, 0, 0, 160));
	p.drawRect(0, 0, 29, 17);
	return QIcon(pm);
}

/* ---------------------------------------------------------------- variable groups */

const QStringList kGroups = {"Backgrounds", "Text",    "Accent",     "Buttons",         "Borders",
			     "Lists/Selection", "Docks", "Meters", "Inputs", "Scrollbars",
			     "Fonts and sizes", "Corner radius", "Spacing/padding", "Other"};

/* editor-only variables (empty = theme default) that become rules in the generated QSS */
const QStringList kSynthetic = {"myobs_dock_title_bg",     "myobs_dock_title_text",   "myobs_dock_bg",
				"myobs_meter_fg_nominal",  "myobs_meter_fg_warning",  "myobs_meter_fg_error",
				"myobs_meter_bg_nominal",  "myobs_meter_bg_warning",  "myobs_meter_bg_error"};

QString GroupOf(const QString &n)
{
	auto sw = [&n](std::initializer_list<const char *> l) {
		for (const char *p : l)
			if (n.startsWith(QLatin1String(p)))
				return true;
		return false;
	};
	if (sw({"myobs_meter", "volume_"}))
		return "Meters";
	if (n.contains("dock"))
		return "Docks";
	if (n.contains("radius"))
		return "Corner radius";
	if (sw({"scrollbar_", "settings_scrollbar"}))
		return "Scrollbars";
	if (sw({"font_", "icon_", "input_font"}))
		return "Fonts and sizes";
	if (sw({"padding_", "spacing_", "action_row"}))
		return "Spacing/padding";
	if (sw({"input_", "spinbox_", "toggle_"}))
		return "Inputs";
	if (sw({"button_", "live"}))
		return "Buttons";
	if (sw({"list_", "tab_", "palette_highlight", "highlight_"}))
		return "Lists/Selection";
	if (sw({"primary", "blue", "separator_hover", "palette_link", "accent"}))
		return "Accent";
	if (sw({"text", "white", "palette_text", "palette_windowText", "palette_buttonText"}))
		return "Text";
	if (n.contains("border"))
		return "Borders";
	if (sw({"bg_", "grey", "black", "palette_"}))
		return "Backgrounds";
	return "Other";
}

QString SyntheticLabel(const QString &n)
{
	static const QMap<QString, QString> labels = {
		{"myobs_dock_title_bg", "Dock title background"},
		{"myobs_dock_title_text", "Dock title text"},
		{"myobs_dock_bg", "Dock content background"},
		{"myobs_meter_fg_nominal", "Meter level (normal)"},
		{"myobs_meter_fg_warning", "Meter level (warning)"},
		{"myobs_meter_fg_error", "Meter level (clipping)"},
		{"myobs_meter_bg_nominal", "Meter track (normal)"},
		{"myobs_meter_bg_warning", "Meter track (warning)"},
		{"myobs_meter_bg_error", "Meter track (clipping)"},
	};
	return labels.value(n, n);
}

/* ---------------------------------------------------------------- editor state */

struct Gradient {
	bool on = false;
	QColor a = QColor("#3A3A44"), b = QColor("#101014");
	int angle = 90;
};

const char *kGradientNames[3] = {"Buttons", "Dock title bars", "Menu bar and status bar"};

struct EditorState {
	QString name, author, version = "1.0", baseId;
	QMap<QString, QString> overrides;
	QString accent;    /* empty = theme */
	int darkness = 0;  /* -50 (lighter) .. 50 (darker) */
	int radius = -1;   /* -1 = theme */
	int density = 0;   /* 0 theme, 1 compact, 2 normal, 3 comfy */
	int fontScale = 0; /* 0 = app setting */
	QString fontFamily;
	Gradient grad[3];
	QString extraQss;

	QJsonObject ToJson() const
	{
		QJsonObject o, ov;
		for (auto it = overrides.begin(); it != overrides.end(); ++it)
			ov[it.key()] = it.value();
		o["name"] = name;
		o["author"] = author;
		o["version"] = version;
		o["base"] = baseId;
		o["overrides"] = ov;
		o["accent"] = accent;
		o["darkness"] = darkness;
		o["radius"] = radius;
		o["density"] = density;
		o["fontScale"] = fontScale;
		o["fontFamily"] = fontFamily;
		QJsonArray ga;
		for (const Gradient &g : grad)
			ga.append(QJsonObject{{"on", g.on},
					      {"a", g.a.name(QColor::HexArgb)},
					      {"b", g.b.name(QColor::HexArgb)},
					      {"angle", g.angle}});
		o["gradients"] = ga;
		o["extraQss"] = extraQss;
		return o;
	}

	static EditorState FromJson(const QJsonObject &o)
	{
		EditorState s;
		s.name = o["name"].toString();
		s.author = o["author"].toString();
		s.version = o["version"].toString("1.0");
		s.baseId = o["base"].toString();
		QJsonObject ov = o["overrides"].toObject();
		for (auto it = ov.begin(); it != ov.end(); ++it)
			s.overrides[it.key()] = it.value().toString();
		s.accent = o["accent"].toString();
		s.darkness = qBound(-50, o["darkness"].toInt(0), 50);
		s.radius = qBound(-1, o["radius"].toInt(-1), 30);
		s.density = qBound(0, o["density"].toInt(0), 3);
		s.fontScale = qBound(0, o["fontScale"].toInt(0), 30);
		s.fontFamily = o["fontFamily"].toString();
		QJsonArray ga = o["gradients"].toArray();
		for (int i = 0; i < 3 && i < ga.size(); i++) {
			QJsonObject g = ga[i].toObject();
			s.grad[i].on = g["on"].toBool();
			s.grad[i].a = QColor(g["a"].toString("#3A3A44"));
			s.grad[i].b = QColor(g["b"].toString("#101014"));
			s.grad[i].angle = g["angle"].toInt(90) % 360;
		}
		s.extraQss = o["extraQss"].toString();
		return s;
	}
};

/* all variables of a theme chain, in file order, later files win */
struct ThemeVars {
	QStringList order;
	QMap<QString, QString> vars;
	bool dark = true;
};

ThemeVars LoadChain(const QString &id)
{
	ThemeVars b;
	OBSTheme *t = App()->GetTheme(id);
	if (!t)
		return b;
	b.dark = t->isDark;
	QStringList ids = t->dependencies;
	ids << t->id;
	for (const QString &cid : ids) {
		OBSTheme *c = App()->GetTheme(cid);
		if (!c)
			continue;
		for (const VarEntry &v : ParseVars(ReadText(PathStr(c->location)))) {
			if (!b.vars.contains(v.name))
				b.order << v.name;
			b.vars[v.name] = v.raw;
		}
	}
	return b;
}

QString Gradient2Qss(const Gradient &g, int lighter = 100)
{
	double a = g.angle * kPi / 180.0, cx = std::cos(a) * 0.5, cy = std::sin(a) * 0.5;
	QColor c1 = g.a.lighter(lighter), c2 = g.b.lighter(lighter);
	c1.setAlpha(g.a.alpha());
	c2.setAlpha(g.b.alpha());
	return QString("qlineargradient(x1:%1, y1:%2, x2:%3, y2:%4, stop:0 %5, stop:1 %6)")
		.arg(0.5 - cx, 0, 'f', 3)
		.arg(0.5 - cy, 0, 'f', 3)
		.arg(0.5 + cx, 0, 'f', 3)
		.arg(0.5 + cy, 0, 'f', 3)
		.arg(ColorQss(c1), ColorQss(c2));
}

QString ResolveIn(const QMap<QString, QString> &over, const ThemeVars &base, const QString &name)
{
	static const QRegularExpression alias(R"(^var\(\s*--([\w-]+)\s*\)$)");
	QString raw = over.contains(name) ? over[name] : base.vars.value(name);
	for (int i = 0; i < 16; i++) {
		auto m = alias.match(raw.trimmed());
		if (!m.hasMatch())
			break;
		QString n = m.captured(1);
		if (n == "obsFontScale")
			return QString::number(config_get_int(App()->GetUserConfig(), "Appearance", "FontScale"));
		if (n == "obsPadding")
			return "4";
		raw = over.contains(n) ? over[n] : base.vars.value(n);
	}
	return raw;
}

/* the complete .ovt text for a state */
QString GenerateOvt(const EditorState &s, const ThemeVars &base, const QString &id, const QString &name)
{
	QString out;
	out += QString("/* %1: made with the myobs Theme Editor (Tools > Theme Editor...).\n * Variant of %2. */\n\n")
		       .arg(CleanMeta(name), CleanMeta(s.baseId, 128));
	out += BuildMeta(name, id, s.baseId, s.author, base.dark) + "\n\n@OBSThemeVars {\n";
	static const QRegularExpression unsafe(R"([;{}])");
	for (auto it = s.overrides.begin(); it != s.overrides.end(); ++it) {
		if (it.key().startsWith("myobs_") || it.value().trimmed().isEmpty())
			continue;
		QString v = it.value();
		v.remove(unsafe);
		out += QString("    --%1: %2;\n").arg(it.key(), v.trimmed());
	}
	/* Qt palette entries only take real colors: pin palette vars that now point at an rgba string */
	for (const QString &n : base.order) {
		if (!n.startsWith("palette_") || s.overrides.contains(n))
			continue;
		QString r = ResolveIn(s.overrides, base, n).trimmed();
		if (r.startsWith('\'') || r.startsWith('"')) {
			QColor c = ParseColorRaw(r);
			if (c.isValid())
				out += QString("    --%1: %2;\n").arg(n, c.name(QColor::HexRgb).toUpper());
		}
	}
	out += "}\n\n/* ---- generated by the myobs Theme Editor ---- */\n";

	auto color = [&s](const char *n) { return ParseColorRaw(s.overrides.value(n)); };
	if (QColor c = color("myobs_dock_title_bg"); c.isValid())
		out += QString("QDockWidget::title {\n    background-color: %1;\n}\n").arg(ColorQss(c));
	if (QColor c = color("myobs_dock_title_text"); c.isValid())
		out += QString("QDockWidget {\n    color: %1;\n}\n").arg(ColorQss(c));
	if (QColor c = color("myobs_dock_bg"); c.isValid())
		out += QString("OBSDock > QWidget {\n    background-color: %1;\n}\n").arg(ColorQss(c));

	static const char *meterVars[6][2] = {{"myobs_meter_fg_nominal", "foregroundNominalColor"},
					      {"myobs_meter_fg_warning", "foregroundWarningColor"},
					      {"myobs_meter_fg_error", "foregroundErrorColor"},
					      {"myobs_meter_bg_nominal", "backgroundNominalColor"},
					      {"myobs_meter_bg_warning", "backgroundWarningColor"},
					      {"myobs_meter_bg_error", "backgroundErrorColor"}};
	QString meter;
	for (auto &mv : meterVars)
		if (QColor c = color(mv[0]); c.isValid())
			meter += QString("    qproperty-%1: %2;\n").arg(mv[1], c.name(QColor::HexRgb).toUpper());
	if (!meter.isEmpty())
		out += "VolumeMeter {\n" + meter + "}\n";

	if (!s.fontFamily.isEmpty())
		out += QString("QWidget {\n    font-family: \"%1\";\n}\n").arg(CleanMeta(s.fontFamily, 80));

	const Gradient &gb = s.grad[0];
	if (gb.on)
		out += QString("QPushButton {\n    background-color: %1;\n}\nQPushButton:hover {\n    background-color: %2;\n}\n"
			       "QPushButton:pressed {\n    background-color: %3;\n}\n")
			       .arg(Gradient2Qss(gb), Gradient2Qss(gb, 125), Gradient2Qss(gb, 80));
	if (s.grad[1].on)
		out += QString("QDockWidget::title {\n    background-color: %1;\n}\n").arg(Gradient2Qss(s.grad[1]));
	if (s.grad[2].on)
		out += QString("QMenuBar,\nOBSBasicStatusBar {\n    background-color: %1;\n}\n").arg(Gradient2Qss(s.grad[2]));

	if (!s.extraQss.trimmed().isEmpty())
		out += "\n/* ---- extra QSS ---- */\n" + s.extraQss.trimmed() + "\n";
	out += "\n";
	EditorState stored = s;
	stored.name = name;
	return out + StateComment(stored.ToJson());
}

/* ---------------------------------------------------------------- package validation */

bool CheckUrls(const QString &qss, QString *error)
{
	if (qss.contains("@import", Qt::CaseInsensitive)) {
		*error = "the theme uses @import";
		return false;
	}
	static const QRegularExpression re(R"(url\s*\(([^)]*)\))", QRegularExpression::CaseInsensitiveOption);
	auto it = re.globalMatch(qss);
	while (it.hasNext()) {
		QString u = it.next().captured(1).trimmed();
		if (u.size() >= 2 && (u.startsWith('\'') || u.startsWith('"')))
			u = u.mid(1, u.size() - 2).trimmed();
		bool ok = false;
		if (u.startsWith("theme:")) {
			QString r = u.mid(6);
			ok = !r.isEmpty() && !r.contains("..") && !r.contains(':') && !r.startsWith('/') &&
			     !r.contains('\\');
		} else if (u.startsWith(":/")) {
			ok = !u.contains("..");
		}
		if (!ok) {
			*error = "unsafe image reference: url(" + u.left(80) + ")";
			return false;
		}
	}
	return true;
}

bool SafeAssetPath(const QString &rel)
{
	static const QRegularExpression ok(R"(^[A-Za-z0-9_\- ][A-Za-z0-9_\-. /]*$)");
	static const QStringList exts = {"png", "jpg", "jpeg", "gif", "svg", "webp", "bmp"};
	if (rel.size() > 200 || !ok.match(rel).hasMatch() || rel.contains("..") || rel.contains("//") ||
	    !rel.contains('/') || rel.endsWith('/'))
		return false;
	for (const QString &part : rel.split('/'))
		if (part.trimmed().isEmpty() || part.startsWith('.'))
			return false;
	return exts.contains(QFileInfo(rel).suffix().toLower());
}

bool SafeAssetData(const QString &rel, const QByteArray &data)
{
	if (data.isEmpty() || data.size() > kMaxAsset)
		return false;
	if (QFileInfo(rel).suffix().toLower() == "svg") {
		QByteArray low = data.toLower();
		return low.contains("<svg") && !low.contains("<script") && !low.contains("<!entity") &&
		       !low.contains("javascript:") && !low.contains("<foreignobject") && !low.contains("xlink:href=\"http") &&
		       !low.contains("href=\"file:");
	}
	QImage img;
	return img.loadFromData(data);
}

/* referenced files of a theme that live in the user themes folder */
QMap<QString, QByteArray> CollectAssets(const QString &text)
{
	QMap<QString, QByteArray> out;
	const QString dir = UserThemesDir();
	static const QRegularExpression re(R"(url\s*\(\s*['"]?theme:([^'")]+)['"]?\s*\))");
	auto it = re.globalMatch(text);
	qint64 total = 0;
	while (it.hasNext()) {
		QString rel = it.next().captured(1).trimmed();
		if (!SafeAssetPath(rel) || out.contains(rel))
			continue;
		QFile f(dir + "/" + rel);
		if (!f.open(QIODevice::ReadOnly) || f.size() > kMaxAsset || total + f.size() > kMaxAssets)
			continue;
		QByteArray data = f.readAll();
		total += data.size();
		out[rel] = data;
	}
	return out;
}

QByteArray PngBytes(const QImage &img)
{
	QByteArray bytes;
	QBuffer buf(&bytes);
	buf.open(QIODevice::WriteOnly);
	img.save(&buf, "PNG");
	return bytes;
}

QImage MainShot(OBSBasic *main)
{
	QImage img = main->grab().toImage();
	return img.width() > 640 ? img.scaledToWidth(640, Qt::SmoothTransformation) : img;
}

QByteArray BuildPackage(const QString &text, const QByteArray &previewPng)
{
	QMap<QString, QString> meta = ParseMeta(text);
	QJsonObject state = ReadState(text);
	QJsonObject assets;
	QMap<QString, QByteArray> files = CollectAssets(text);
	for (auto it = files.begin(); it != files.end(); ++it)
		assets[it.key()] = QString::fromLatin1(it.value().toBase64());
	OBSTheme *base = App()->GetTheme(meta.value("extends"));
	QJsonObject o{{"format", "myobstheme"},
		      {"formatVersion", 1},
		      {"name", meta.value("name")},
		      {"author", meta.value("author")},
		      {"version", state["version"].toString("1.0")},
		      {"id", meta.value("id")},
		      {"extends", meta.value("extends")},
		      {"extendsName", base ? base->name : QString()},
		      {"created", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
		      {"theme", text},
		      {"assets", assets},
		      {"preview", QString::fromLatin1(previewPng.toBase64())}};
	return QJsonDocument(o).toJson(QJsonDocument::Indented);
}

struct UserTheme {
	QString id, name, author, path;
};

QList<UserTheme> ListUserThemes()
{
	QList<UserTheme> out;
	QDir dir(UserThemesDir());
	for (const QFileInfo &fi : dir.entryInfoList({"*.ovt"}, QDir::Files, QDir::Name)) {
		QMap<QString, QString> m = ParseMeta(ReadText(fi.absoluteFilePath(), kMaxThemeText));
		QString id = m.value("id");
		if (!id.startsWith(kUserPrefix) || id == kPreviewId)
			continue;
		out.append({id, m.value("name", id), m.value("author"), fi.absoluteFilePath()});
	}
	return out;
}

/* installs theme text (+ assets, preview) as a user theme, registers and selects it */
QString InstallTheme(const QString &textIn, const QMap<QString, QByteArray> &assets, const QByteArray &preview,
		     const QString &nameIn, bool replaceSameName, QString *error)
{
	QMap<QString, QString> meta = ParseMeta(textIn);
	QString name = CleanMeta(nameIn.isEmpty() ? meta.value("name") : nameIn);
	if (name.isEmpty())
		name = "Imported theme";
	QString extends = meta.value("extends");
	if (!App()->GetTheme(extends) || extends.startsWith(kUserPrefix)) {
		blog(LOG_WARNING, "[myobs] theme editor: base theme '%s' not installed, using %s",
		     extends.toUtf8().constData(), kFallbackBase.toUtf8().constData());
		extends = App()->GetTheme(kFallbackBase) ? kFallbackBase : QString(DEFAULT_THEME);
	}
	OBSTheme *base = App()->GetTheme(extends);
	if (!base) {
		*error = "no base theme available";
		return {};
	}
	bool dark = meta.contains("dark") ? meta.value("dark") == "true" : base->isDark;
	QString slug = replaceSameName ? Slug(name) : UniqueSlug(Slug(name));
	QString id = kUserPrefix + slug;
	QString path = UserThemePath(slug);

	QString text = ReplaceMeta(textIn, BuildMeta(name, id, extends, meta.value("author"), dark));
	QJsonObject state = ReadState(text);
	if (!state.isEmpty()) {
		state["name"] = name;
		if (!App()->GetTheme(state["base"].toString()))
			state["base"] = extends;
		text = WithState(text, state);
	}
	const QString dir = UserThemesDir();
	for (auto it = assets.begin(); it != assets.end(); ++it) {
		QString dest = QFileInfo(dir + "/" + it.key()).absoluteFilePath();
		if (!dest.startsWith(dir + "/") || !WriteBytes(dest, it.value())) {
			*error = "could not write " + it.key();
			return {};
		}
	}
	if (!WriteBytes(path, text.toUtf8())) {
		*error = "could not write " + path;
		return {};
	}
	if (!preview.isEmpty())
		WriteBytes(SidecarPng(path), preview);
	if (!RegisterTheme(id, name, meta.value("author"), extends, path, true)) {
		*error = "could not register the theme";
		return {};
	}
	App()->SetTheme(id);
	SaveThemeChoice(id);
	blog(LOG_INFO, "[myobs] theme editor: installed '%s' (%s) -> %s", name.toUtf8().constData(),
	     id.toUtf8().constData(), path.toUtf8().constData());
	return id;
}

bool DeleteUserTheme(const QString &id, QString *error)
{
	OBSTheme *t = App()->GetTheme(id);
	if (!id.startsWith(kUserPrefix) || !t) {
		*error = "not a user theme";
		return false;
	}
	const QString path = PathStr(t->location), extends = t->extends;
	QString cur = CurrentThemeId();
	if (!QFile::remove(path)) {
		*error = "could not delete " + path;
		return false;
	}
	QFile::remove(SidecarPng(path));
	auto &themes = MyobsThemeBridge::Themes();
	QStringList dead{id};
	for (const OBSTheme &o : themes)
		if (o.dependencies.contains(id))
			dead << o.id;
	for (const QString &d : dead)
		themes.remove(d);
	if (dead.contains(cur)) {
		cur = App()->GetTheme(extends) ? extends : QString(DEFAULT_THEME);
		SaveThemeChoice(cur);
	}
	MyobsThemeBridge::Repoint(cur);
	App()->SetTheme(cur);
	blog(LOG_INFO, "[myobs] theme editor: deleted %s", id.toUtf8().constData());
	return true;
}

bool RenameUserTheme(const QString &id, const QString &newName, QString *error)
{
	OBSTheme *t = App()->GetTheme(id);
	QString name = CleanMeta(newName);
	if (!t || !id.startsWith(kUserPrefix) || name.isEmpty()) {
		*error = "invalid theme or name";
		return false;
	}
	QString path = PathStr(t->location);
	QString text = ReadText(path, kMaxThemeText);
	QMap<QString, QString> meta = ParseMeta(text);
	text = ReplaceMeta(text, BuildMeta(name, id, meta.value("extends"), meta.value("author"),
					   meta.value("dark") != "false"));
	QJsonObject state = ReadState(text);
	if (!state.isEmpty()) {
		state["name"] = name;
		text = WithState(text, state);
	}
	if (!WriteBytes(path, text.toUtf8())) {
		*error = "could not write " + path;
		return false;
	}
	t->name = name;
	return true;
}

QString DuplicateUserTheme(const QString &id, QString *error)
{
	OBSTheme *t = App()->GetTheme(id);
	if (!t) {
		*error = "theme not found";
		return {};
	}
	QString path = PathStr(t->location);
	QString text = ReadText(path, kMaxThemeText);
	QFile png(SidecarPng(path));
	QByteArray preview = png.open(QIODevice::ReadOnly) ? png.readAll() : QByteArray();
	return InstallTheme(text, {}, preview, t->name + " copy", false, error);
}

/* ---------------------------------------------------------------- the dialog */

struct VarRow {
	QString name;
	QWidget *w = nullptr;
	QLabel *label = nullptr;
	QToolButton *swatch = nullptr;
	QLineEdit *edit = nullptr;
	QDoubleSpinBox *spin = nullptr;
	QToolButton *reset = nullptr;
	QString suffix;
	bool synthetic = false;
};

class ThemeEditor : public QDialog {
public:
	ThemeEditor(OBSBasic *main, QWidget *parent);
	~ThemeEditor() override;

	/* used by the test hook */
	void LoadFrom(const QString &id);
	void SetAccent(const QColor &c);
	void SetRadius(int r);
	void SetDarkness(int d);
	void SetGradient(int i, bool on, const QColor &a, const QColor &b, int angle);
	void SetExtraQss(const QString &qss);
	void SetMeta(const QString &name, const QString &author);
	void PreviewNow();
	QString Save(bool quiet);
	bool ExportTo(const QString &path);
	void ShowTab(const QString &title);
	void RefreshUserList();
	QString editingId() const { return editingUserId; }

protected:
	void dragEnterEvent(QDragEnterEvent *e) override;
	void dropEvent(QDropEvent *e) override;

private:
	OBSBasic *main;
	EditorState state, loadedState;
	ThemeVars base;
	QString originalId; /* theme active when the editor opened (or last saved) */
	QString editingUserId;
	bool previewActive = false;
	bool loading = false;

	QComboBox *startFrom = nullptr;
	QLineEdit *nameEdit = nullptr, *authorEdit = nullptr, *versionEdit = nullptr, *filterEdit = nullptr;
	QTabWidget *tabs = nullptr;
	QMap<QString, QScrollArea *> groupPages;
	QList<VarRow> rows;
	QCheckBox *livePreview = nullptr;
	QLabel *status = nullptr;
	QTimer previewTimer;

	QToolButton *accentBtn = nullptr;
	QSlider *darkSlider = nullptr, *radiusSlider = nullptr;
	QLabel *darkLabel = nullptr, *radiusLabel = nullptr;
	QComboBox *densityBox = nullptr;
	QSpinBox *fontScaleSpin = nullptr;
	QCheckBox *fontCheck = nullptr;
	QFontComboBox *fontBox = nullptr;
	struct GradUi {
		QCheckBox *on;
		QToolButton *a, *b;
		QSpinBox *angle;
	} gradUi[3] = {};
	QPlainTextEdit *extraEdit = nullptr;
	QListWidget *userList = nullptr;

	QString Effective(const QString &n) const
	{
		return state.overrides.contains(n) ? state.overrides[n] : base.vars.value(n);
	}
	QString Resolve(const QString &n) const { return ResolveIn(state.overrides, base, n); }
	QWidget *BuildQuickTab();
	QWidget *BuildAdvancedTab();
	QWidget *BuildUserTab();
	void BuildRows();
	void UpdateRows();
	void UpdateQuick();
	void UpdateRow(VarRow &r);
	void SetOverride(const QString &n, const QString &raw);
	void Changed();
	void ApplyQuickDarkness();
	void ApplyQuickRadius();
	void ApplyQuickDensity();
	void FillStartFrom();
	void SetStatus(const QString &s, bool warn = false);
	QString SelectedUserId() const;
	void ImportFile(const QString &path, bool quiet);
	void RestoreOriginal();
};

ThemeEditor::ThemeEditor(OBSBasic *main_, QWidget *parent) : QDialog(parent), main(main_)
{
	setObjectName("myobsThemeEditor");
	setWindowTitle("Theme Editor");
	setAttribute(Qt::WA_DeleteOnClose);
	setWindowFlag(Qt::WindowMaximizeButtonHint);
	setAcceptDrops(true);
	resize(1000, 760);
	originalId = CurrentThemeId();

	previewTimer.setSingleShot(true);
	previewTimer.setInterval(350);
	connect(&previewTimer, &QTimer::timeout, this, [this]() { PreviewNow(); });

	auto *root = new QVBoxLayout(this);

	auto *top = new QHBoxLayout;
	top->addWidget(new QLabel("Start from:"));
	startFrom = new QComboBox;
	startFrom->setMinimumWidth(240);
	top->addWidget(startFrom, 1);
	auto *loadBtn = new QPushButton("Load");
	loadBtn->setToolTip("Start editing the selected theme (unsaved changes are dropped)");
	top->addWidget(loadBtn);
	top->addSpacing(12);
	top->addWidget(new QLabel("Name:"));
	nameEdit = new QLineEdit;
	nameEdit->setMaxLength(64);
	top->addWidget(nameEdit, 1);
	top->addWidget(new QLabel("Author:"));
	authorEdit = new QLineEdit;
	authorEdit->setMaxLength(64);
	top->addWidget(authorEdit);
	top->addWidget(new QLabel("Version:"));
	versionEdit = new QLineEdit;
	versionEdit->setMaxLength(16);
	versionEdit->setMaximumWidth(60);
	top->addWidget(versionEdit);
	root->addLayout(top);

	filterEdit = new QLineEdit;
	filterEdit->setPlaceholderText("Filter variables (e.g. primary, radius, scrollbar)...");
	filterEdit->setClearButtonEnabled(true);
	root->addWidget(filterEdit);

	tabs = new QTabWidget;
	tabs->addTab(BuildQuickTab(), "Quick");
	for (const QString &g : kGroups) {
		auto *sa = new QScrollArea;
		sa->setWidgetResizable(true);
		sa->setFrameShape(QFrame::NoFrame);
		groupPages[g] = sa;
		tabs->addTab(sa, g);
	}
	tabs->addTab(BuildAdvancedTab(), "Advanced");
	tabs->addTab(BuildUserTab(), "My themes");
	root->addWidget(tabs, 1);

	auto *bottom = new QHBoxLayout;
	livePreview = new QCheckBox("Live preview");
	livePreview->setChecked(true);
	bottom->addWidget(livePreview);
	auto *revert = new QPushButton("Revert");
	revert->setToolTip("Undo every change since the theme was loaded and restore the app theme");
	auto *reset = new QPushButton("Reset to base");
	reset->setToolTip("Drop all overrides: back to the plain base theme");
	bottom->addWidget(revert);
	bottom->addWidget(reset);
	status = new QLabel;
	status->setWordWrap(true);
	bottom->addWidget(status, 1);
	auto *importBtn = new QPushButton("Import...");
	auto *exportBtn = new QPushButton("Export...");
	auto *saveBtn = new QPushButton("Save theme");
	saveBtn->setDefault(true);
	auto *closeBtn = new QPushButton("Close");
	bottom->addWidget(importBtn);
	bottom->addWidget(exportBtn);
	bottom->addWidget(saveBtn);
	bottom->addWidget(closeBtn);
	root->addLayout(bottom);

	FillStartFrom();

	connect(loadBtn, &QPushButton::clicked, this, [this]() { LoadFrom(startFrom->currentData().toString()); });
	connect(filterEdit, &QLineEdit::textChanged, this, [this](const QString &t) {
		for (VarRow &r : rows)
			r.w->setVisible(t.isEmpty() || r.name.contains(t, Qt::CaseInsensitive) ||
					r.label->text().contains(t, Qt::CaseInsensitive));
	});
	connect(livePreview, &QCheckBox::toggled, this, [this](bool on) {
		if (on)
			PreviewNow();
		else
			RestoreOriginal();
	});
	connect(revert, &QPushButton::clicked, this, [this]() {
		state = loadedState;
		UpdateQuick();
		UpdateRows();
		RestoreOriginal();
		SetStatus("Reverted to the loaded theme");
	});
	connect(reset, &QPushButton::clicked, this, [this]() {
		EditorState fresh;
		fresh.name = state.name;
		fresh.author = state.author;
		fresh.version = state.version;
		fresh.baseId = state.baseId;
		state = fresh;
		UpdateQuick();
		UpdateRows();
		Changed();
		SetStatus("Reset to the base theme");
	});
	connect(nameEdit, &QLineEdit::textEdited, this, [this](const QString &t) { state.name = t; });
	connect(authorEdit, &QLineEdit::textEdited, this, [this](const QString &t) { state.author = t; });
	connect(versionEdit, &QLineEdit::textEdited, this, [this](const QString &t) { state.version = t; });
	connect(importBtn, &QPushButton::clicked, this, [this]() {
		QString f = QFileDialog::getOpenFileName(this, "Import theme", QString(),
							 "myobs theme (*.myobstheme);;All files (*)");
		if (!f.isEmpty())
			ImportFile(f, false);
	});
	connect(exportBtn, &QPushButton::clicked, this, [this]() {
		QString f = QFileDialog::getSaveFileName(this, "Export theme",
							 QDir::homePath() + "/" + Slug(nameEdit->text()) + ".myobstheme",
							 "myobs theme (*.myobstheme)");
		if (!f.isEmpty())
			ExportTo(f);
	});
	connect(saveBtn, &QPushButton::clicked, this, [this]() { Save(false); });
	connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);

	/* start from the current theme */
	LoadFrom(originalId == kPreviewId ? QString(DEFAULT_THEME) : originalId);
}

ThemeEditor::~ThemeEditor()
{
	if (previewActive && CurrentThemeId() == kPreviewId)
		App()->SetTheme(originalId);
}

void ThemeEditor::SetStatus(const QString &s, bool warn)
{
	status->setText(s);
	status->setStyleSheet(warn ? "color: #F2555A;" : "");
	blog(warn ? LOG_WARNING : LOG_INFO, "[myobs] theme editor: %s", s.toUtf8().constData());
}

void ThemeEditor::FillStartFrom()
{
	QSignalBlocker b(startFrom);
	startFrom->clear();
	QList<OBSTheme> list = App()->GetThemes();
	std::sort(list.begin(), list.end(), [](const OBSTheme &a, const OBSTheme &b) {
		return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
	});
	for (const OBSTheme &t : list) {
		if (!t.isVisible || t.isHighContrast || t.id == kPreviewId)
			continue;
		QString label = t.name;
		if (t.id.startsWith(kUserPrefix))
			label += "  (user theme)";
		else if (!t.isBaseTheme && !t.parent.isEmpty())
			if (OBSTheme *p = App()->GetTheme(t.parent))
				label += "  (" + p->name + ")";
		startFrom->addItem(label, t.id);
	}
}

void ThemeEditor::LoadFrom(const QString &idIn)
{
	QString id = App()->GetTheme(idIn) ? idIn : QString(DEFAULT_THEME);
	OBSTheme *t = App()->GetTheme(id);
	if (!t)
		return;
	EditorState s;
	editingUserId.clear();
	QString text = ReadText(PathStr(t->location), kMaxThemeText);
	QJsonObject st = ReadState(text);
	if (id.startsWith(kUserPrefix) && !st.isEmpty()) {
		s = EditorState::FromJson(st);
		s.name = t->name;
		if (!App()->GetTheme(s.baseId) || s.baseId.startsWith(kUserPrefix))
			s.baseId = t->extends;
		editingUserId = id;
	} else {
		s.baseId = id;
		s.name = id.startsWith(kUserPrefix) ? t->name : "My " + t->name;
		s.author = QString::fromUtf8(qgetenv("USERNAME"));
	}
	state = s;
	loadedState = s;
	base = LoadChain(state.baseId);
	int idx = startFrom->findData(id);
	if (idx >= 0) {
		QSignalBlocker b(startFrom);
		startFrom->setCurrentIndex(idx);
	}
	loading = true;
	nameEdit->setText(state.name);
	authorEdit->setText(state.author);
	versionEdit->setText(state.version);
	loading = false;
	BuildRows();
	UpdateQuick();
	SetStatus(QString("Editing %1 (%2 variables, base %3)")
			  .arg(state.name)
			  .arg(base.vars.size())
			  .arg(App()->GetTheme(state.baseId) ? App()->GetTheme(state.baseId)->name : state.baseId));
}

QWidget *ThemeEditor::BuildQuickTab()
{
	auto *page = new QWidget;
	auto *h = new QHBoxLayout(page);
	auto *form = new QFormLayout;
	form->setLabelAlignment(Qt::AlignRight);

	auto *accentRow = new QHBoxLayout;
	accentBtn = new QToolButton;
	accentBtn->setIconSize(QSize(30, 18));
	accentBtn->setToolTip("Pick the accent color; hover/pressed/soft shades are derived from it");
	auto *accentReset = new QToolButton;
	accentReset->setText("Theme");
	accentReset->setToolTip("Use the theme's accent");
	accentRow->addWidget(accentBtn);
	accentRow->addWidget(accentReset);
	accentRow->addStretch();
	form->addRow("Accent color", accentRow);

	auto slider = [](int lo, int hi) {
		auto *s = new QSlider(Qt::Horizontal);
		s->setRange(lo, hi);
		s->setMinimumWidth(220);
		return s;
	};
	auto *darkRow = new QHBoxLayout;
	darkSlider = slider(-50, 50);
	darkSlider->setToolTip("Left: lighter surfaces, right: darker surfaces");
	darkLabel = new QLabel;
	darkLabel->setMinimumWidth(70);
	darkRow->addWidget(darkSlider);
	darkRow->addWidget(darkLabel);
	form->addRow("Base darkness", darkRow);

	auto *radRow = new QHBoxLayout;
	radiusSlider = slider(-1, 20);
	radiusSlider->setToolTip("Corner roundness of buttons, inputs, docks and menus (far left: theme)");
	radiusLabel = new QLabel;
	radiusLabel->setMinimumWidth(70);
	radRow->addWidget(radiusSlider);
	radRow->addWidget(radiusLabel);
	form->addRow("Corner roundness", radRow);

	densityBox = new QComboBox;
	densityBox->addItems({"Theme / app setting", "Compact", "Normal", "Comfy"});
	form->addRow("Density", densityBox);

	fontScaleSpin = new QSpinBox;
	fontScaleSpin->setRange(0, 24);
	fontScaleSpin->setSpecialValueText("App setting");
	fontScaleSpin->setSuffix(" pt");
	form->addRow("Font size", fontScaleSpin);

	auto *fontRow = new QHBoxLayout;
	fontCheck = new QCheckBox("Custom font");
	fontBox = new QFontComboBox;
	fontRow->addWidget(fontCheck);
	fontRow->addWidget(fontBox, 1);
	form->addRow("Font family", fontRow);

	auto *hint = new QLabel("Quick controls write the matching variables (see the other tabs). Drop a "
				"*.myobstheme file anywhere on this window to install it.");
	hint->setWordWrap(true);
	hint->setProperty("class", "text-muted");
	form->addRow(hint);

	auto *left = new QWidget;
	left->setLayout(form);
	h->addWidget(left, 3);

	/* a small set of live widgets to judge the look without leaving the editor */
	auto *sample = new QGroupBox("Sample");
	auto *sv = new QVBoxLayout(sample);
	auto *b1 = new QPushButton("Button");
	auto *b2 = new QPushButton("Default button");
	b2->setDefault(true);
	auto *b3 = new QPushButton("Checked");
	b3->setCheckable(true);
	b3->setChecked(true);
	auto *bl = new QHBoxLayout;
	bl->addWidget(b1);
	bl->addWidget(b2);
	bl->addWidget(b3);
	sv->addLayout(bl);
	auto *le = new QLineEdit("Text input");
	sv->addWidget(le);
	auto *cb = new QComboBox;
	cb->addItems({"Combo box", "Second"});
	sv->addWidget(cb);
	auto *chk = new QCheckBox("Checkbox");
	chk->setChecked(true);
	sv->addWidget(chk);
	auto *sl = new QSlider(Qt::Horizontal);
	sl->setValue(60);
	sv->addWidget(sl);
	auto *lw = new QListWidget;
	lw->addItems({"Scene 1", "Scene 2 (selected)", "Scene 3"});
	lw->setCurrentRow(1);
	lw->setMaximumHeight(90);
	sv->addWidget(lw);
	sv->addStretch();
	h->addWidget(sample, 2);

	connect(accentBtn, &QToolButton::clicked, this, [this]() {
		QColor cur = ParseColorRaw(Resolve("primary"));
		QColor c = QColorDialog::getColor(cur.isValid() ? cur : QColor("#7C4DFF"), this, "Accent color");
		if (c.isValid())
			SetAccent(c);
	});
	connect(accentReset, &QToolButton::clicked, this, [this]() {
		state.accent.clear();
		for (const char *n : {"primary", "primary_light", "primary_lighter", "primary_dark", "primary_darker",
				      "primary_soft", "primary_soft_hover", "blue1", "blue2", "blue3", "blue4", "blue5",
				      "blue6"})
			state.overrides.remove(n);
		UpdateQuick();
		UpdateRows();
		Changed();
	});
	connect(darkSlider, &QSlider::valueChanged, this, [this](int v) {
		if (loading)
			return;
		SetDarkness(v);
	});
	connect(radiusSlider, &QSlider::valueChanged, this, [this](int v) {
		if (loading)
			return;
		SetRadius(v);
	});
	connect(densityBox, &QComboBox::currentIndexChanged, this, [this](int i) {
		if (loading)
			return;
		state.density = i;
		ApplyQuickDensity();
		UpdateRows();
		Changed();
	});
	connect(fontScaleSpin, &QSpinBox::valueChanged, this, [this](int v) {
		if (loading)
			return;
		state.fontScale = v;
		if (v <= 0)
			state.overrides.remove("font_base_value");
		else
			state.overrides["font_base_value"] = QString::number(v);
		UpdateRows();
		Changed();
	});
	auto fontChanged = [this]() {
		if (loading)
			return;
		state.fontFamily = fontCheck->isChecked() ? fontBox->currentFont().family() : QString();
		fontBox->setEnabled(fontCheck->isChecked());
		Changed();
	};
	connect(fontCheck, &QCheckBox::toggled, this, fontChanged);
	connect(fontBox, &QFontComboBox::currentFontChanged, this, fontChanged);
	return page;
}

QWidget *ThemeEditor::BuildAdvancedTab()
{
	auto *page = new QWidget;
	auto *v = new QVBoxLayout(page);
	auto *grads = new QGroupBox("Gradient backgrounds (2 stops + angle)");
	auto *g = new QGridLayout(grads);
	g->addWidget(new QLabel("From"), 0, 1);
	g->addWidget(new QLabel("To"), 0, 2);
	g->addWidget(new QLabel("Angle"), 0, 3);
	for (int i = 0; i < 3; i++) {
		GradUi &u = gradUi[i];
		u.on = new QCheckBox(kGradientNames[i]);
		u.a = new QToolButton;
		u.b = new QToolButton;
		u.a->setIconSize(QSize(30, 18));
		u.b->setIconSize(QSize(30, 18));
		u.angle = new QSpinBox;
		u.angle->setRange(0, 359);
		u.angle->setSuffix(QString::fromUtf8("\xC2\xB0"));
		u.angle->setWrapping(true);
		u.angle->setToolTip("0 = left to right, 90 = top to bottom");
		g->addWidget(u.on, i + 1, 0);
		g->addWidget(u.a, i + 1, 1);
		g->addWidget(u.b, i + 1, 2);
		g->addWidget(u.angle, i + 1, 3);
		connect(u.on, &QCheckBox::toggled, this, [this, i](bool on) {
			if (loading)
				return;
			state.grad[i].on = on;
			Changed();
		});
		auto pick = [this, i](bool second) {
			QColor &c = second ? state.grad[i].b : state.grad[i].a;
			QColor n = QColorDialog::getColor(c, this, "Gradient color", QColorDialog::ShowAlphaChannel);
			if (!n.isValid())
				return;
			c = n;
			state.grad[i].on = true;
			UpdateQuick();
			Changed();
		};
		connect(u.a, &QToolButton::clicked, this, [pick]() { pick(false); });
		connect(u.b, &QToolButton::clicked, this, [pick]() { pick(true); });
		connect(u.angle, &QSpinBox::valueChanged, this, [this, i](int a) {
			if (loading)
				return;
			state.grad[i].angle = a;
			Changed();
		});
	}
	g->setColumnStretch(4, 1);
	v->addWidget(grads);

	auto *extra = new QGroupBox("Extra QSS (appended to the theme, may use var(--name) variables)");
	auto *ev = new QVBoxLayout(extra);
	extraEdit = new QPlainTextEdit;
	extraEdit->setPlaceholderText("QStatusBar {\n    border-top: 2px solid var(--primary);\n}");
	QFont mono("Consolas");
	mono.setStyleHint(QFont::Monospace);
	extraEdit->setFont(mono);
	ev->addWidget(extraEdit);
	v->addWidget(extra, 1);
	connect(extraEdit, &QPlainTextEdit::textChanged, this, [this]() {
		if (loading)
			return;
		state.extraQss = extraEdit->toPlainText();
		Changed();
	});
	return page;
}

QWidget *ThemeEditor::BuildUserTab()
{
	auto *page = new QWidget;
	auto *h = new QHBoxLayout(page);
	userList = new QListWidget;
	userList->setIconSize(QSize(160, 90));
	userList->setSpacing(2);
	h->addWidget(userList, 1);
	auto *col = new QVBoxLayout;
	auto add = [col](const QString &t) {
		auto *b = new QPushButton(t);
		col->addWidget(b);
		return b;
	};
	QPushButton *apply = add("Apply"), *edit = add("Edit"), *rename = add("Rename..."),
		    *dup = add("Duplicate"), *del = add("Delete..."), *exp = add("Export..."),
		    *imp = add("Import..."), *folder = add("Open folder");
	col->addStretch();
	h->addLayout(col);

	connect(apply, &QPushButton::clicked, this, [this]() {
		QString id = SelectedUserId();
		if (id.isEmpty())
			return;
		App()->SetTheme(id);
		SaveThemeChoice(id);
		originalId = id;
		previewActive = false;
		SetStatus("Applied " + App()->GetTheme(id)->name);
	});
	connect(edit, &QPushButton::clicked, this, [this]() {
		QString id = SelectedUserId();
		if (!id.isEmpty()) {
			LoadFrom(id);
			tabs->setCurrentIndex(0);
		}
	});
	connect(userList, &QListWidget::itemDoubleClicked, edit, &QPushButton::click);
	connect(rename, &QPushButton::clicked, this, [this]() {
		QString id = SelectedUserId();
		OBSTheme *t = App()->GetTheme(id);
		if (!t)
			return;
		bool ok = false;
		QString n = QInputDialog::getText(this, "Rename theme", "New name:", QLineEdit::Normal, t->name, &ok);
		QString err;
		if (ok && !n.trimmed().isEmpty()) {
			if (RenameUserTheme(id, n, &err)) {
				if (editingUserId == id) {
					state.name = CleanMeta(n);
					nameEdit->setText(state.name);
				}
				RefreshUserList();
				FillStartFrom();
			} else {
				SetStatus("Rename failed: " + err, true);
			}
		}
	});
	connect(dup, &QPushButton::clicked, this, [this]() {
		QString id = SelectedUserId(), err;
		if (id.isEmpty())
			return;
		QString cur = CurrentThemeId();
		QString nid = DuplicateUserTheme(id, &err);
		if (nid.isEmpty()) {
			SetStatus("Duplicate failed: " + err, true);
			return;
		}
		originalId = nid;
		previewActive = false;
		RefreshUserList();
		FillStartFrom();
		SetStatus("Duplicated as " + App()->GetTheme(nid)->name);
		(void)cur;
	});
	connect(del, &QPushButton::clicked, this, [this]() {
		QString id = SelectedUserId(), err;
		OBSTheme *t = App()->GetTheme(id);
		if (!t)
			return;
		if (QMessageBox::question(this, "Delete theme",
					  QString("Delete the user theme \"%1\"? This removes its file.").arg(t->name)) !=
		    QMessageBox::Yes)
			return;
		if (!DeleteUserTheme(id, &err)) {
			SetStatus("Delete failed: " + err, true);
			return;
		}
		if (editingUserId == id)
			editingUserId.clear();
		originalId = CurrentThemeId();
		previewActive = false;
		RefreshUserList();
		FillStartFrom();
		SetStatus("Deleted");
	});
	connect(exp, &QPushButton::clicked, this, [this]() {
		QString id = SelectedUserId();
		OBSTheme *t = App()->GetTheme(id);
		if (!t)
			return;
		QString f = QFileDialog::getSaveFileName(this, "Export theme",
							 QDir::homePath() + "/" + Slug(t->name) + ".myobstheme",
							 "myobs theme (*.myobstheme)");
		if (f.isEmpty())
			return;
		QString path = PathStr(t->location);
		QFile png(SidecarPng(path));
		QByteArray preview = png.open(QIODevice::ReadOnly) ? png.readAll() : QByteArray();
		bool ok = WriteBytes(f, BuildPackage(ReadText(path, kMaxThemeText), preview));
		SetStatus(ok ? "Exported to " + f : "Export failed: " + f, !ok);
	});
	connect(imp, &QPushButton::clicked, this, [this]() {
		QString f = QFileDialog::getOpenFileName(this, "Import theme", QString(),
							 "myobs theme (*.myobstheme);;All files (*)");
		if (!f.isEmpty())
			ImportFile(f, false);
	});
	connect(folder, &QPushButton::clicked, this,
		[]() { QDesktopServices::openUrl(QUrl::fromLocalFile(UserThemesDir())); });
	RefreshUserList();
	return page;
}

void ThemeEditor::RefreshUserList()
{
	userList->clear();
	QString cur = CurrentThemeId();
	for (const UserTheme &u : ListUserThemes()) {
		QString label = u.name;
		if (!u.author.isEmpty())
			label += "\nby " + u.author;
		if (u.id == cur)
			label += "\n(active)";
		auto *it = new QListWidgetItem(label);
		it->setData(Qt::UserRole, u.id);
		it->setToolTip(u.id + "\n" + u.path);
		QPixmap pm(SidecarPng(u.path));
		if (!pm.isNull())
			it->setIcon(QIcon(pm.scaled(160, 90, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
		else
			it->setIcon(SwatchIcon(QColor(), true));
		userList->addItem(it);
	}
	if (userList->count() == 0)
		userList->addItem("No user themes yet. Edit a theme and press Save theme.");
}

QString ThemeEditor::SelectedUserId() const
{
	QListWidgetItem *it = userList->currentItem();
	return it ? it->data(Qt::UserRole).toString() : QString();
}

void ThemeEditor::BuildRows()
{
	rows.clear();
	QMap<QString, QVBoxLayout *> lays;
	for (const QString &g : kGroups) {
		auto *c = new QWidget;
		auto *v = new QVBoxLayout(c);
		v->setSpacing(2);
		lays[g] = v;
		groupPages[g]->setWidget(c); /* deletes the old rows */
	}
	QStringList names = base.order;
	for (const QString &s : kSynthetic)
		if (!names.contains(s))
			names << s;
	static const QRegularExpression number(R"(^(-?\d+(?:\.\d+)?)\s*(px|pt|em|%)?$)");
	for (const QString &n : names) {
		VarRow r;
		r.name = n;
		r.synthetic = kSynthetic.contains(n);
		r.w = new QWidget;
		auto *h = new QHBoxLayout(r.w);
		h->setContentsMargins(4, 1, 4, 1);
		r.label = new QLabel(r.synthetic ? SyntheticLabel(n) : n);
		r.label->setMinimumWidth(230);
		r.label->setToolTip(r.synthetic ? "Editor rule (empty = theme default)"
						: "--" + n + ": " + base.vars.value(n));
		h->addWidget(r.label);
		const QString baseRaw = base.vars.value(n).trimmed();
		const bool isColor = r.synthetic || ParseColorRaw(ResolveIn({}, base, n)).isValid();
		auto m = number.match(baseRaw);
		if (isColor) {
			r.swatch = new QToolButton;
			r.swatch->setIconSize(QSize(30, 18));
			h->addWidget(r.swatch);
		}
		if (!isColor && m.hasMatch()) {
			r.spin = new QDoubleSpinBox;
			r.suffix = m.captured(2);
			r.spin->setRange(-100, 1000);
			r.spin->setDecimals(m.captured(1).contains('.') ? 2 : 0);
			r.spin->setSuffix(r.suffix.isEmpty() ? QString() : " " + r.suffix);
			r.spin->setMinimumWidth(110);
			h->addWidget(r.spin);
			h->addStretch(1);
		} else {
			r.edit = new QLineEdit;
			if (r.synthetic)
				r.edit->setPlaceholderText("(theme default)");
			h->addWidget(r.edit, 1);
		}
		r.reset = new QToolButton;
		r.reset->setText("Reset");
		r.reset->setToolTip("Back to the base theme value");
		h->addWidget(r.reset);
		lays[GroupOf(n)]->addWidget(r.w);
		rows.append(r);
	}
	for (QVBoxLayout *v : lays)
		v->addStretch(1);
	for (int i = 0; i < tabs->count(); i++) {
		QString g = kGroups.value(i - 1);
		if (i >= 1 && i <= kGroups.size())
			tabs->setTabText(i, QString("%1 (%2)").arg(g).arg(lays[g]->count() - 1));
	}

	for (const VarRow &r : rows) {
		const QString n = r.name;
		if (r.swatch)
			connect(r.swatch, &QToolButton::clicked, this, [this, n]() {
				QColor cur = ParseColorRaw(Resolve(n));
				QColor c = QColorDialog::getColor(cur.isValid() ? cur : QColor(Qt::gray), this, n,
								  QColorDialog::ShowAlphaChannel);
				if (c.isValid())
					SetOverride(n, ColorRaw(c, n));
			});
		if (r.edit)
			connect(r.edit, &QLineEdit::editingFinished, this, [this, n, e = r.edit]() {
				if (loading)
					return;
				QString t = e->text().trimmed();
				if (t == Effective(n))
					return;
				SetOverride(n, t);
			});
		if (r.spin)
			connect(r.spin, &QDoubleSpinBox::valueChanged, this, [this, n, suffix = r.suffix](double v) {
				if (loading)
					return;
				SetOverride(n, QString::number(v, 'f', std::floor(v) == v ? 0 : 2) + suffix);
			});
		connect(r.reset, &QToolButton::clicked, this, [this, n]() { SetOverride(n, QString()); });
	}
	if (!filterEdit->text().isEmpty())
		emit filterEdit->textChanged(filterEdit->text());
	UpdateRows();
}

void ThemeEditor::UpdateRow(VarRow &r)
{
	const bool over = state.overrides.contains(r.name);
	QFont f = r.label->font();
	f.setBold(over);
	r.label->setFont(f);
	r.reset->setVisible(over);
	const QString eff = Effective(r.name);
	if (r.swatch) {
		QColor c = ParseColorRaw(Resolve(r.name));
		r.swatch->setIcon(SwatchIcon(c, r.synthetic && !c.isValid()));
		r.swatch->setToolTip(c.isValid() ? ColorQss(c) : "theme default");
	}
	if (r.edit && !r.edit->hasFocus()) {
		QSignalBlocker b(r.edit);
		r.edit->setText(eff);
	}
	if (r.spin) {
		QSignalBlocker b(r.spin);
		r.spin->setValue(eff.trimmed().remove(r.suffix).toDouble());
	}
}

void ThemeEditor::UpdateRows()
{
	for (VarRow &r : rows)
		UpdateRow(r);
}

void ThemeEditor::UpdateQuick()
{
	loading = true;
	QColor accent = state.accent.isEmpty() ? ParseColorRaw(Resolve("primary")) : QColor(state.accent);
	accentBtn->setIcon(SwatchIcon(accent));
	accentBtn->setText(state.accent.isEmpty() ? "theme" : state.accent);
	accentBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	darkSlider->setValue(state.darkness);
	darkLabel->setText(state.darkness == 0 ? "theme" : QString("%1%2").arg(state.darkness > 0 ? "+" : "").arg(state.darkness));
	radiusSlider->setValue(state.radius);
	radiusLabel->setText(state.radius < 0 ? "theme" : QString("%1 px").arg(state.radius));
	densityBox->setCurrentIndex(state.density);
	fontScaleSpin->setValue(state.fontScale);
	fontCheck->setChecked(!state.fontFamily.isEmpty());
	fontBox->setEnabled(!state.fontFamily.isEmpty());
	if (!state.fontFamily.isEmpty())
		fontBox->setCurrentFont(QFont(state.fontFamily));
	for (int i = 0; i < 3; i++) {
		gradUi[i].on->setChecked(state.grad[i].on);
		gradUi[i].a->setIcon(SwatchIcon(state.grad[i].a));
		gradUi[i].b->setIcon(SwatchIcon(state.grad[i].b));
		gradUi[i].angle->setValue(state.grad[i].angle);
	}
	if (extraEdit->toPlainText() != state.extraQss)
		extraEdit->setPlainText(state.extraQss);
	nameEdit->setText(state.name);
	authorEdit->setText(state.author);
	versionEdit->setText(state.version);
	loading = false;
}

void ThemeEditor::SetOverride(const QString &n, const QString &rawIn)
{
	QString raw = rawIn.trimmed();
	static const QRegularExpression unsafe(R"([;{}])");
	raw.remove(unsafe);
	if (raw.isEmpty() || (!kSynthetic.contains(n) && raw == base.vars.value(n).trimmed()))
		state.overrides.remove(n);
	else
		state.overrides[n] = raw;
	UpdateRows();
	if (n == "primary")
		UpdateQuick();
	Changed();
}

void ThemeEditor::Changed()
{
	if (loading)
		return;
	if (livePreview->isChecked())
		previewTimer.start();
}

void ThemeEditor::SetAccent(const QColor &c)
{
	state.accent = c.name(QColor::HexRgb).toUpper();
	QColor bg = ParseColorRaw(Resolve("bg_base"));
	if (!bg.isValid())
		bg = QColor("#101014");
	QMap<QString, QColor> set = {
		{"primary", c},
		{"primary_light", WithLightness(c, 0.08)},
		{"primary_lighter", WithLightness(c, 0.18)},
		{"primary_dark", WithLightness(c, -0.10)},
		{"primary_darker", WithLightness(c, -0.22)},
		{"primary_soft", Mix(bg, c, 0.22)},
		{"primary_soft_hover", Mix(bg, c, 0.32)},
	};
	if (base.vars.contains("blue3")) {
		set["blue1"] = WithLightness(c, 0.18);
		set["blue2"] = WithLightness(c, 0.08);
		set["blue3"] = c;
		set["blue4"] = WithLightness(c, -0.10);
		set["blue5"] = WithLightness(c, -0.22);
		set["blue6"] = Mix(bg, c, 0.45);
	}
	for (auto it = set.begin(); it != set.end(); ++it)
		state.overrides[it.key()] = it.value().name(QColor::HexRgb).toUpper();
	UpdateQuick();
	UpdateRows();
	Changed();
}

void ThemeEditor::ApplyQuickDarkness()
{
	static const QRegularExpression re(
		R"(^(grey\d+|black\d+|bg_\w+|input_bg\w*|button_bg\w*|tab_bg\w*|border_color|border_strong|scrollbar_(handle|bg|hover)|input_border\w*|button_border\w*)$)");
	for (const QString &n : base.order) {
		if (!re.match(n).hasMatch())
			continue;
		QColor c = ParseColorRaw(base.vars.value(n));
		if (!c.isValid() || c.alpha() == 0)
			continue; /* aliases follow their target */
		if (state.darkness == 0)
			state.overrides.remove(n);
		else
			state.overrides[n] = ColorRaw(Darken(c, state.darkness), n);
	}
}

void ThemeEditor::SetDarkness(int d)
{
	state.darkness = qBound(-50, d, 50);
	ApplyQuickDarkness();
	UpdateQuick();
	UpdateRows();
	Changed();
}

void ThemeEditor::ApplyQuickRadius()
{
	if (state.radius < 0) {
		for (const char *n : {"border_radius", "border_radius_small", "border_radius_large"})
			state.overrides.remove(n);
		return;
	}
	int r = state.radius;
	state.overrides["border_radius"] = QString("%1px").arg(r);
	state.overrides["border_radius_small"] = QString("%1px").arg(qRound(r * 0.55));
	state.overrides["border_radius_large"] = QString("%1px").arg(qRound(r * 1.3));
}

void ThemeEditor::SetRadius(int r)
{
	state.radius = qBound(-1, r, 30);
	ApplyQuickRadius();
	UpdateQuick();
	UpdateRows();
	Changed();
}

void ThemeEditor::ApplyQuickDensity()
{
	static const int pad[4] = {0, 1, 4, 7};
	if (state.density <= 0) {
		state.overrides.remove("padding_base_value");
		state.overrides.remove("spacing_base_value");
		return;
	}
	int p = pad[state.density];
	state.overrides["padding_base_value"] = QString::number(p);
	state.overrides["spacing_base_value"] = QString::number(2 + p / 2.0, 'f', p % 2 ? 1 : 0);
}

void ThemeEditor::SetGradient(int i, bool on, const QColor &a, const QColor &b, int angle)
{
	state.grad[i] = {on, a, b, angle};
	UpdateQuick();
	Changed();
}

void ThemeEditor::SetExtraQss(const QString &qss)
{
	state.extraQss = qss;
	UpdateQuick();
	Changed();
}

void ThemeEditor::SetMeta(const QString &name, const QString &author)
{
	state.name = name;
	state.author = author;
	UpdateQuick();
}

void ThemeEditor::PreviewNow()
{
	previewTimer.stop();
	QString err;
	if (!CheckUrls(state.extraQss, &err)) {
		SetStatus("Extra QSS not applied: " + err, true);
		return;
	}
	QString dir = PreviewDir();
	QString path = dir + "/preview.ovt";
	if (!WriteBytes(path, GenerateOvt(state, base, kPreviewId, "Theme Editor preview").toUtf8()) ||
	    !RegisterTheme(kPreviewId, "Theme Editor preview", state.author, state.baseId, path, false)) {
		SetStatus("Preview failed", true);
		return;
	}
	App()->SetTheme(kPreviewId);
	previewActive = true;
}

void ThemeEditor::RestoreOriginal()
{
	previewTimer.stop();
	if (previewActive)
		App()->SetTheme(originalId);
	previewActive = false;
}

QString ThemeEditor::Save(bool quiet)
{
	QString err;
	state.name = CleanMeta(nameEdit->text());
	state.author = CleanMeta(authorEdit->text());
	state.version = CleanMeta(versionEdit->text(), 16);
	if (state.name.isEmpty()) {
		SetStatus("Give the theme a name first", true);
		return {};
	}
	if (!CheckUrls(state.extraQss, &err)) {
		SetStatus("Not saved: " + err, true);
		return {};
	}
	QString slug = Slug(state.name);
	QString id = kUserPrefix + slug;
	if (!quiet && id != editingUserId && App()->GetTheme(id) &&
	    QMessageBox::question(this, "Replace theme",
				  QString("A user theme named \"%1\" exists. Replace it?").arg(state.name)) !=
		    QMessageBox::Yes)
		return {};
	QString path = UserThemePath(slug);
	if (!WriteBytes(path, GenerateOvt(state, base, id, state.name).toUtf8()) ||
	    !RegisterTheme(id, state.name, state.author, state.baseId, path, true)) {
		SetStatus("Could not save " + path, true);
		return {};
	}
	App()->SetTheme(id);
	SaveThemeChoice(id);
	previewTimer.stop();
	previewActive = false;
	originalId = id;
	editingUserId = id;
	loadedState = state;
	/* preview screenshot for the theme list and exports, after the new style is laid out */
	QPointer<ThemeEditor> self(this);
	QTimer::singleShot(400, main, [self, main = main, path]() {
		WriteBytes(SidecarPng(path), PngBytes(MainShot(main)));
		if (self)
			self->RefreshUserList();
	});
	FillStartFrom();
	RefreshUserList();
	SetStatus(QString("Saved \"%1\" (%2) and selected it").arg(state.name, id));
	return id;
}

bool ThemeEditor::ExportTo(const QString &path)
{
	QString err;
	if (!CheckUrls(state.extraQss, &err)) {
		SetStatus("Not exported: " + err, true);
		return false;
	}
	QString name = CleanMeta(nameEdit->text());
	if (name.isEmpty())
		name = "Exported theme";
	state.name = name;
	QString text = GenerateOvt(state, base, kUserPrefix + Slug(name), name);
	bool ok = WriteBytes(path, BuildPackage(text, PngBytes(MainShot(main))));
	SetStatus(ok ? "Exported to " + path : "Export failed: " + path, !ok);
	return ok;
}

void ThemeEditor::ShowTab(const QString &title)
{
	for (int i = 0; i < tabs->count(); i++)
		if (tabs->tabText(i).startsWith(title))
			tabs->setCurrentIndex(i);
}

void ThemeEditor::ImportFile(const QString &path, bool quiet)
{
	previewTimer.stop();
	QString err;
	QString id = ImportThemePackage(main, path, &err, quiet);
	if (id.isEmpty()) {
		if (!err.isEmpty())
			SetStatus("Import failed: " + err, true);
		return;
	}
	previewActive = false;
	originalId = id;
	FillStartFrom();
	RefreshUserList();
	LoadFrom(id);
	SetStatus("Imported and selected " + App()->GetTheme(id)->name);
}

void ThemeEditor::dragEnterEvent(QDragEnterEvent *e)
{
	for (const QUrl &u : e->mimeData()->urls())
		if (u.isLocalFile() && u.toLocalFile().endsWith(".myobstheme", Qt::CaseInsensitive)) {
			e->acceptProposedAction();
			return;
		}
}

void ThemeEditor::dropEvent(QDropEvent *e)
{
	for (const QUrl &u : e->mimeData()->urls())
		if (u.isLocalFile() && u.toLocalFile().endsWith(".myobstheme", Qt::CaseInsensitive)) {
			e->acceptProposedAction();
			QString f = u.toLocalFile();
			QTimer::singleShot(0, this, [this, f]() { ImportFile(f, false); });
			return;
		}
}

QPointer<ThemeEditor> g_editor;

QLayout *FindLayoutFor(QLayout *lay, QWidget *w)
{
	if (!lay)
		return nullptr;
	if (lay->indexOf(w) >= 0)
		return lay;
	for (int i = 0; i < lay->count(); i++)
		if (QLayout *sub = lay->itemAt(i)->layout())
			if (QLayout *found = FindLayoutFor(sub, w))
				return found;
	return nullptr;
}

/* adds "Theme Editor..." next to the theme picker whenever Settings opens */
class SettingsHook : public QObject {
	OBSBasic *main;

public:
	explicit SettingsHook(OBSBasic *m) : QObject(m), main(m) {}

protected:
	bool eventFilter(QObject *obj, QEvent *e) override
	{
		if (e->type() != QEvent::Show || !obj->isWidgetType() || !obj->inherits("OBSBasicSettings"))
			return false;
		auto *dlg = static_cast<QWidget *>(obj);
		auto *combo = dlg->findChild<QComboBox *>("theme");
		if (!combo || dlg->findChild<QPushButton *>("myobsThemeEditorButton"))
			return false;
		QLayout *lay = FindLayoutFor(combo->parentWidget() ? combo->parentWidget()->layout() : nullptr, combo);
		if (!lay)
			return false;
		auto *box = new QWidget;
		auto *h = new QHBoxLayout(box);
		h->setContentsMargins(0, 0, 0, 0);
		delete lay->replaceWidget(combo, box);
		h->addWidget(combo, 1);
		auto *btn = new QPushButton("Theme Editor...");
		btn->setObjectName("myobsThemeEditorButton");
		btn->setToolTip("Customize colors, roundness, fonts and gradients; export and import themes");
		h->addWidget(btn);
		OBSBasic *m = main;
		connect(btn, &QPushButton::clicked, dlg, [m, dlg]() { ShowThemeEditor(m, dlg); });
		return false;
	}
};

/* MYOBS_THEMEEDITOR_TEST=<out dir>: edit, save, export, delete, import and screenshot each step */
void ThemeEditorTest(OBSBasic *main)
{
	QString out = qEnvironmentVariable("MYOBS_THEMEEDITOR_TEST");
	if (out.isEmpty())
		return;
	QDir().mkpath(out);
	QString mode = qEnvironmentVariable("MYOBS_THEMEEDITOR_TEST_MODE", "full");
	auto shot = [out](QWidget *w, const QString &name) {
		bool ok = w && w->grab().save(out + "/" + name + ".png");
		blog(LOG_INFO, "[myobs] themeeditor test shot %s: %s", name.toUtf8().constData(), ok ? "saved" : "FAILED");
	};
	auto t = std::make_shared<int>(4000);
	auto at = [main, t](int delay, std::function<void()> fn) {
		*t += delay;
		QTimer::singleShot(*t, main, fn);
	};
	blog(LOG_INFO, "[myobs] themeeditor test: start theme %s", CurrentThemeId().toUtf8().constData());
	if (mode == "shot") {
		at(0, [main, shot]() { shot(main, "te_restart_main"); });
		at(200, [main]() { ShowThemeEditor(main); });
		at(1200, [shot]() {
			if (g_editor) {
				g_editor->ShowTab("My themes");
				shot(g_editor, "te_restart_mythemes");
				g_editor->close();
			}
		});
		return;
	}
	const QString pkg = out + "/test_sunset.myobstheme";
	at(0, [main]() { ShowThemeEditor(main); });
	at(800, []() {
		if (!g_editor)
			return;
		g_editor->SetMeta("Test Sunset", "myobs test");
		g_editor->SetAccent(QColor("#FF7A1A"));
		g_editor->SetRadius(14);
		g_editor->SetGradient(0, true, QColor("#5A3A2A"), QColor("#24140C"), 90);
		g_editor->SetGradient(1, true, QColor("#40251A"), QColor("#0C0806"), 0);
		g_editor->SetExtraQss("OBSBasicStatusBar {\n    border-top: 2px solid var(--primary);\n}");
		g_editor->PreviewNow();
	});
	at(1500, [main, shot]() {
		shot(main, "te_1_preview_main");
		if (g_editor) {
			g_editor->ShowTab("Quick");
			shot(g_editor, "te_2_editor_quick");
			g_editor->ShowTab("Accent");
			shot(g_editor, "te_3_editor_accent");
			g_editor->ShowTab("Advanced");
			shot(g_editor, "te_4_editor_advanced");
		}
	});
	at(800, [main, shot]() {
		if (!g_editor)
			return;
		QString id = g_editor->Save(true);
		blog(LOG_INFO, "[myobs] themeeditor test: saved '%s', current %s", id.toUtf8().constData(),
		     CurrentThemeId().toUtf8().constData());
	});
	at(1000, [main, shot, pkg]() {
		shot(main, "te_5_saved_main");
		if (!g_editor)
			return;
		bool ok = g_editor->ExportTo(pkg);
		blog(LOG_INFO, "[myobs] themeeditor test: export %s (%lld bytes)", ok ? "ok" : "FAILED",
		     (long long)QFileInfo(pkg).size());
		g_editor->ShowTab("My themes");
		shot(g_editor, "te_6_mythemes");
	});
	at(800, [main, shot]() {
		QString err;
		const QString id = kUserPrefix + "test_sunset";
		QString path = App()->GetTheme(id) ? PathStr(App()->GetTheme(id)->location) : QString();
		bool ok = DeleteUserTheme(id, &err);
		blog(LOG_INFO, "[myobs] themeeditor test: delete %s %s, file still exists: %s, current %s",
		     ok ? "ok" : "FAILED", err.toUtf8().constData(), QFile::exists(path) ? "yes" : "no",
		     CurrentThemeId().toUtf8().constData());
		if (g_editor)
			g_editor->RefreshUserList();
	});
	at(1000, [main, shot, out]() {
		shot(main, "te_7_deleted_main");
		/* unsafe packages must be rejected */
		auto bad = [out](const QString &name, const QJsonObject &o) {
			QString f = out + "/" + name + ".myobstheme";
			WriteBytes(f, QJsonDocument(o).toJson());
			QString err;
			QString id = ImportThemePackage(nullptr, f, &err, true);
			blog(LOG_INFO, "[myobs] themeeditor test: unsafe '%s' -> %s (%s)", name.toUtf8().constData(),
			     id.isEmpty() ? "rejected" : "ACCEPTED", err.toUtf8().constData());
		};
		QString ovt = "@OBSThemeMeta {\n name: 'Bad';\n id: 'x';\n extends: 'com.obsproject.Yami';\n}\n";
		bad("bad_traversal", {{"format", "myobstheme"},
				      {"theme", ovt},
				      {"assets", QJsonObject{{"../../evil.png", "aGVsbG8="}}}});
		bad("bad_exe", {{"format", "myobstheme"}, {"theme", ovt}, {"assets", QJsonObject{{"x/run.exe", "aGVsbG8="}}}});
		bad("bad_url", {{"format", "myobstheme"}, {"theme", ovt + "QWidget { background: url(C:/Windows/x.png); }"}});
		bad("bad_format", {{"format", "zip"}, {"theme", ovt}});
	});
	at(800, [main, pkg]() {
		QString err;
		QString id = ImportThemePackage(main, pkg, &err, true);
		blog(LOG_INFO, "[myobs] themeeditor test: import '%s' %s, current %s", id.toUtf8().constData(),
		     err.toUtf8().constData(), CurrentThemeId().toUtf8().constData());
		if (g_editor) {
			g_editor->RefreshUserList();
			g_editor->LoadFrom(id);
		}
	});
	at(1200, [main, shot]() {
		shot(main, "te_8_imported_main");
		if (g_editor) {
			g_editor->ShowTab("My themes");
			shot(g_editor, "te_9_mythemes_after");
		}
	});
}

} // namespace

QString ImportThemePackage(OBSBasic *main, const QString &path, QString *error, bool quiet)
{
	QString dummy;
	if (!error)
		error = &dummy;
	QFileInfo fi(path);
	if (!fi.isFile() || fi.size() > kMaxPackage) {
		*error = fi.isFile() ? "file is larger than 25 MB" : "file not found";
		return {};
	}
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly)) {
		*error = "cannot read the file";
		return {};
	}
	QJsonParseError pe;
	QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
	if (!doc.isObject() || doc.object()["format"].toString() != "myobstheme") {
		*error = "not a myobs theme file";
		return {};
	}
	QJsonObject o = doc.object();
	if (o["formatVersion"].toInt(1) > 1) {
		*error = "made by a newer myobs";
		return {};
	}
	QString text = o["theme"].toString();
	if (text.isEmpty() || text.size() > kMaxThemeText || !text.contains("@OBSThemeMeta")) {
		*error = "the theme text is missing or too large";
		return {};
	}
	if (text.contains(QChar(0))) {
		*error = "the theme text contains binary data";
		return {};
	}
	if (!CheckUrls(StripComments(text), error))
		return {};

	QMap<QString, QByteArray> assets;
	qint64 total = 0;
	QJsonObject ja = o["assets"].toObject();
	if (ja.size() > 64) {
		*error = "too many files";
		return {};
	}
	for (auto it = ja.begin(); it != ja.end(); ++it) {
		QString rel = it.key();
		if (!SafeAssetPath(rel)) {
			*error = "unsafe file in the package: " + rel.left(80);
			return {};
		}
		QByteArray data = QByteArray::fromBase64(it.value().toString().toLatin1());
		total += data.size();
		if (total > kMaxAssets || !SafeAssetData(rel, data)) {
			*error = "file is not a valid image or too large: " + rel;
			return {};
		}
		assets[rel] = data;
	}
	QByteArray preview = QByteArray::fromBase64(o["preview"].toString().toLatin1());
	if (!preview.isEmpty()) {
		QImage img;
		if (preview.size() > 4 * 1024 * 1024 || !img.loadFromData(preview, "PNG"))
			preview.clear();
	}

	QString name = CleanMeta(o["name"].toString());
	if (name.isEmpty())
		name = CleanMeta(ParseMeta(text).value("name"));
	bool replace = false;
	if (!quiet) {
		QMessageBox box(main);
		box.setWindowTitle("Import theme");
		box.setText(QString("Install the theme \"%1\"%2 (version %3)?")
				    .arg(name.toHtmlEscaped(),
					 o["author"].toString().isEmpty()
						 ? QString()
						 : " by " + CleanMeta(o["author"].toString()).toHtmlEscaped(),
					 CleanMeta(o["version"].toString("1.0"), 16).toHtmlEscaped()));
		QImage img;
		if (!preview.isEmpty() && img.loadFromData(preview))
			box.setIconPixmap(QPixmap::fromImage(img.scaledToWidth(320, Qt::SmoothTransformation)));
		box.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
		if (box.exec() != QMessageBox::Yes)
			return {};
		if (App()->GetTheme(kUserPrefix + Slug(name)))
			replace = QMessageBox::question(main, "Import theme",
							QString("A user theme named \"%1\" exists. Replace it? "
								"(No installs a copy)")
								.arg(name)) == QMessageBox::Yes;
	}
	return InstallTheme(text, assets, preview, name, replace, error);
}

void ShowThemeEditor(OBSBasic *main, QWidget *parent)
{
	if (g_editor && parent && g_editor->parentWidget() != parent) {
		g_editor->close();
		g_editor = nullptr;
	}
	if (!g_editor)
		g_editor = new ThemeEditor(main, parent ? parent : main);
	g_editor->show();
	g_editor->raise();
	g_editor->activateWindow();
}

void InitThemeEditor(OBSBasic *main)
{
	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	QAction *a = new QAction("Theme Editor...", main);
	a->setObjectName("myobsThemeEditor");
	ui->menuTools->insertAction(ui->autoConfigure, a);
	QObject::connect(a, &QAction::triggered, main, [main]() { ShowThemeEditor(main); });
	qApp->installEventFilter(new SettingsHook(main));
	ThemeEditorTest(main);
}

} // namespace myobs
