/* myobs: Game Mode. Keeps myobs out of a game's way while the game is focused:
 *  - process priority class below normal (and the GPU scheduling class below normal) while no output
 *    runs; while streaming / recording the class stays what OBS wants (Settings > Advanced > Process
 *    Priority) so encoders and outputs never drop, only the UI thread and myobs worker threads go
 *    below normal. Audio threads stay at normal effective priority (monitoring does not crackle).
 *  - the main preview is paused (as OBS does when minimized), the main window stops repainting
 *    and Aero Glass is suspended (DWM re-blurs it on every change behind the window), so docks,
 *    meters and stats cost nothing until myobs is focused again.
 *  - Tools > Game Mode (Ctrl+Shift+G, also in the Ctrl+K palette): on whenever another program is
 *    in front. Tools > Game Mode: Automatic: on only while a fullscreen program or a known game is
 *    in front. Foreground changes come from a WinEvent hook (no polling), plus a 2 s recheck while
 *    another program is in front (games that go fullscreen after taking focus).
 *  - Health dock shows the state and offers a hardware encoder when x264 is set.
 * Dev hook: MYOBS_UITEST step gamemode:<on|auto|off|engage|release> (engage = act as if a game
 * were focused). */
#include "Myobs.hpp"

#include <obs-frontend-api.h>
#include <util/platform.h>

#include <QAction>
#include <QApplication>
#include <QMenu>
#include <QTimer>

#include <iterator>
#include <map>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#endif

using namespace std;

void MyobsSuspendGlass(bool suspend); /* MyobsTheme.cpp */

namespace myobs {

namespace {

struct GameMode {
	OBSBasic *main = nullptr;
	QAction *toggle = nullptr, *autoAct = nullptr;
	bool on = false, autoOn = false;
	bool forced = false;  /* test hook: pretend a game is focused */
	bool engaged = false; /* a game is focused and Game Mode applies */
	bool touched = false; /* priorities were changed at least once */
	bool outputStarting = false;
	QString game; /* exe of the focused game */
	bool previewPaused = false, updatesPaused = false;
	QTimer recheck;
	obs_hotkey_id hotkey = OBS_INVALID_HOTKEY_ID;
#ifdef _WIN32
	HWINEVENTHOOK hook = nullptr;
	DWORD uiThread = 0;
	map<DWORD, int> threads; /* tid -> original priority of threads we changed */
	DWORD appliedClass = 0;
	int gpuOrig = -1, gpuApplied = -1;
#endif
};

GameMode *g = nullptr;

/* exe names (lower case) that count as games in automatic mode even when windowed */
const char *kKnownGames[] = {"cs2.exe", "csgo.exe", "valorant-win64-shipping.exe", "fortniteclient-win64-shipping.exe",
			     "league of legends.exe", "r5apex.exe", "r5apex_dx12.exe", "overwatch.exe", "gta5.exe",
			     "gta5_enhanced.exe", "rocketleague.exe", "minecraft.windows.exe", "eldenring.exe",
			     "dota2.exe", "cod.exe", "bf2042.exe", "pubg-win64-shipping.exe", "tslgame.exe",
			     "rainbowsix.exe", "destiny2.exe", "eft.exe", "escapefromtarkov.exe", "warframe.x64.exe",
			     "witcher3.exe", "cyberpunk2077.exe", "starfield.exe", "helldivers2.exe",
			     "marvel-win64-shipping.exe", "deadlock.exe", "project8.exe", "palworld-win64-shipping.exe",
			     "robloxplayerbeta.exe", "osu!.exe", "factorio.exe", "terraria.exe", "stardew valley.exe",
			     "bg3.exe", "bg3_dx11.exe", "rdr2.exe", "forzahorizon5.exe", "acc.exe"};
/* fullscreen does not make these a game (video, presentations, desktop) */
const char *kNotGames[] = {"chrome.exe", "msedge.exe", "firefox.exe", "brave.exe", "opera.exe", "vivaldi.exe",
			   "vlc.exe", "mpv.exe", "mpc-hc64.exe", "potplayermini64.exe", "explorer.exe",
			   "powerpnt.exe", "applicationframehost.exe", "searchhost.exe", "startmenuexperiencehost.exe",
			   "shellexperiencehost.exe", "lockapp.exe", "obs64.exe"};

bool InList(const QString &exe, const char *const *list, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (exe == QLatin1String(list[i]))
			return true;
	return false;
}

bool OutputsActive()
{
	return g->outputStarting || obs_frontend_streaming_active() || obs_frontend_recording_active() ||
	       obs_frontend_replay_buffer_active() || obs_frontend_virtualcam_active();
}

#ifdef _WIN32
/* foreground program: exe (lower case), and whether it covers its monitor without a title bar */
bool Foreground(QString &exe, bool &fullscreen)
{
	HWND w = GetForegroundWindow();
	if (!w)
		return false;
	DWORD pid = 0;
	GetWindowThreadProcessId(w, &pid);
	if (!pid || pid == GetCurrentProcessId())
		return false;
	wchar_t cls[64] = {};
	GetClassNameW(w, cls, 64);
	if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd") ||
	    !wcscmp(cls, L"Shell_SecondaryTrayWnd"))
		return false;
	exe.clear();
	if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
		wchar_t path[MAX_PATH];
		DWORD len = MAX_PATH;
		if (QueryFullProcessImageNameW(p, 0, path, &len))
			exe = QString::fromWCharArray(path, (int)len).section('\\', -1).toLower();
		CloseHandle(p);
	}
	fullscreen = false;
	RECT r;
	MONITORINFO mi = {sizeof(mi)};
	LONG style = GetWindowLongW(w, GWL_STYLE);
	if (GetWindowRect(w, &r) && GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi))
		fullscreen = (style & WS_CAPTION) != WS_CAPTION && r.left <= mi.rcMonitor.left &&
			     r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right &&
			     r.bottom >= mi.rcMonitor.bottom;
	QUERY_USER_NOTIFICATION_STATE st;
	if (!fullscreen && SUCCEEDED(SHQueryUserNotificationState(&st)) && st == QUNS_RUNNING_D3D_FULL_SCREEN)
		fullscreen = true; /* exclusive fullscreen D3D app */
	return true;
}

