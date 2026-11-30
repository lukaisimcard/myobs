#pragma once

#include <obs.h>
#include <QWidget>
#include <QString>
#include <vector>

class QListWidget;
class QListWidgetItem;
class QPushButton;
class QLabel;

struct MultistreamTarget {
	QString name;
	QString platform; /* twitch, youtube, facebook, custom */
	QString server;
	QString key;
	bool enabled = true;
	bool share_encoder = true;
	int video_bitrate = 4500;
	int audio_bitrate = 160;

	/* runtime */
	obs_output_t *output = nullptr;
	obs_service_t *service = nullptr;
	obs_encoder_t *venc = nullptr; /* own encoders only, nullptr when shared */
	obs_encoder_t *aenc = nullptr;
	QString status;
};

class MultistreamDock : public QWidget {
	Q_OBJECT

public:
	explicit MultistreamDock(QWidget *parent = nullptr);
	~MultistreamDock() override;

	void Load();
	void Save();
	void StartAll(bool with_main);
	void StopAll();
	void ReleaseAll();
	bool AnyActive() const;

public slots:
	void OutputStatus(void *output, const QString &status);

private slots:
	void AddTarget();
	void EditTarget();
	void RemoveTarget();
	void ItemChanged(QListWidgetItem *item);
	void StartStopClicked();

private:
	bool EditDialog(MultistreamTarget &t, const QString &title);
	bool StartTarget(MultistreamTarget &t, bool with_main);
	void ReleaseTarget(MultistreamTarget &t);
	void Refresh();
	void UpdateButtons();

	std::vector<MultistreamTarget> targets;
	QListWidget *list = nullptr;
	QPushButton *addButton = nullptr;
	QPushButton *editButton = nullptr;
	QPushButton *removeButton = nullptr;
	QPushButton *startButton = nullptr;
	QLabel *hint = nullptr;
	bool refreshing = false;
};
