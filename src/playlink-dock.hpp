#pragma once
#include <QWidget>
#include <QProcess>
#include <QString>
#include <QPixmap>
#include <QSize>

class QLabel;
class QPushButton;
class QPaintEvent;

class PlayLinkDock : public QWidget {
	Q_OBJECT
public:
	explicit PlayLinkDock(QWidget *parent = nullptr);
	~PlayLinkDock() override;

public slots:
	void onObsStreamingStopped();

protected:
	void paintEvent(QPaintEvent *event) override;

private slots:
	void startBroadcast();
	void stopBroadcast();
	void readStats();
	void onRelayFinished(int code, QProcess::ExitStatus status);
	void startObsStream();

private:
	void setUiRunning(bool running);
	void setLocalRtmpService();
	void setStatus(const QString &text, const QString &textColor, const QString &dotColor);
	void setSpeed(const QString &text, const QString &color);

	QProcess *relay_ = nullptr;
	QLabel *statusLabel_ = nullptr;
	QLabel *speedLabel_ = nullptr;
	QPushButton *startBtn_ = nullptr;
	QPushButton *stopBtn_ = nullptr;
	QString statsBuf_;
	bool running_ = false;

	QPixmap bg_;
	QPixmap bgScaled_;
	QSize bgScaledFor_;
};