using GetThreadDescriptionFn = HRESULT(WINAPI *)(HANDLE, PWSTR *);
using D3DKMTSetPrioFn = LONG(APIENTRY *)(HANDLE, int);
using D3DKMTGetPrioFn = LONG(APIENTRY *)(HANDLE, int *);

QString ThreadName(HANDLE t)
{
	static auto fn = (GetThreadDescriptionFn)GetProcAddress(GetModuleHandleW(L"kernel32.dll"),
								 "GetThreadDescription");
	PWSTR desc = nullptr;
	if (!fn || FAILED(fn(t, &desc)) || !desc)
		return {};
	QString name = QString::fromWCharArray(desc);
	LocalFree(desc);
	return name;
}

void RestoreThreads()
{
	for (auto &[tid, prio] : g->threads) {
		if (HANDLE t = OpenThread(THREAD_SET_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid)) {
			SetThreadPriority(t, prio);
			CloseHandle(t);
		}
	}
	g->threads.clear();
}

/* lowClass: the process class is below normal, keep audio threads at normal effective priority.
 * Otherwise (outputs running) lower only the UI thread and myobs worker threads. */
void AdjustThreads(bool lowClass)
{
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
	if (snap == INVALID_HANDLE_VALUE)
		return;
	THREADENTRY32 te = {sizeof(te)};
	const DWORD pid = GetCurrentProcessId();
	for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
		if (te.th32OwnerProcessID != pid)
			continue;
		HANDLE t = OpenThread(THREAD_SET_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
		if (!t)
			continue;
		QString name = ThreadName(t);
		int cur = GetThreadPriority(t), want = cur;
		if (lowClass) {
			if (name.contains("audio", Qt::CaseInsensitive) && cur < THREAD_PRIORITY_HIGHEST)
				want = qMin(cur + 2, (int)THREAD_PRIORITY_HIGHEST);
		} else if (te.th32ThreadID == g->uiThread || name.startsWith("myobs", Qt::CaseInsensitive)) {
			if (cur > THREAD_PRIORITY_BELOW_NORMAL && cur != THREAD_PRIORITY_TIME_CRITICAL)
				want = THREAD_PRIORITY_BELOW_NORMAL;
		}
		if (want != cur && SetThreadPriority(t, want))
			g->threads.emplace(te.th32ThreadID, cur);
		CloseHandle(t);
	}
	CloseHandle(snap);
}

