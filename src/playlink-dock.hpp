#pragma once
#include <QWidget>
#include <QString>
#include <QPixmap>
#include <QSize>
#include <obs.h>

class QLabel;
class QPushButton;
class QPaintEvent;

class PlayLinkDock : public QWidget {
	Q_OBJECT
public:
	explicit PlayLinkDock(QWidget *parent = nullptr);
	~PlayLinkDock() override;

	// يُستدعى عند إغلاق OBS
	void shutdown();

protected:
	void paintEvent(QPaintEvent *event) override;

private slots:
	void startBroadcast();
	void stopBroadcast();
	void onOutputStarted();
	void onOutputStopped(int code);

private:
	bool createOutput(QString &err);
	void destroyOutput();
	void setUiRunning(bool running);
	void setStatus(const QString &text, const QString &textColor, const QString &dotColor);

	static void sigStart(void *param, calldata_t *cd);
	static void sigStop(void *param, calldata_t *cd);

	obs_output_t *output_ = nullptr;
	obs_encoder_t *venc_ = nullptr;
	obs_encoder_t *aenc_ = nullptr;
	obs_service_t *service_ = nullptr;
	bool running_ = false;

	QLabel *statusLabel_ = nullptr;
	QPushButton *startBtn_ = nullptr;
	QPushButton *stopBtn_ = nullptr;

	QPixmap bg_;
	QPixmap bgScaled_;
	QSize bgScaledFor_;
};
