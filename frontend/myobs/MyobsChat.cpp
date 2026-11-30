/* myobs: Chat dock (Docks > Chat). Reads a Twitch channel's chat without logging in (anonymous
 * IRC, TLS when available) and shows it with name colors and badges; emotes stay as their text
 * names. Pop out floats the dock as its own window. "Show on Chat sources" sends every message
 * to the "Chat (myobs)" sources (plugins/myobs-record) for an on-screen overlay.
 * YouTube live chat needs an API key or scraping, so it is not included.
 * Settings in the user config, section myobs: ChatChannel, ChatOverlay, ChatAutoConnect.
 * Dev test: MYOBS_CHAT_TEST_FILE=<file with raw IRC lines>, control step chat:feed. */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>

#include <QCheckBox>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSslSocket>
#include <QTcpSocket>
#include <QTextBrowser>
#include <QTimer>
#include <QVBoxLayout>

using namespace std;

namespace myobs {

namespace {

config_t *Cfg()
{
	return App()->GetUserConfig();
}

struct ChatMessage {
	QString name, text, badges;
	QColor color;
	bool system = false;
};

/* parses one Twitch IRC line (with IRCv3 tags) */
bool ParseIrc(const QString &line, ChatMessage &out, QString &command, QString &pingArg)
{
	QString rest = line;
	QHash<QString, QString> tags;
	if (rest.startsWith('@')) {
		int sp = rest.indexOf(' ');
		for (const QString &kv : rest.mid(1, sp - 1).split(';')) {
			int eq = kv.indexOf('=');
			tags.insert(kv.left(eq), eq >= 0 ? kv.mid(eq + 1) : QString());
		}
		rest = rest.mid(sp + 1);
	}
	QString prefix;
	if (rest.startsWith(':')) {
		int sp = rest.indexOf(' ');
		prefix = rest.mid(1, sp - 1);
		rest = rest.mid(sp + 1);
	}
	int sp = rest.indexOf(' ');
	command = sp < 0 ? rest : rest.left(sp);
	QString params = sp < 0 ? QString() : rest.mid(sp + 1);
	int colon = params.indexOf(" :");
	QString trailing = colon >= 0 ? params.mid(colon + 2) : (params.startsWith(':') ? params.mid(1) : QString());
	if (command == "PING") {
		pingArg = trailing.isEmpty() ? params : trailing;
		return false;
	}
	if (command != "PRIVMSG" && command != "USERNOTICE")
		return false;

	QString login = prefix.section('!', 0, 0);
	out.name = tags.value("display-name");
	if (out.name.isEmpty())
		out.name = login;
	out.text = trailing;
	if (out.text.startsWith("\x01" "ACTION ") && out.text.endsWith('\x01'))
		out.text = out.text.mid(8, out.text.size() - 9); /* /me */
	QString c = tags.value("color");
	if (c.size() == 7 && c.startsWith('#')) {
		out.color = QColor(c);
	} else {
		static const QColor palette[] = {QColor("#FF4A4A"), QColor("#4A90FF"), QColor("#3CC864"),
						 QColor("#B05AFF"), QColor("#FF9F2E"), QColor("#2ED0D0"),
						 QColor("#FF6EC7"), QColor("#C8C83C")};
		out.color = palette[qHash(login) % 8];
	}
	QStringList badges;
	for (const QString &b : tags.value("badges").split(',', Qt::SkipEmptyParts)) {
		QString kind = b.section('/', 0, 0);
		if (kind == "broadcaster")
			badges << "HOST";
		else if (kind == "moderator")
			badges << "MOD";
		else if (kind == "vip")
			badges << "VIP";
		else if (kind == "subscriber" || kind == "founder")
			badges << "SUB";
	}
	out.badges = badges.join(' ');
	if (command == "USERNOTICE") {
		out.system = true;
		QString sys = tags.value("system-msg").replace("\\s", " ");
		out.text = trailing.isEmpty() ? sys : sys + " " + trailing;
	}
	return !out.text.isEmpty() || out.system;
}

uint32_t ToAbgr(const QColor &c)
{
	return 0xFF000000u | (uint32_t(c.blue()) << 16) | (uint32_t(c.green()) << 8) | uint32_t(c.red());
}

class ChatWidget;
QPointer<ChatWidget> chatInstance;

class ChatWidget : public QWidget {
	OBSBasic *main;
	QDockWidget *dock;
	QLineEdit *channel;
	QPushButton *connectBtn, *popOut;
	QCheckBox *overlay;
	QLabel *status;
	QTextBrowser *view;
	QSslSocket *sock;
	QByteArray buffer;
	QString joined;
	bool wanted = false;
	QString announced; /* channel the "Reading the chat" line was shown for */
	QTimer reconnect;
	int messages = 0;

public:
	ChatWidget(OBSBasic *main_, QDockWidget *dock_) : QWidget(dock_), main(main_), dock(dock_)
	{
		chatInstance = this;
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		auto *row = new QHBoxLayout;
		channel = new QLineEdit(QString::fromUtf8(config_get_string(Cfg(), "myobs", "ChatChannel")));
		channel->setObjectName("myobsChatChannel");
		channel->setPlaceholderText(T("Myobs.Chat.Channel"));
		row->addWidget(channel, 1);
		connectBtn = new QPushButton(T("Myobs.Chat.Connect"));
		row->addWidget(connectBtn);
		popOut = new QPushButton(T("Myobs.Chat.PopOut"));
		popOut->setToolTip(T("Myobs.Chat.PopOutTip"));
		row->addWidget(popOut);
		v->addLayout(row);
		auto *row2 = new QHBoxLayout;
		overlay = new QCheckBox(T("Myobs.Chat.Overlay"));
		overlay->setToolTip(T("Myobs.Chat.OverlayTip"));
		overlay->setChecked(config_get_bool(Cfg(), "myobs", "ChatOverlay"));
		row2->addWidget(overlay, 1);
		status = new QLabel(T("Myobs.Chat.NotConnected"));
		status->setStyleSheet("color: gray;");
		row2->addWidget(status);
		v->addLayout(row2);
		view = new QTextBrowser;
		view->setObjectName("myobsChatView");
		view->setOpenExternalLinks(true);
		view->document()->setMaximumBlockCount(500);
		view->document()->setDefaultStyleSheet(
			".b { color: #000; background: #c8c8c8; font-size: small; font-weight: bold; }"
			".host { background: #e05050; color: white; } .mod { background: #3cb050; color: white; }"
			".vip { background: #d050d0; color: white; } .sub { background: #7860e0; color: white; }"
			".sys { color: #b0a0ff; }");
		v->addWidget(view, 1);

		sock = new QSslSocket(this);
		connect(sock, &QSslSocket::readyRead, this, [this]() { OnRead(); });
		connect(sock, &QAbstractSocket::connected, this, [this]() {
			if (!QSslSocket::supportsSsl())
				OnReady();
		});
		connect(sock, &QSslSocket::encrypted, this, [this]() { OnReady(); });
		connect(sock, &QAbstractSocket::disconnected, this, [this]() {
			SetStatus(T("Myobs.Chat.NotConnected"), false);
			if (wanted)
				reconnect.start(5000);
		});
		connect(sock, &QAbstractSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
			SetStatus(T("Myobs.Chat.Error"), false);
			blog(LOG_INFO, "[myobs] chat: %s", sock->errorString().toUtf8().constData());
			if (wanted && !reconnect.isActive())
				reconnect.start(5000);
		});
		reconnect.setSingleShot(true);
		connect(&reconnect, &QTimer::timeout, this, [this]() {
			if (wanted)
				Connect();
		});