DWORD ConfiguredClass()
{
	const char *p = config_get_string(App()->GetAppConfig(), "General", "ProcessPriority");
	if (!p)
		return NORMAL_PRIORITY_CLASS;
	if (!strcmp(p, "High"))
		return HIGH_PRIORITY_CLASS;
	if (!strcmp(p, "AboveNormal"))
		return ABOVE_NORMAL_PRIORITY_CLASS;
	if (!strcmp(p, "BelowNormal"))
		return BELOW_NORMAL_PRIORITY_CLASS;
	if (!strcmp(p, "Idle"))
		return IDLE_PRIORITY_CLASS;
	return NORMAL_PRIORITY_CLASS;
}

void SetGpuClass(int cls)
{
	static HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
	static auto set = gdi ? (D3DKMTSetPrioFn)GetProcAddress(gdi, "D3DKMTSetProcessSchedulingPriorityClass") : nullptr;
	static auto get = gdi ? (D3DKMTGetPrioFn)GetProcAddress(gdi, "D3DKMTGetProcessSchedulingPriorityClass") : nullptr;
	if (!set)
		return;
	if (g->gpuOrig < 0) {
		int orig = 2; /* D3DKMT_SCHEDULINGPRIORITYCLASS_NORMAL */
		if (get)
			get(GetCurrentProcess(), &orig);
		g->gpuOrig = orig;
	}
	if (cls < 0)
		cls = g->gpuOrig;
	if (cls != g->gpuApplied && set(GetCurrentProcess(), cls) == 0)
		g->gpuApplied = cls;
}
#endif

/* priorities for the current state (also after an output starts or stops) */
void ApplyPriority()
{
#ifdef _WIN32
	if (!g->engaged && !g->touched)
		return;
	g->touched = true;
	const bool active = OutputsActive();
	const bool lowClass = g->engaged && !active;
	DWORD cls = lowClass ? BELOW_NORMAL_PRIORITY_CLASS : active ? ConfiguredClass() : NORMAL_PRIORITY_CLASS;
	if (cls != g->appliedClass || GetPriorityClass(GetCurrentProcess()) != cls) {
		SetPriorityClass(GetCurrentProcess(), cls);
		g->appliedClass = cls;
	}
	RestoreThreads();
	if (g->engaged)
		AdjustThreads(lowClass);
	/* 1 = D3DKMT_SCHEDULINGPRIORITYCLASS_BELOW_NORMAL; -1 = what the process had */
	SetGpuClass(lowClass ? 1 : -1);
	blog(LOG_INFO, "[myobs] game mode priority: class 0x%lx, %d thread(s) adjusted, gpu class %d (outputs %s)",
	     (unsigned long)GetPriorityClass(GetCurrentProcess()), (int)g->threads.size(), g->gpuApplied,
	     active ? "active" : "idle");
	if (!g->engaged && !active)
		g->touched = false;
#endif
}

void SetEngaged(bool engaged, const QString &game)
{
	if (engaged == g->engaged && game == g->game)
		return;
	const bool changed = engaged != g->engaged;
	g->engaged = engaged;
	g->game = game;
	if (!changed)
		return;
	OBSBasic *main = g->main;
	if (engaged) {
		if (MyobsBridge::PreviewWanted(main) && !main->isMinimized()) {
			MyobsBridge::ShowPreview(main, false);
			g->previewPaused = true;
		}
		if (main->updatesEnabled()) {
			main->setUpdatesEnabled(false);
			g->updatesPaused = true;
		}
		MyobsSuspendGlass(true);
	} else {
		MyobsSuspendGlass(false);
		if (g->previewPaused && MyobsBridge::PreviewWanted(main) && !main->isMinimized() && main->isVisible())
			MyobsBridge::ShowPreview(main, true);
		g->previewPaused = false;
		if (g->updatesPaused)
			main->setUpdatesEnabled(true);
		g->updatesPaused = false;
	}
	ApplyPriority();
	blog(LOG_INFO, "[myobs] game mode %s%s%s", engaged ? "engaged" : "released",
	     engaged && !game.isEmpty() ? " for " : "", engaged ? game.toUtf8().constData() : "");
}

