#include "playlink-dock.hpp"
#include "config.h"

#include <obs-module.h>
#include <obs-frontend-api.h>

#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QTimer>
#include <QFileInfo>
#include <QPainter>
#include <QPaintEvent>
#include <QRegularExpression>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

// ===== ألوان الواجهة (عدّلها هنا بسهولة) =====
static const char *COL_LIVE_TEXT = "#ff3b3b"; // نص "البث مباشر الآن" - أحمر
static const char *COL_LIVE_DOT = "#00e676";  // العلامة بجانبه - أخضر
static const char *COL_IDLE_TEXT = "#ffffff";
static const char *COL_IDLE_DOT = "#9e9e9e";
static const char *COL_WAIT = "#ffca28";
static const char *COL_SPEED_OK = "#00e676";
static const char *COL_SPEED_IDLE = "#b0bec5";
// إظهار مؤشر سرعة الرفع؟ (false = مخفي، true = ظاهر)
static const bool SHOW_SPEED = false;
// شفافية الطبقة السوداء فوق الخلفية (0 = بدون، 255 = أسود كامل)
static const int BG_OVERLAY_ALPHA = 110;

static QString ffmpegPath()
{
	char *p = obs_module_file("ffmpeg.exe");
	QString s = p ? QString::fromUtf8(p) : QString();
	bfree(p);
	return s;
}

PlayLinkDock::PlayLinkDock(QWidget *parent) : QWidget(parent)
{
	bg_.load(":/playlink/background.png");

	setStyleSheet(R"(
		QLabel { background: transparent; }
		#statusLabel { font-size: 15px; font-weight: bold; }
		#speedLabel {
			font-family: Consolas, monospace; font-size: 13px; font-weight: bold;
			background: rgba(35, 39, 46, 190);
			border: 1px solid #323842; border-radius: 6px; padding: 8px;
		}
		QPushButton {
			color: white; border: none; border-radius: 6px;
			padding: 10px; font-weight: bold; font-size: 13px;
		}
		#startBtn { background: #28a745; }
		#startBtn:disabled { background: #2e5939; color: #8aa; }
		#stopBtn { background: #dc3545; }
		#stopBtn:disabled { background: #6c343a; color: #a88; }
	)");

	auto *lay = new QVBoxLayout(this);
	lay->setContentsMargins(12, 12, 12, 12);
	lay->setSpacing(10);

	statusLabel_ = new QLabel(this);
	statusLabel_->setObjectName("statusLabel");
	statusLabel_->setTextFormat(Qt::RichText);
	statusLabel_->setAlignment(Qt::AlignCenter);

	speedLabel_ = new QLabel(this);
	speedLabel_->setObjectName("speedLabel");
	speedLabel_->setAlignment(Qt::AlignCenter);
	speedLabel_->setVisible(SHOW_SPEED);

	startBtn_ = new QPushButton(QString::fromUtf8("▶ تشغيل البث"), this);
	startBtn_->setObjectName("startBtn");
	startBtn_->setCursor(Qt::PointingHandCursor);
	stopBtn_ = new QPushButton(QString::fromUtf8("■ إيقاف البث"), this);
	stopBtn_->setObjectName("stopBtn");
	stopBtn_->setCursor(Qt::PointingHandCursor);
	stopBtn_->setEnabled(false);

	auto *row = new QHBoxLayout();
	row->addWidget(startBtn_);
	row->addWidget(stopBtn_);

	lay->addWidget(statusLabel_);
	lay->addWidget(speedLabel_);
	lay->addLayout(row);
	lay->addStretch();

	setStatus(QString::fromUtf8("الحالة: جاهز"), COL_IDLE_TEXT, COL_IDLE_DOT);
	setSpeed(QString::fromUtf8("سرعة الرفع: 0.0 kbits/s"), COL_SPEED_IDLE);

	connect(startBtn_, &QPushButton::clicked, this, &PlayLinkDock::startBroadcast);
	connect(stopBtn_, &QPushButton::clicked, this, &PlayLinkDock::stopBroadcast);
}

PlayLinkDock::~PlayLinkDock()
{
	if (relay_) {
		relay_->disconnect(this);
		relay_->kill();
		relay_->waitForFinished(1000);
	}
}

// رسم الخلفية الخاصة
void PlayLinkDock::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	if (!bg_.isNull()) {
		if (bgScaledFor_ != size()) {
			bgScaled_ = bg_.scaled(size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
			bgScaledFor_ = size();
		}
		const int x = (width() - bgScaled_.width()) / 2;
		const int y = (height() - bgScaled_.height()) / 2;
		p.drawPixmap(x, y, bgScaled_);
	} else {
		p.fillRect(rect(), QColor("#181a1f"));
	}
	p.fillRect(rect(), QColor(0, 0, 0, BG_OVERLAY_ALPHA));
}

// نص بلون + نقطة بلون مختلف بجانبه
void PlayLinkDock::setStatus(const QString &text, const QString &textColor, const QString &dotColor)
{
	statusLabel_->setText(QString("<span style=\"color:%1;\">%2</span> <span style=\"color:%3; font-size:20px;\">●</span>")
				      .arg(textColor, text.toHtmlEscaped(), dotColor));
}

