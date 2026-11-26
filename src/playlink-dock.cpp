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
#include <QRegularExpression>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

static QString ffmpegPath()
{
	char *p = obs_module_file("ffmpeg.exe");
	QString s = p ? QString::fromUtf8(p) : QString();
	bfree(p);
	return s;
}

PlayLinkDock::PlayLinkDock(QWidget *parent) : QWidget(parent)
{
	auto *lay = new QVBoxLayout(this);

	statusLabel_ = new QLabel(QString::fromUtf8("الحالة: جاهز ⚪"), this);
	statusLabel_->setAlignment(Qt::AlignCenter);
	speedLabel_ = new QLabel(QString::fromUtf8("سرعة الرفع: 0.0 kbits/s"), this);
	speedLabel_->setAlignment(Qt::AlignCenter);

	startBtn_ = new QPushButton(QString::fromUtf8("▶ تشغيل البث"), this);
	stopBtn_ = new QPushButton(QString::fromUtf8("■ إيقاف البث"), this);
	stopBtn_->setEnabled(false);

	auto *row = new QHBoxLayout();
	row->addWidget(startBtn_);
	row->addWidget(stopBtn_);

	lay->addWidget(statusLabel_);
	lay->addWidget(speedLabel_);
	lay->addLayout(row);
	lay->addStretch();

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
	statusLabel_->setText(QString::fromUtf8("الحالة: جاري الاتصال..."));

	// مهلة ليبدأ FFmpeg بالاستماع قبل أن يبدأ OBS الإرسال
	QTimer::singleShot(1500, this, &PlayLinkDock::startObsStream);
}

void PlayLinkDock::startObsStream()
{
	if (!running_)
		return;
	obs_frontend_streaming_start();
	statusLabel_->setText(QString::fromUtf8("الحالة: البث مباشر الآن 🔴"));
	speedLabel_->setText(QString::fromUtf8("سرعة الرفع: جاري القياس..."));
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
		speedLabel_->setText(QString::fromUtf8("سرعة الرفع: ") + last);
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

	statusLabel_->setText(QString::fromUtf8("الحالة: البث متوقف ⚪"));
	speedLabel_->setText(QString::fromUtf8("سرعة الرفع: 0.0 kbits/s"));
	setUiRunning(false);
}

void PlayLinkDock::setUiRunning(bool r)
{
	startBtn_->setEnabled(!r);
	stopBtn_->setEnabled(r);
}