void Evaluate()
{
	if (!g)
		return;
	bool armed = g->on || g->autoOn;
	QString exe;
	bool fullscreen = false, other = false;
#ifdef _WIN32
	other = armed && Foreground(exe, fullscreen);
#else
	other = armed && QApplication::applicationState() != Qt::ApplicationActive;
#endif
	bool game = false;
	if (other) {
		if (g->on)
			game = true;
		else
			game = InList(exe, kKnownGames, size(kKnownGames)) ||
			       (fullscreen && !InList(exe, kNotGames, size(kNotGames)));
	}
	if (g->forced) {
		game = true;
		exe = "uitest";
	}
	/* recheck slowly while another program is in front (it may go fullscreen later) */
	if (other && !g->forced && !g->recheck.isActive())
		g->recheck.start();
	else if ((!other || g->forced) && g->recheck.isActive())
		g->recheck.stop();
	SetEngaged(game, game ? exe : QString());
}

#ifdef _WIN32
void CALLBACK OnForeground(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD)
{
	Evaluate();
}
#endif

void UpdateHook()
{
#ifdef _WIN32
	bool want = g->on || g->autoOn;
	if (want && !g->hook)
		g->hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnForeground, 0, 0,
					  WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
	else if (!want && g->hook) {
		UnhookWinEvent(g->hook);
		g->hook = nullptr;
	}
#endif
	Evaluate();
}

void SuggestHardwareEncoder()
{
	QString hw = HardwareEncoder();
	if (UsingSoftwareEncoder(g->main) && !hw.isEmpty())
		Notify(g->main, QString(T("Myobs.GameMode.SuggestHw")).arg(HardwareEncoderLabel(hw)));
}

void SetOn(bool on, bool fromUser)
{
	g->on = on;
	config_set_bool(App()->GetUserConfig(), "myobs", "GameMode", on);
	if (fromUser) /* test hooks do not persist */
		config_save_safe(App()->GetUserConfig(), "tmp", nullptr);
	QSignalBlocker b(g->toggle);
	g->toggle->setChecked(on);
	UpdateHook();
	if (on && fromUser && g->main->isActiveWindow()) { /* no tray pop-ups over a game (hotkey) */
		Notify(g->main, T("Myobs.GameMode.OnToast"));
		SuggestHardwareEncoder();
	}
}

void SetAuto(bool on, bool fromUser)
{
	g->autoOn = on;
	config_set_bool(App()->GetUserConfig(), "myobs", "GameModeAuto", on);
	if (fromUser) /* test hooks do not persist */
		config_save_safe(App()->GetUserConfig(), "tmp", nullptr);
	QSignalBlocker b(g->autoAct);
	g->autoAct->setChecked(on);
	UpdateHook();
	if (on && fromUser)
		SuggestHardwareEncoder();
}

void OnEvent(enum obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_STREAMING_STARTING:
	case OBS_FRONTEND_EVENT_RECORDING_STARTING:
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STARTING:
		g->outputStarting = true;
		ApplyPriority();
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
	case OBS_FRONTEND_EVENT_RECORDING_STARTED:
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STARTED:
	case OBS_FRONTEND_EVENT_VIRTUALCAM_STARTED:
	case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
	case OBS_FRONTEND_EVENT_RECORDING_STOPPED:
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STOPPED:
	case OBS_FRONTEND_EVENT_VIRTUALCAM_STOPPED:
		g->outputStarting = false;
		/* after OBS applied its own priority for the new state */
		QTimer::singleShot(0, g->main, []() { ApplyPriority(); });
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		SetEngaged(false, {});
		ApplyPriority();
#ifdef _WIN32
		if (g->hook)
			UnhookWinEvent(g->hook);
		g->hook = nullptr;
#endif
		break;
	default:
		break;
	}
}

} // namespace

bool GameModeEngaged()
{
	return g && g->engaged;
}

bool GameModeArmed()
{
	return g && (g->on || g->autoOn);
}

QString GameModeStatus()
{
	if (!g || !(g->on || g->autoOn))
		return T("Myobs.GameMode.Status.Off");
	QString mode = T(g->on ? "Myobs.GameMode.Status.Manual" : "Myobs.GameMode.Status.Auto");
	if (g->engaged)
		return QString(T("Myobs.GameMode.Status.Engaged")).arg(mode, g->game);
	return QString(T("Myobs.GameMode.Status.Waiting")).arg(mode);
}