void PlayLinkDock::setSpeed(const QString &text, const QString &color)
{
	speedLabel_->setText(text);
	speedLabel_->setStyleSheet(QString("color:%1;").arg(color));
}

// OBS يعرض الخدمة كـ "Custom" / RTMP على 127.0.0.1 فقط
void PlayLinkDock::setLocalRtmpService()
{
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "server", "rtmp://127.0.0.1:" PL_LOCAL_PORT "/app");
	obs_data_set_string(s, "key", PL_LOCAL_KEY);
	obs_service_t *svc = obs_service_create("rtmp_custom", "PlayLink", s, nullptr);
	obs_frontend_set_streaming_service(svc);
	obs_frontend_save_streaming_service();
	obs_service_release(svc);
	obs_data_release(s);
}

void PlayLinkDock::startBroadcast()
{
	if (running_)
		return;
	if (obs_frontend_streaming_active()) {
		QMessageBox::warning(this, "PlayLink",
				     QString::fromUtf8("البث يعمل حالياً في OBS. أوقفه أولاً."));
		return;
	}

	const QString ff = ffmpegPath();
	if (ff.isEmpty() || !QFileInfo::exists(ff)) {
		QMessageBox::critical(this, "PlayLink", QString::fromUtf8("ffmpeg.exe غير موجود داخل مجلد الإضافة."));
		return;
	}

	setLocalRtmpService();

	const QString srt = QString("srt://%1:%2?streamid=%3&latency=%4&mode=caller")
				    .arg(PL_SERVER_IP, PL_SERVER_PORT, PL_STREAM_KEY)
				    .arg(PL_LATENCY_MS * 1000);

	QStringList args;
	args << "-listen" << "1"
	     << "-i" << QString("rtmp://127.0.0.1:%1/app/%2").arg(PL_LOCAL_PORT, PL_LOCAL_KEY)
	     << "-c" << "copy"
	     << "-f" << "mpegts" << srt;

	relay_ = new QProcess(this);
	relay_->setProcessChannelMode(QProcess::SeparateChannels);
#ifdef Q_OS_WIN
	relay_->setCreateProcessArgumentsModifier(
		[](QProcess::CreateProcessArguments *a) { a->flags |= CREATE_NO_WINDOW; });
#endif
	connect(relay_, &QProcess::readyReadStandardError, this, &PlayLinkDock::readStats);
	connect(relay_, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
		&PlayLinkDock::onRelayFinished);
	relay_->start(ff, args);

	running_ = true;
	setUiRunning(true);
	setStatus(QString::fromUtf8("الحالة: جاري الاتصال..."), COL_WAIT, COL_WAIT);

	// مهلة ليبدأ FFmpeg بالاستماع قبل أن يبدأ OBS الإرسال
	QTimer::singleShot(1500, this, &PlayLinkDock::startObsStream);
}

void PlayLinkDock::startObsStream()
{
	if (!running_)
		return;
	obs_frontend_streaming_start();
	setStatus(QString::fromUtf8("الحالة: البث مباشر الآن"), COL_LIVE_TEXT, COL_LIVE_DOT);
	setSpeed(QString::fromUtf8("سرعة الرفع: جاري القياس..."), COL_WAIT);
}

void PlayLinkDock::readStats()
{
	if (!relay_)
		return;
	statsBuf_ += QString::fromUtf8(relay_->readAllStandardError());
	if (statsBuf_.size() > 4096)
		statsBuf_ = statsBuf_.right(2048);

	static const QRegularExpression re(R"(bitrate=\s*([\d\.]+kbits/s))");
	QString last;
	auto it = re.globalMatch(statsBuf_);
	while (it.hasNext())
		last = it.next().captured(1);
	if (!last.isEmpty())
		setSpeed(QString::fromUtf8("سرعة الرفع: ") + last, COL_SPEED_OK);
}

void PlayLinkDock::onRelayFinished(int, QProcess::ExitStatus)
{
	if (running_)
		stopBroadcast();
}

void PlayLinkDock::onObsStreamingStopped()
{
	if (running_)
		stopBroadcast();
}

void PlayLinkDock::stopBroadcast()
{
	running_ = false;

	if (obs_frontend_streaming_active())
		obs_frontend_streaming_stop();

	if (relay_) {
		relay_->disconnect(this);
		relay_->kill(); // terminate() لا يعمل مع برامج الكونسول على ويندوز
		relay_->waitForFinished(1000);
		relay_->deleteLater();
		relay_ = nullptr;
	}
	statsBuf_.clear();

	setStatus(QString::fromUtf8("الحالة: البث متوقف"), COL_IDLE_TEXT, COL_IDLE_DOT);
	setSpeed(QString::fromUtf8("سرعة الرفع: 0.0 kbits/s"), COL_SPEED_IDLE);
	setUiRunning(false);
}

void PlayLinkDock::setUiRunning(bool r)
{
	startBtn_->setEnabled(!r);
	stopBtn_->setEnabled(r);
}