		connect(connectBtn, &QPushButton::clicked, this, [this]() {
			if (wanted)
				Disconnect();
			else
				Connect();
		});
		connect(channel, &QLineEdit::returnPressed, this, [this]() { Connect(); });
		connect(popOut, &QPushButton::clicked, this, [this]() {
			dock->setFloating(!dock->isFloating());
			if (dock->isFloating())
				dock->resize(380, 600);
		});
		connect(overlay, &QCheckBox::toggled, this, [](bool on) {
			config_set_bool(Cfg(), "myobs", "ChatOverlay", on);
			config_save_safe(Cfg(), "tmp", nullptr);
		});
		if (config_get_bool(Cfg(), "myobs", "ChatAutoConnect") && !channel->text().isEmpty())
			QTimer::singleShot(2000, this, [this]() { Connect(); });
	}

	void SetStatus(const QString &s, bool ok)
	{
		status->setText(s);
		status->setStyleSheet(ok ? "color: #3cc864;" : "color: gray;");
		connectBtn->setText(wanted ? T("Myobs.Chat.Disconnect") : T("Myobs.Chat.Connect"));
	}

	void Connect()
	{
		QString ch = channel->text().trimmed().toLower();
		if (ch.startsWith('#'))
			ch = ch.mid(1);
		ch = ch.section('/', -1); /* allow pasting twitch.tv/name */
		if (ch.isEmpty())
			return;
		channel->setText(ch);
		config_set_string(Cfg(), "myobs", "ChatChannel", ch.toUtf8().constData());
		config_set_bool(Cfg(), "myobs", "ChatAutoConnect", true);
		config_save_safe(Cfg(), "tmp", nullptr);
		wanted = true;
		joined = ch;
		sock->abort();
		reconnect.stop(); /* abort() reports a disconnect, which would schedule another try */
		buffer.clear();
		if (QSslSocket::supportsSsl())
			sock->connectToHostEncrypted("irc.chat.twitch.tv", 6697);
		else
			sock->connectToHost("irc.chat.twitch.tv", 6667);
		SetStatus(T("Myobs.Chat.Connecting"), false);
	}

