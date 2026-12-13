#pragma once
#include <QWidget>
#include <QString>
#include <QPixmap>
#include <QSize>
#include <QElapsedTimer>
#include <QByteArray>
#include <QIcon>
#include <cstdint>
#include <obs.h>

class QLabel;
class QPushButton;
class QPaintEvent;
class QTimer;
class SignalBars;
class LinkGraph;

// لقطة من إعدادات مخرج OBS (تُقارن لاكتشاف أي تعديل أثناء البث)
struct ObsOutCfg {
	QString vid;                 // المرمّز المستخدم فعلياً
	QString aid = "ffmpeg_aac"; // مرمّز الصوت
	int abit = 160;
	int track = 0;
	QByteArray videoJson;        // كل إعدادات مرمّز الفيديو (بت ريت، preset، بروفايل...)

	QString signature() const
	{
		return vid + "|" + aid + "|" + QString::number(abit) + "|" + QString::number(track) + "|" +
		       QString::fromUtf8(videoJson);
	}
};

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
	void onToggleClicked();

private:
	bool createOutput(QString &err);
	void destroyOutput();
	void setUiRunning(bool running);
	void resetStats();
	void setStatus(const QString &text, const QString &textColor, const QString &dotColor);

	// التشغيل وإعادة الاتصال
	bool connectNow();
	void scheduleReconnect();
	bool confirmStop(); // رسالة تأكيد إيقاف البث
	void openSettings();               // زر الترس: يفتح إعدادات OBS
	void applyLiveBitrate(int kbps);   // تغيير البت ريت أثناء البث
	void checkObsSettings();           // مراقبة تعديلات إعدادات المخرج في OBS
	bool askRestart();                 // رسالة: إعادة تشغيل البث لتطبيق الإعدادات؟
	void restartWithNewSettings();
	void setLiveIcon(bool on); // علامة البث الحمراء على أيقونة OBS في شريط المهام
	void setTaskbarOverlay(bool on); // شارة حمراء فوق زر OBS في شريط مهام ويندوز

	static void sigStart(void *param, calldata_t *cd);
	static void sigStop(void *param, calldata_t *cd);

	obs_output_t *output_ = nullptr;
	obs_encoder_t *venc_ = nullptr;
	obs_encoder_t *aenc_ = nullptr;
	obs_service_t *service_ = nullptr;
	bool running_ = false;

	QLabel *statusLabel_ = nullptr;
	QLabel *causeLabel_ = nullptr;
	QPushButton *toggleBtn_ = nullptr; // زر واحد: بدء / إيقاف
	QPushButton *gearBtn_ = nullptr;   // زر الترس: يفتح إعدادات OBS
	QLabel *pendingLabel_ = nullptr;   // تنبيه: إعدادات OBS تغيّرت وتنتظر إعادة التشغيل
	LinkGraph *graph_ = nullptr;
	QWidget *liveGroup_ = nullptr; // صف الإحصائيات + الرسم البياني
	QWidget *statsRow_ = nullptr;  // الإشارة + المعدل + الوقت (يختفي فور الإيقاف)

	SignalBars *bars_ = nullptr;
	QLabel *timeLabel_ = nullptr;
	QLabel *bitrateLabel_ = nullptr;
	QTimer *statsTimer_ = nullptr;
	QTimer *reconnectTimer_ = nullptr;
	QElapsedTimer elapsed_;
	qint64 lastTickMs_ = 0;
	uint64_t lastBytes_ = 0;

	// قياس جودة الاتصال
	int targetKbps_ = 0;  // البت ريت المستهدف (فيديو + صوت)، 0 = لا يُستخدم
	int audioKbps_ = 0;   // بت ريت الصوت
	bool isCbr_ = false;  // هل التحكم بالمعدل CBR؟

	// متابعة إعدادات OBS
	ObsOutCfg cur_;          // الإعدادات المستخدمة في البث الحالي
	QString ignoredSig_;     // تغيير اخترت "لاحقاً" له
	bool askingRestart_ = false;
	bool restartPending_ = false;
	int settingsTick_ = 0;

	// علامة البث على أيقونة شريط المهام
	QIcon origIcon_;
	QIcon liveIcon_;
	QIcon origTrayIcon_; // أيقونة منطقة الإشعارات الأصلية
	QIcon liveTrayIcon_; // نفسها مع العلامة الحمراء
	bool liveIconSet_ = false;
	void *overlayIcon_ = nullptr; // HICON للشارة (ويندوز فقط)
	bool overlayOn_ = false;
	int lastTotal_ = 0;   // آخر عدد إطارات
	int lastDropped_ = 0; // آخر عدد إطارات مفقودة
	double kbpsHist_[4] = {0, 0, 0, 0};
	int histCount_ = 0;

	// تمييز السبب (الجهاز أم الشبكة)
	uint32_t lastLagged_ = 0;  // آخر عدد إطارات متأخرة (رندر)
	uint32_t lastSkipped_ = 0; // آخر عدد إطارات متخطاة (ترميز)
	int devTicksLeft_ = 0;

	// إعادة الاتصال
	bool userStop_ = false;
	bool reconnecting_ = false;
	int reconnectAttempt_ = 0;

	QPixmap bg_;
	QPixmap bgScaled_;
	QSize bgScaledFor_;
};