void ToggleGameMode(OBSBasic *)
{
	if (g)
		SetOn(!g->on, true);
}

void GameModeTest(const QString &arg)
{
	if (!g)
		return;
	if (arg == "on")
		SetOn(true, false);
	else if (arg == "off") {
		g->forced = false;
		SetOn(false, false);
		SetAuto(false, false);
	} else if (arg == "auto")
		SetAuto(true, false);
	else if (arg == "engage" || arg == "release") {
		g->forced = arg == "engage";
		Evaluate();
	}
	blog(LOG_INFO, "[myobs] game mode test %s: %s", arg.toUtf8().constData(),
	     GameModeStatus().toUtf8().constData());
}

void InitGameMode(OBSBasic *main)
{
	g = new GameMode;
	g->main = main;
#ifdef _WIN32
	g->uiThread = GetCurrentThreadId();
#endif
	g->recheck.setInterval(2000);
	QObject::connect(&g->recheck, &QTimer::timeout, main, []() { Evaluate(); });
	config_t *cfg = App()->GetUserConfig();
	config_set_default_bool(cfg, "myobs", "GameMode", false);
	config_set_default_bool(cfg, "myobs", "GameModeAuto", false);

	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	g->toggle = new QAction(T("Myobs.GameMode"), main);
	g->toggle->setObjectName("myobsGameMode");
	g->toggle->setCheckable(true);
	g->toggle->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_G));
	g->toggle->setToolTip(T("Myobs.GameMode.Tip"));
	g->toggle->setStatusTip(T("Myobs.GameMode.Tip"));
	g->autoAct = new QAction(T("Myobs.GameMode.Auto"), main);
	g->autoAct->setObjectName("myobsGameModeAuto");
	g->autoAct->setCheckable(true);
	g->autoAct->setToolTip(T("Myobs.GameMode.Auto.Tip"));
	g->autoAct->setStatusTip(T("Myobs.GameMode.Auto.Tip"));
	ui->menuTools->insertSeparator(ui->autoConfigure);
	ui->menuTools->insertAction(ui->autoConfigure, g->toggle);
	ui->menuTools->insertAction(ui->autoConfigure, g->autoAct);
	ui->menuTools->insertSeparator(ui->autoConfigure);
	g->on = config_get_bool(cfg, "myobs", "GameMode");
	g->autoOn = config_get_bool(cfg, "myobs", "GameModeAuto");
	g->toggle->setChecked(g->on); /* before connecting: no toast at startup */
	g->autoAct->setChecked(g->autoOn);
	QObject::connect(g->toggle, &QAction::toggled, main, [](bool on) { SetOn(on, true); });
	QObject::connect(g->autoAct, &QAction::toggled, main, [](bool on) { SetAuto(on, true); });

	/* global hotkey (Settings > Hotkeys), works while the game has focus; saved with the collection */
	g->hotkey = obs_hotkey_register_frontend(
		"myobs.GameMode", T("Myobs.GameMode.Hotkey").toUtf8().constData(),
		[](void *, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
			if (pressed)
				QMetaObject::invokeMethod(g->main, []() { SetOn(!g->on, true); }, Qt::QueuedConnection);
		},
		nullptr);
	obs_frontend_add_save_callback(
		[](obs_data_t *data, bool saving, void *) {
			if (saving) {
				OBSDataArrayAutoRelease a = obs_hotkey_save(g->hotkey);
				obs_data_set_array(data, "myobs_gamemode_hotkey", a);
			} else {
				OBSDataArrayAutoRelease a = obs_data_get_array(data, "myobs_gamemode_hotkey");
				obs_hotkey_load(g->hotkey, a);
			}
		},
		nullptr);

	/* myobs itself coming to the front releases Game Mode at once */
	QObject::connect(qApp, &QGuiApplication::applicationStateChanged, main, [](Qt::ApplicationState) {
		if (g->on || g->autoOn)
			Evaluate();
	});
	obs_frontend_add_event_callback(OnEvent, nullptr);
	UpdateHook();
}

} // namespace myobs