	void Disconnect()
	{
		announced.clear();
		wanted = false;
		reconnect.stop();
		sock->abort();
		config_set_bool(Cfg(), "myobs", "ChatAutoConnect", false);
		config_save_safe(Cfg(), "tmp", nullptr);
		SetStatus(T("Myobs.Chat.NotConnected"), false);
	}

	void OnReady()
	{
		QString nick = QString("justinfan%1").arg(QRandomGenerator::global()->bounded(10000, 99999));
		sock->write("CAP REQ :twitch.tv/tags twitch.tv/commands\r\n");
		sock->write(("NICK " + nick + "\r\n").toUtf8());
		sock->write(("JOIN #" + joined + "\r\n").toUtf8());
		SetStatus(QString(T("Myobs.Chat.Connected")).arg(joined), true);
	}

	void OnRead()
	{
		buffer += sock->readAll();
		int nl;
		while ((nl = buffer.indexOf("\r\n")) >= 0) {
			QString line = QString::fromUtf8(buffer.left(nl));
			buffer.remove(0, nl + 2);
			HandleLine(line);
		}
	}

	void HandleLine(const QString &line)
	{
		ChatMessage m;
		QString cmd, ping;
		bool isMsg = ParseIrc(line, m, cmd, ping);
		if (cmd == "PING") {
			sock->write(("PONG :" + ping + "\r\n").toUtf8());
			return;
		}
		if (cmd == "ROOMSTATE" && line.contains("slow=")) { /* the full room state comes once, on join */
			blog(LOG_INFO, "[myobs] chat: joined #%s", joined.toUtf8().constData());
			if (announced != joined) /* not again on reconnects */
				AddSystem(QString(T("Myobs.Chat.Joined")).arg(joined));
			announced = joined;
			return;
		}
		if (cmd == "RECONNECT") {
			Connect();
			return;
		}
		if (isMsg)
			Show(m);
	}

