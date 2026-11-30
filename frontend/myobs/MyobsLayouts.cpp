/* myobs: dock layout presets (Docks > Layout Presets). Lock/unlock stays on Docks > Lock Docks. */
#include "Myobs.hpp"

#include <QMenu>

namespace myobs {

void ApplyLayout(OBSBasic *main, const QString &preset)
{
	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	QDockWidget *scenes = ui->scenesDock;
	QDockWidget *sources = ui->sourcesDock;
	QDockWidget *mixer = ui->mixerDock;
	QDockWidget *transitions = ui->transitionsDock;
	QDockWidget *controls = MyobsBridge::ControlsDock(main);
	QDockWidget *health = main->findChild<QDockWidget *>("myobsHealthDock");

	/* start from the OBS default arrangement (bottom row), extra docks get hidden */
	MyobsBridge::ResetDocks(main);

	auto dockRight = [main](QDockWidget *dock) {
		if (!dock)
			return;
		dock->setFloating(false);
		main->addDockWidget(Qt::RightDockWidgetArea, dock);
		dock->setVisible(true);
	};
	int sideWidth = std::min(main->width() * 22 / 100, 320);

	if (preset == "Streamer") {
		dockRight(health);
		if (health)
			main->resizeDocks({health}, {sideWidth}, Qt::Horizontal);
	} else if (preset == "Recorder") {
		transitions->setVisible(false);
		dockRight(health);
		if (health)
			main->resizeDocks({health}, {sideWidth}, Qt::Horizontal);
	} else if (preset == "Podcast") {
		sources->setVisible(false);
		transitions->setVisible(false);
		dockRight(mixer);
		main->resizeDocks({mixer}, {std::min(main->width() * 35 / 100, 480)}, Qt::Horizontal);
	} else if (preset == "Minimal") {
		scenes->setVisible(false);
		sources->setVisible(false);
		mixer->setVisible(false);
		transitions->setVisible(false);
		dockRight(controls);
		main->resizeDocks({controls}, {sideWidth}, Qt::Horizontal);
	}

	config_set_string(App()->GetUserConfig(), "myobs", "LayoutPreset", preset.toUtf8().constData());
	blog(LOG_INFO, "[myobs] layout preset: %s", preset.toUtf8().constData());
}

void InitLayouts(OBSBasic *main)
{
	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	QMenu *menu = new QMenu(T("Myobs.Layouts"), ui->menuDocks);
	menu->setObjectName("myobsLayoutPresets");
	static const char *presets[] = {"Streamer", "Recorder", "Podcast", "Minimal"};
	for (const char *p : presets) {
		QAction *a = menu->addAction(T((std::string("Myobs.Layouts.") + p).c_str()));
		QString name = p;
		QObject::connect(a, &QAction::triggered, main, [main, name]() { ApplyLayout(main, name); });
	}
	menu->addSeparator();
	menu->addAction(ui->lockDocks); /* same action as Docks > Lock Docks */
	/* Docks menu: Lock Docks, Full-height docks, Reset Docks, [Layout Presets], ... */
	QList<QAction *> actions = ui->menuDocks->actions();
	int idx = actions.indexOf(ui->resetDocks);
	if (idx >= 0 && idx + 1 < actions.size())
		ui->menuDocks->insertMenu(actions[idx + 1], menu);
	else
		ui->menuDocks->addMenu(menu);
}

} // namespace myobs
