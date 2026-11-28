#pragma once
#include <QWidget>
#include <QString>
#include <QPixmap>
#include <QSize>
#include <QElapsedTimer>
#include <QFile>
#include <cstdint>
#include <obs.h>

class QLabel;
class QPushButton;
class QPaintEvent;
class QTimer;
class QTextEdit;
class SignalBars;
class LinkGraph;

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
	void updateStats();
	void onReconnectTimer();
	void onBlink();

private:
	bool createOutput(QString &err);
	void destroyOutput();
	void setUiRunning(bool running);
	void resetStats();
	void setStatus(const QString &text, const QString &textColor, const QString &dotColor);

	// التشغيل وإعادة الاتصال
	bool connectNow();
	void scheduleReconnect();

	// الجلسة والسجل
	void beginSession();
	void endSession();
	void logEvent(const QString &msg, const char *color);
	void updateCounters();

	// التنبيهات
	void applyLevel(int instantLevel, const QString &reason);
	int closeBadStretch();
	void updateBars();
	void setBanner(int level, const QString &text);
	void hideBanner();
	void applyBannerStyle();
	void notifyAlert(const QString &reason);

	static void sigStart(void *param, calldata_t *cd);
	static void sigStop(void *param, calldata_t *cd);

	static constexpr int kHist = 60; // عدد الثواني المحفوظة

	obs_output_t *output_ = nullptr;
	obs_encoder_t *venc_ = nullptr;
	obs_encoder_t *aenc_ = nullptr;
	obs_service_t *service_ = nullptr;
	bool running_ = false;

	// واجهة
	QLabel *statusLabel_ = nullptr;
	QLabel *alert_ = nullptr;
	QLabel *counters_ = nullptr;
	QPushButton *startBtn_ = nullptr;
	QPushButton *stopBtn_ = nullptr;
	QPushButton *muteBtn_ = nullptr;
	QTextEdit *log_ = nullptr;
	LinkGraph *graph_ = nullptr;

	SignalBars *bars_ = nullptr;
	QLabel *timeLabel_ = nullptr;
	QLabel *bitrateLabel_ = nullptr;
	QTimer *statsTimer_ = nullptr;
	QTimer *reconnectTimer_ = nullptr;
	QTimer *blinkTimer_ = nullptr;
	QElapsedTimer elapsed_;
	qint64 lastTickMs_ = 0;
	uint64_t lastBytes_ = 0;

	// قياس جودة الاتصال
	int targetKbps_ = 0; // البت ريت المستهدف (فيديو + صوت)، 0 = لا يُستخدم
	int lastTotal_ = 0;  // آخر عدد إطارات
	int lastDropped_ = 0; // آخر عدد إطارات مفقودة
	uint32_t lastLagged_ = 0;  // آخر عدد إطارات متأخرة (رندر)
	uint32_t lastSkipped_ = 0; // آخر عدد إطارات متخطاة (ترميز)
	double kbpsHist_[4] = {0, 0, 0, 0};
	int histCount_ = 0;

	// سجل آخر 60 ثانية (حلقة دائرية)
	int totHist_[kHist] = {};
	int drpHist_[kHist] = {};
	int devHist_[kHist] = {};
	int sampleCount_ = 0;

	// حالة التنبيه (مع Hysteresis)
	int shownLevel_ = 0; // المستوى المعروض: 0 ممتاز، 1 متوسط، 2 سيئ
	int upTicks_ = 0;
	int downTicks_ = 0;
	int bannerLevel_ = 0;
	bool blinkOn_ = true;
	QString lastReason_;
	QElapsedTimer lastAlert_;
	QElapsedTimer badClock_;

	// إعادة الاتصال
	bool userStop_ = false;
	bool reconnecting_ = false;
	bool wasReconnect_ = false;
	int reconnectAttempt_ = 0;

	// إحصائيات الجلسة
	bool sessionActive_ = false;
	QElapsedTimer sessionClock_;
	int sessionDropped_ = 0;
	int longestBadSec_ = 0;
	int badEvents_ = 0;
	int disconnects_ = 0;
	QFile csv_;

	QPixmap bg_;
	QPixmap bgScaled_;
	QSize bgScaledFor_;
};