	void AddSystem(const QString &text)
	{
		view->append("<span class='sys'><i>" + text.toHtmlEscaped() + "</i></span>");
	}

	void Show(const ChatMessage &m)
	{
		messages++;
		QString html;
		for (const QString &b : m.badges.split(' ', Qt::SkipEmptyParts))
			html += QString("<span class='b %1'>&nbsp;%2&nbsp;</span> ").arg(b.toLower(), b);
		QString text = m.text.toHtmlEscaped();
		static const QRegularExpression url("(https?://[^\\s<]+)");
		text.replace(url, "<a href='\\1'>\\1</a>");
		html += QString("<b style='color:%1'>%2</b>").arg(m.color.name(), m.name.toHtmlEscaped());
		html += m.system ? QString(" <span class='sys'>%1</span>").arg(text) : ": " + text;
		view->append(html);

		if (overlay->isChecked()) {
			QByteArray name = m.name.toUtf8(), msg = m.text.toUtf8(), badges = m.badges.toUtf8();
			uint32_t color = ToAbgr(m.color);
			struct Ctx {
				const char *name, *text, *badges;
				uint32_t color;
			} ctx{name.constData(), msg.constData(), badges.constData(), color};
			obs_enum_sources(
				[](void *p, obs_source_t *s) {
					if (strcmp(obs_source_get_unversioned_id(s), "myobs_chat") != 0)
						return true;
					auto *c = static_cast<Ctx *>(p);
					calldata_t cd = {};
					calldata_set_string(&cd, "name", c->name);
					calldata_set_string(&cd, "text", c->text);
					calldata_set_int(&cd, "color", c->color);
					calldata_set_string(&cd, "badges", c->badges);
					proc_handler_call(obs_source_get_proc_handler(s), "add_message", &cd);
					calldata_free(&cd);
					return true;
				},
				&ctx);
		}
	}

	/* test hook: feed (raw IRC lines from MYOBS_CHAT_TEST_FILE), overlay:on|off, log */
	void Test(const QString &arg)
	{
		if (arg == "feed") {
			QFile f(qEnvironmentVariable("MYOBS_CHAT_TEST_FILE"));
			if (f.open(QIODevice::ReadOnly))
				for (const QByteArray &l : f.readAll().split('\n'))
					if (!l.trimmed().isEmpty())
						HandleLine(QString::fromUtf8(l.trimmed()));
		} else if (arg.startsWith("connect:")) {
			channel->setText(arg.mid(8));
			Connect();
		} else if (arg == "overlay:on" || arg == "overlay:off") {
			overlay->setChecked(arg.endsWith("on"));
		} else if (arg.startsWith("source")) {
			/* adds a Chat source to the current scene, bottom right */
			OBSSourceAutoRelease sc = obs_frontend_get_current_scene();
			OBSSourceAutoRelease src = obs_source_create("myobs_chat", "Chat", nullptr, nullptr);
			if (sc && src) {
				obs_sceneitem_t *item = obs_scene_add(obs_scene_from_source(sc), src);
				vec2 pos;
				vec2_set(&pos, 1280.0f, 300.0f);
				obs_sceneitem_set_pos(item, &pos);
			}
		}
		blog(LOG_INFO, "[myobs] uitest chat %s: %d messages, overlay %d, status '%s'", arg.toUtf8().constData(),
		     messages, overlay->isChecked(), status->text().toUtf8().constData());
	}
};

} // namespace

QDockWidget *CreateChatDock(OBSBasic *main)
{
	auto *dock = new QDockWidget(main);
	dock->setObjectName("myobsChatDock");
	dock->setWindowTitle(T("Myobs.Chat"));
	dock->setWidget(new ChatWidget(main, dock));
	dock->setMinimumWidth(220);
	dock->setVisible(false);
	return dock;
}

void ChatTest(const QString &arg)
{
	if (chatInstance)
		chatInstance->Test(arg);
}

} // namespace myobs
