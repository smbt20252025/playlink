#pragma once
#include <QWidget>
#include <QProcess>
#include <QString>

class QLabel;
class QPushButton;

class PlayLinkDock : public QWidget {
	Q_OBJECT
public:
	explicit PlayLinkDock(QWidget *parent = nullptr);
	~PlayLinkDock() override;

public slots:
	void onObsStreamingStopped();

private slots:
	void startBroadcast();
	void stopBroadcast();
	void readStats();
	void onRelayFinished(int code, QProcess::ExitStatus status);
	void startObsStream();

private:
	void setUiRunning(bool running);
	void setLocalRtmpService();

	QProcess *relay_ = nullptr;
	QLabel *statusLabel_ = nullptr;
	QLabel *speedLabel_ = nullptr;
	QPushButton *startBtn_ = nullptr;
	QPushButton *stopBtn_ = nullptr;
	QString statsBuf_;
	bool running_ = false;
};
