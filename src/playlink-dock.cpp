#include "playlink-dock.hpp"

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/config-file.h>
#include <util/bmem.h>
#include <util/base.h>
#include <util/platform.h>
#include <obs-config.h>

#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPainter>
#include <QPaintEvent>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QMetaObject>
#include <QTimer>
#include <QColor>
#include <QTextEdit>
#include <QTextDocument>
#include <QDateTime>
#include <QSystemTrayIcon>
#include <QApplication>
#include <QPolygonF>
#include <QFont>

#include <cstring>

// ===== ألوان الواجهة =====
static const char *COL_LIVE_TEXT = "#ff3b3b"; // نص "البث مباشر الآن" - أحمر
static const char *COL_LIVE_DOT = "#00e676";  // العلامة بجانبه - أخضر
static const char *COL_IDLE_TEXT = "#ffffff";
static const char *COL_IDLE_DOT = "#9e9e9e";
static const char *COL_WAIT = "#ffca28";
static const int BG_OVERLAY_ALPHA = 110;
// إظهار معدل الرفع (kb/s) بجانب مؤشر الإشارة؟
static const bool SHOW_BITRATE = true;
static const int STATS_INTERVAL_MS = 1000;
// حدود تقييم الاتصال
static const int WARMUP_SEC = 6;         // تجاهل أول ثواني البث
static const double RATIO_WARN = 0.85;   // أقل من 85% من البت ريت المطلوب = متوسط (أصفر)
static const double RATIO_BAD = 0.60;    // أقل من 60% = سيئ (أحمر)
static const double DROP_WARN_PCT = 1.0; // إطارات مفقودة % خلال آخر ثانية
static const double DROP_BAD_PCT = 5.0;

// ===== إعدادات نظام التنبيه والمراقبة =====
static const int WINDOW_SEC = 5;             // نافذة حساب نسبة الفقد (آخر 5 ثوانٍ بدل ثانية واحدة)
static const int ALERT_ENTER_TICKS = 2;      // عدد الثواني السيئة المتتالية قبل ظهور الإنذار
static const int ALERT_EXIT_TICKS = 5;       // عدد الثواني الجيدة المتتالية قبل اختفائه
static const int ALERT_COOLDOWN_MS = 30000;  // أقل فترة بين صوتين/إشعارين
static const bool AUTO_RECONNECT = true;     // إعادة الاتصال تلقائياً عند الانقطاع
static const int RECONNECT_MAX = 10;         // أقصى عدد محاولات
static const int RECONNECT_MAX_DELAY_SEC = 30;
static const int RECONNECT_STABLE_SEC = 30;  // إن بقي الاتصال هذه المدة تُصفَّر المحاولات
static const int GRAPH_N = 60;               // عدد الثواني في الرسم البياني
static const char *COL_OK = "#00e676";
static const char *COL_ERR = "#ff5252";
static const char *COL_INFO = "#cfd8dc";

static inline QString ar(const char *s)
{
	return QString::fromUtf8(s);
}

// ===================== مؤشر جودة الاتصال (مثل شريط حالة OBS) =====================
class SignalBars : public QWidget {
public:
	explicit SignalBars(QWidget *parent = nullptr) : QWidget(parent) { setFixedSize(26, 18); }
	void setState(int lit, const QColor &color)
	{
		lit_ = lit;
		color_ = color;
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		const int n = 5, w = 3, gap = 2;
		for (int i = 0; i < n; ++i) {
			const int h = 4 + i * 3;
			const QColor c = (i < lit_) ? color_ : QColor(255, 255, 255, 70);
			p.fillRect(i * (w + gap), height() - h, w, h, c);
		}
	}

private:
	int lit_ = 0;
	QColor color_;
};

// ===================== رسم بياني حي: البت ريت + الإطارات المفقودة (آخر 60 ثانية) =====================
class LinkGraph : public QWidget {
public:
	explicit LinkGraph(QWidget *parent = nullptr) : QWidget(parent) { setFixedHeight(72); }

	void push(double kbps, int dropped)
	{
		kbps_.append(kbps);
		drops_.append(dropped);
		while (kbps_.size() > GRAPH_N) {
			kbps_.removeFirst();
			drops_.removeFirst();
		}
		update();
	}
	void setTarget(double t)
	{
		target_ = t;
		update();
	}
	void clear()
	{
		kbps_.clear();
		drops_.clear();
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		const QRectF r = QRectF(rect()).adjusted(0, 0, -1, -1);
		p.fillRect(r, QColor(0, 0, 0, 90));
		p.setPen(QColor(255, 255, 255, 40));
		p.drawRect(r);
		if (kbps_.isEmpty())
			return;

		double maxV = qMax(target_ * 1.25, 1.0);
		for (double v : kbps_)
			maxV = qMax(maxV, v * 1.1);

		const int c = kbps_.size();
		const double step = r.width() / double(GRAPH_N - 1);
		auto X = [&](int i) { return r.right() - (c - 1 - i) * step; };
		auto Y = [&](double v) { return r.bottom() - 2 - (v / maxV) * (r.height() - 6); };

		// أعمدة حمراء = إطارات مفقودة في تلك الثانية
		for (int i = 0; i < c; ++i) {
			if (drops_[i] <= 0)
				continue;
			const double h = 6 + qMin(drops_[i], 10) * (r.height() * 0.5 - 6) / 10.0;
			p.fillRect(QRectF(X(i) - step * 0.35, r.bottom() - h, step * 0.7, h), QColor(255, 82, 82, 210));
		}

		// خط البت ريت المطلوب
		if (target_ > 0) {
			QPen pen(QColor(255, 255, 255, 120));
			pen.setStyle(Qt::DashLine);
			p.setPen(pen);
			p.drawLine(QPointF(r.left(), Y(target_)), QPointF(r.right(), Y(target_)));
		}

		// خط البت ريت الفعلي
		QPen lp(QColor("#4fc3f7"));
		lp.setWidthF(1.6);
		p.setPen(lp);
		QPolygonF poly;
		for (int i = 0; i < c; ++i)
			poly << QPointF(X(i), Y(kbps_[i]));
		p.drawPolyline(poly);

		QFont f = font();
		f.setPixelSize(10);
		p.setFont(f);
		p.setPen(QColor(255, 255, 255, 130));
		p.drawText(QRectF(r.left() + 4, r.top() + 2, r.width() - 8, 12), Qt::AlignLeft, QString("%1 kb/s").arg((int)maxV));
		p.drawText(QRectF(r.left() + 4, r.top() + 2, r.width() - 8, 12), Qt::AlignRight, "60s");
	}

private:
	QList<double> kbps_;
	QList<int> drops_;
	double target_ = 0;
};

// ===================== قراءة بيانات السيرفر من ملف خارجي =====================
struct ServerCfg {
	QString ip, port, key;
	int latencyMs = 2750;
};

static bool loadServerConfig(ServerCfg &c, QString &err)
{
	char *path = obs_module_file("server.json");
	if (!path) {
		err = "server.json not found";
		return false;
	}
	obs_data_t *d = obs_data_create_from_json_file(path);
	bfree(path);
	if (!d) {
		err = "server.json invalid";
		return false;
	}
	c.ip = QString::fromUtf8(obs_data_get_string(d, "ip"));
	c.port = QString::fromUtf8(obs_data_get_string(d, "port"));
	if (c.port.isEmpty())
		c.port = QString::number((int)obs_data_get_int(d, "port"));
	c.key = QString::fromUtf8(obs_data_get_string(d, "key"));
	const int lat = (int)obs_data_get_int(d, "latency_ms");
	if (lat > 0)
		c.latencyMs = lat;
	obs_data_release(d);

	if (c.ip.isEmpty() || c.key.isEmpty()) {
		err = "server.json incomplete";
		return false;
	}
	return true;
}

// ===================== أخذ إعدادات البث من OBS =====================
static bool encoderAvailable(const QString &id)
{
	const QByteArray b = id.toUtf8();
	const char *t = nullptr;
	for (size_t i = 0; obs_enum_encoder_types(i, &t); ++i)
		if (t && std::strcmp(t, b.constData()) == 0)
			return true;
	return false;
}

static QString firstAvailable(const QStringList &ids)
{
	for (const QString &id : ids)
		if (encoderAvailable(id))
			return id;
	return QString();
}

static QString resolveVideoEncoder(const QString &name)
{
	if (!name.isEmpty() && encoderAvailable(name))
		return name;

	QString r;
	if (name == "qsv")
		r = firstAvailable({"obs_qsv11_v2", "obs_qsv11"});
	else if (name == "nvenc")
		r = firstAvailable({"obs_nvenc_h264_tex", "jim_nvenc", "ffmpeg_nvenc"});
	else if (name == "amd")
		r = firstAvailable({"h264_texture_amf"});
	if (r.isEmpty())
		r = "obs_x264";
	return r;
}

// مجلد البروفايل الحالي (لقراءة streamEncoder.json في الوضع المتقدم)
static QString currentProfileDir()
{
	QString baseDir;
	if (char *bp = os_get_config_path_ptr("obs-studio/basic/profiles")) {
		baseDir = QString::fromUtf8(bp);
		bfree(bp);
	} else {
		baseDir = qEnvironmentVariable("APPDATA") + "/obs-studio/basic/profiles";
	}
	QDir base(baseDir);

	// 1) الطريقة الأدق: اسم مجلد البروفايل المحفوظ في إعدادات OBS نفسها
#if defined(LIBOBS_API_MAJOR_VER) && LIBOBS_API_MAJOR_VER >= 31
	config_t *g = obs_frontend_get_user_config();
#else
	config_t *g = obs_frontend_get_global_config();
#endif
	if (g) {
		const QString d = QString::fromUtf8(config_get_string(g, "Basic", "ProfileDir"));
		if (!d.isEmpty() && base.exists(d))
			return base.filePath(d);
	}

	// 2) احتياط: البحث بالاسم داخل basic.ini
	char *n = obs_frontend_get_current_profile();
	const QString name = QString::fromUtf8(n);
	bfree(n);

	const auto dirs = base.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
	for (const QFileInfo &fi : dirs) {
		QSettings ini(fi.filePath() + "/basic.ini", QSettings::IniFormat);
		if (ini.value("General/Name").toString() == name)
			return fi.filePath();
	}
	// 3) احتياط أخير: اسم المجلد = اسم البروفايل
	if (base.exists(name))
		return base.filePath(name);
	return QString();
}

// ===================== الواجهة =====================
PlayLinkDock::PlayLinkDock(QWidget *parent) : QWidget(parent)
{
	bg_.load(":/playlink/background.png");

	setStyleSheet(R"(
		QLabel { background: transparent; }
		#statusLabel { font-size: 15px; font-weight: bold; }
		#timeLabel, #bitrateLabel {
			font-family: Consolas, monospace; font-size: 13px; font-weight: bold; color: #cfd8dc;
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

	alert_ = new QLabel(this);
	alert_->setObjectName("alertLabel");
	alert_->setWordWrap(true);
	alert_->setAlignment(Qt::AlignCenter);
	alert_->setVisible(false);

	lay->addWidget(statusLabel_);
	lay->addLayout(row);
	lay->addWidget(alert_);

	// مؤشر الاتصال + مدة البث (+ المعدل اختيارياً)
	auto *stats = new QHBoxLayout();
	bars_ = new SignalBars(this);
	timeLabel_ = new QLabel("00:00:00", this);
	timeLabel_->setObjectName("timeLabel");
	bitrateLabel_ = new QLabel(this);
	bitrateLabel_->setObjectName("bitrateLabel");
	bitrateLabel_->setVisible(SHOW_BITRATE);
	stats->addStretch();
	stats->addWidget(bars_);
	stats->addWidget(timeLabel_);
	stats->addWidget(bitrateLabel_);

	muteBtn_ = new QPushButton(ar("🔔"), this);
	muteBtn_->setCheckable(true);
	muteBtn_->setCursor(Qt::PointingHandCursor);
	muteBtn_->setToolTip(ar("كتم صوت التنبيه"));
	muteBtn_->setStyleSheet("QPushButton { background: rgba(255,255,255,35); padding: 2px 8px; font-size: 13px; }"
				"QPushButton:checked { background: rgba(255,82,82,120); }");
	connect(muteBtn_, &QPushButton::toggled, this, [this](bool m) { muteBtn_->setText(ar(m ? "🔕" : "🔔")); });
	stats->addWidget(muteBtn_);
	stats->addStretch();
	lay->addLayout(stats);

	graph_ = new LinkGraph(this);
	lay->addWidget(graph_);

	counters_ = new QLabel(this);
	counters_->setAlignment(Qt::AlignCenter);
	counters_->setStyleSheet("color:#b0bec5; font-size:11px;");
	lay->addWidget(counters_);

	log_ = new QTextEdit(this);
	log_->setReadOnly(true);
	log_->document()->setMaximumBlockCount(200);
	log_->setMinimumHeight(70);
	log_->setStyleSheet("QTextEdit { background: rgba(0,0,0,90); border: 1px solid rgba(255,255,255,30);"
			    "border-radius: 4px; font-size: 11px; color: #cfd8dc; }");
	lay->addWidget(log_, 1);

	statsTimer_ = new QTimer(this);
	statsTimer_->setInterval(STATS_INTERVAL_MS);
	connect(statsTimer_, &QTimer::timeout, this, &PlayLinkDock::updateStats);

	reconnectTimer_ = new QTimer(this);
	reconnectTimer_->setSingleShot(true);
	connect(reconnectTimer_, &QTimer::timeout, this, &PlayLinkDock::onReconnectTimer);

	blinkTimer_ = new QTimer(this);
	blinkTimer_->setInterval(500);
	connect(blinkTimer_, &QTimer::timeout, this, &PlayLinkDock::onBlink);

	resetStats();
	updateCounters();

	setStatus(QString::fromUtf8("الحالة: جاهز"), COL_IDLE_TEXT, COL_IDLE_DOT);

	connect(startBtn_, &QPushButton::clicked, this, &PlayLinkDock::startBroadcast);
	connect(stopBtn_, &QPushButton::clicked, this, &PlayLinkDock::stopBroadcast);
}

PlayLinkDock::~PlayLinkDock()
{
	shutdown();
}

void PlayLinkDock::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	if (!bg_.isNull()) {
		if (bgScaledFor_ != size()) {
			bgScaled_ = bg_.scaled(size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
			bgScaledFor_ = size();
		}
		p.drawPixmap((width() - bgScaled_.width()) / 2, (height() - bgScaled_.height()) / 2, bgScaled_);
	} else {
		p.fillRect(rect(), QColor("#181a1f"));
	}
	p.fillRect(rect(), QColor(0, 0, 0, BG_OVERLAY_ALPHA));
}

void PlayLinkDock::setStatus(const QString &text, const QString &textColor, const QString &dotColor)
{
	statusLabel_->setText(
		QString("<span style=\"color:%1;\">%2</span> <span style=\"color:%3; font-size:20px;\">●</span>")
			.arg(textColor, text.toHtmlEscaped(), dotColor));
}

void PlayLinkDock::setUiRunning(bool r)
{
	startBtn_->setEnabled(!r);
	stopBtn_->setEnabled(r);
}

// ===================== إنشاء مخرج SRT مستقل (مثل Multi Output) =====================
bool PlayLinkDock::createOutput(QString &err)
{
	ServerCfg sc;
	if (!loadServerConfig(sc, err))
		return false;

	config_t *cfg = obs_frontend_get_profile_config();
	if (!cfg) {
		err = "no profile config";
		return false;
	}

	const QString mode = QString::fromUtf8(config_get_string(cfg, "Output", "Mode"));
	const bool adv = (mode == "Advanced");

	QString vid;
	QString aid = "ffmpeg_aac";
	int abit = 160;
	int track = 0;
	obs_data_t *vs = nullptr;

	if (!adv) {
		vid = resolveVideoEncoder(QString::fromUtf8(config_get_string(cfg, "SimpleOutput", "StreamEncoder")));
		int vbit = (int)config_get_uint(cfg, "SimpleOutput", "VBitrate");
		abit = (int)config_get_uint(cfg, "SimpleOutput", "ABitrate");
		if (vbit <= 0)
			vbit = 2500;

		vs = obs_data_create();
		obs_data_set_int(vs, "bitrate", vbit);
		obs_data_set_string(vs, "rate_control", "CBR");
		obs_data_set_int(vs, "keyint_sec", 2);
		const bool useAdv = config_get_bool(cfg, "SimpleOutput", "UseAdvanced");
		const QString prof = QString::fromUtf8(config_get_string(cfg, "SimpleOutput", "Profile"));
		const QString custom = QString::fromUtf8(config_get_string(cfg, "SimpleOutput", "x264Settings"));
		if (vid == "obs_x264") {
			QString preset = QString::fromUtf8(config_get_string(cfg, "SimpleOutput", "Preset"));
			if (preset.isEmpty())
				preset = "veryfast";
			obs_data_set_string(vs, "preset", preset.toUtf8().constData());
			if (useAdv && !prof.isEmpty())
				obs_data_set_string(vs, "profile", prof.toUtf8().constData());
			if (useAdv && !custom.isEmpty())
				obs_data_set_string(vs, "x264opts", custom.toUtf8().constData());
		} else if (vid.contains("nvenc")) {
			const QString pr = QString::fromUtf8(config_get_string(cfg, "SimpleOutput", "NVENCPreset2"));
			if (!pr.isEmpty())
				obs_data_set_string(vs, "preset2", pr.toUtf8().constData());
			if (useAdv && !prof.isEmpty())
				obs_data_set_string(vs, "profile", prof.toUtf8().constData());
		} else if (vid.contains("qsv")) {
			const QString pr = QString::fromUtf8(config_get_string(cfg, "SimpleOutput", "QSVPreset"));
			if (!pr.isEmpty())
				obs_data_set_string(vs, "target_usage", pr.toUtf8().constData());
		} else if (vid.contains("amf")) {
			const QString pr = QString::fromUtf8(config_get_string(cfg, "SimpleOutput", "AMDPreset"));
			if (!pr.isEmpty())
				obs_data_set_string(vs, "preset", pr.toUtf8().constData());
		}
	} else {
		vid = resolveVideoEncoder(QString::fromUtf8(config_get_string(cfg, "AdvOut", "Encoder")));
		const QString dir = currentProfileDir();
		if (!dir.isEmpty())
			vs = obs_data_create_from_json_file((dir + "/streamEncoder.json").toUtf8().constData());
		blog(LOG_INFO, "[PlayLink] advanced mode: profileDir='%s' streamEncoder.json=%s",
		     dir.toUtf8().constData(), vs ? "loaded" : "NOT FOUND (using defaults)");
		if (!vs) {
			vs = obs_data_create();
			obs_data_set_int(vs, "bitrate", 2500);
			obs_data_set_string(vs, "rate_control", "CBR");
			obs_data_set_int(vs, "keyint_sec", 2);
		}

		track = (int)config_get_int(cfg, "AdvOut", "TrackIndex") - 1;
		if (track < 0 || track > 5)
			track = 0;
		const QByteArray key = QString("Track%1Bitrate").arg(track + 1).toUtf8();
		abit = (int)config_get_uint(cfg, "AdvOut", key.constData());

		const QString a = QString::fromUtf8(config_get_string(cfg, "AdvOut", "AudioEncoder"));
		if (!a.isEmpty() && encoderAvailable(a))
			aid = a;
	}
	if (abit <= 0)
		abit = 160;

	// الخدمة تبقى في الذاكرة فقط ولا تُحفظ في إعدادات OBS
	const QString url = QString("srt://%1:%2?streamid=%3&latency=%4&mode=caller")
				    .arg(sc.ip, sc.port, sc.key)
				    .arg(sc.latencyMs * 1000);
	obs_data_t *ss = obs_data_create();
	obs_data_set_string(ss, "server", url.toUtf8().constData());
	obs_data_set_string(ss, "key", "");
	service_ = obs_service_create("rtmp_custom", "playlink_service", ss, nullptr);
	obs_data_release(ss);

	const char *type = service_ ? obs_service_get_preferred_output_type(service_) : nullptr;
	if (!type)
		type = "ffmpeg_mpegts_muxer";

	venc_ = obs_video_encoder_create(vid.toUtf8().constData(), "playlink_video", vs, nullptr);
	obs_data_release(vs);

	// الإعدادات الفعلية للمرمّز (بعد دمج القيم الافتراضية) + البت ريت المستهدف
	targetKbps_ = 0;
	if (venc_) {
		obs_data_t *eff = obs_encoder_get_settings(venc_);
		const int vb = (int)obs_data_get_int(eff, "bitrate");
		const QString rc = QString::fromUtf8(obs_data_get_string(eff, "rate_control")).toUpper();
		blog(LOG_INFO, "[PlayLink] encoder=%s bitrate=%d rate_control=%s audio=%s abitrate=%d",
		     vid.toUtf8().constData(), vb, rc.toUtf8().constData(), aid.toUtf8().constData(), abit);
		if (rc == "CBR")
			targetKbps_ = vb + abit;
		obs_data_release(eff);
	}

	obs_data_t *as = obs_data_create();
	obs_data_set_int(as, "bitrate", abit);
	aenc_ = obs_audio_encoder_create(aid.toUtf8().constData(), "playlink_audio", as, (size_t)track, nullptr);
	obs_data_release(as);

	output_ = obs_output_create(type, "playlink_output", nullptr, nullptr);

	if (!service_ || !venc_ || !aenc_ || !output_) {
		err = "failed to create output";
		destroyOutput();
		return false;
	}

	// الدقة و FPS تؤخذ تلقائياً من فيديو OBS الرئيسي (Settings > Video)
	obs_encoder_set_video(venc_, obs_get_video());
	obs_encoder_set_audio(aenc_, obs_get_audio());

	obs_output_set_service(output_, service_);
	obs_output_set_video_encoder(output_, venc_);
	obs_output_set_audio_encoder(output_, aenc_, 0);

	signal_handler_t *sh = obs_output_get_signal_handler(output_);
	signal_handler_connect(sh, "start", sigStart, this);
	signal_handler_connect(sh, "stop", sigStop, this);
	return true;
}

void PlayLinkDock::destroyOutput()
{
	if (output_) {
		signal_handler_t *sh = obs_output_get_signal_handler(output_);
		signal_handler_disconnect(sh, "start", sigStart, this);
		signal_handler_disconnect(sh, "stop", sigStop, this);
		obs_output_release(output_);
		output_ = nullptr;
	}
	if (venc_) {
		obs_encoder_release(venc_);
		venc_ = nullptr;
	}
	if (aenc_) {
		obs_encoder_release(aenc_);
		aenc_ = nullptr;
	}
	if (service_) {
		obs_service_release(service_);
		service_ = nullptr;
	}
}

// ===== إشارات OBS (تأتي من خيط آخر، فنحوّلها لخيط الواجهة) =====
void PlayLinkDock::sigStart(void *param, calldata_t *)
{
	auto *self = static_cast<PlayLinkDock *>(param);
	QMetaObject::invokeMethod(self, "onOutputStarted", Qt::QueuedConnection);
}

void PlayLinkDock::sigStop(void *param, calldata_t *cd)
{
	auto *self = static_cast<PlayLinkDock *>(param);
	const int code = (int)calldata_int(cd, "code");
	QMetaObject::invokeMethod(self, "onOutputStopped", Qt::QueuedConnection, Q_ARG(int, code));
}

static QString fmtDuration(int s)
{
	return QString("%1:%2:%3")
		.arg(s / 3600, 2, 10, QChar('0'))
		.arg((s / 60) % 60, 2, 10, QChar('0'))
		.arg(s % 60, 2, 10, QChar('0'));
}

// ===================== سجل الأحداث والبانر والتنبيهات =====================
void PlayLinkDock::logEvent(const QString &msg, const char *color)
{
	const QString t = QTime::currentTime().toString("HH:mm:ss");
	log_->append(QString("<span style=\"color:#78909c;\">%1</span>&nbsp; <span style=\"color:%2;\">%3</span>")
			     .arg(t, QString::fromLatin1(color), msg.toHtmlEscaped()));
}

void PlayLinkDock::applyBannerStyle()
{
	QString bg, fg;
	if (bannerLevel_ == 2) {
		bg = blinkOn_ ? "#d32f2f" : "#7f1d1d";
		fg = "#ffffff";
	} else {
		bg = "#ffca28";
		fg = "#222222";
	}
	alert_->setStyleSheet(QString("background:%1; color:%2; border-radius:6px; padding:6px;"
				      "font-weight:bold; font-size:12px;")
				      .arg(bg, fg));
}

void PlayLinkDock::setBanner(int level, const QString &text)
{
	const bool levelChanged = (bannerLevel_ != level);
	bannerLevel_ = level;
	alert_->setText(text);
	alert_->setVisible(true);
	if (levelChanged) {
		blinkOn_ = true;
		applyBannerStyle();
	}
	if (level == 2) {
		if (!blinkTimer_->isActive())
			blinkTimer_->start();
	} else {
		blinkTimer_->stop();
	}
}

void PlayLinkDock::hideBanner()
{
	bannerLevel_ = 0;
	if (blinkTimer_)
		blinkTimer_->stop();
	if (alert_)
		alert_->setVisible(false);
}

void PlayLinkDock::onBlink()
{
	blinkOn_ = !blinkOn_;
	applyBannerStyle();
}

// صوت + إشعار نظام (مع فترة تهدئة حتى لا يزعجك التنبيه)
void PlayLinkDock::notifyAlert(const QString &reason)
{
	if (lastAlert_.isValid() && lastAlert_.elapsed() < ALERT_COOLDOWN_MS)
		return;
	lastAlert_.start();

	if (!muteBtn_->isChecked())
		QApplication::beep();

	auto *tray = static_cast<QSystemTrayIcon *>(obs_frontend_get_system_tray());
	if (tray && QSystemTrayIcon::supportsMessages())
		tray->showMessage(QString::fromUtf8("PlayLink"), reason, QSystemTrayIcon::Warning, 6000);
}

void PlayLinkDock::updateBars()
{
	if (shownLevel_ == 2)
		bars_->setState(2, QColor(COL_ERR));
	else if (shownLevel_ == 1)
		bars_->setState(3, QColor(COL_WAIT));
	else
		bars_->setState(5, QColor(COL_OK));
}

void PlayLinkDock::updateCounters()
{
	int lastMin = 0;
	const int n = qMin(sampleCount_, kHist);
	for (int i = 0; i < n; ++i)
		lastMin += drpHist_[i];

	int longest = longestBadSec_;
	if (badClock_.isValid())
		longest = qMax(longest, (int)(badClock_.elapsed() / 1000));

	counters_->setText(ar("مفقود: %1  |  آخر دقيقة: %2  |  أطول سوء: %3ث  |  انقطاعات: %4")
				   .arg(sessionDropped_)
				   .arg(lastMin)
				   .arg(longest)
				   .arg(disconnects_));
}

// يحدّث المستوى المعروض مع تأخير (Hysteresis): دخول بعد tickين سيئين، خروج بعد 5 جيدة
void PlayLinkDock::applyLevel(int inst, const QString &reason)
{
	int next = shownLevel_;
	if (inst > shownLevel_) {
		downTicks_ = 0;
		if (++upTicks_ >= ALERT_ENTER_TICKS)
			next = inst;
	} else if (inst < shownLevel_) {
		upTicks_ = 0;
		if (++downTicks_ >= ALERT_EXIT_TICKS)
			next = inst;
	} else {
		upTicks_ = downTicks_ = 0;
	}

	if (!reason.isEmpty())
		lastReason_ = reason;

	if (next != shownLevel_) {
		const int prev = shownLevel_;
		shownLevel_ = next;
		upTicks_ = downTicks_ = 0;

		if (prev == 0) {
			badClock_.start();
			++badEvents_;
		}
		if (next == 0) {
			const int d = closeBadStretch();
			logEvent(ar("عاد الاتصال لوضعه الطبيعي (استمر السوء %1 ث)").arg(d), COL_OK);
		} else if (next == 1) {
			logEvent((prev == 0 ? ar("الاتصال غير مستقر — ") : ar("تحسّن جزئي — ")) + lastReason_, COL_WAIT);
		} else {
			logEvent(ar("جودة الاتصال سيئة — ") + lastReason_, COL_ERR);
			notifyAlert(lastReason_);
		}
	}

	if (shownLevel_ == 2)
		setBanner(2, ar("⚠ جودة الاتصال سيئة: ") + lastReason_);
	else if (shownLevel_ == 1)
		setBanner(1, ar("⚠ الاتصال غير مستقر: ") + lastReason_);
	else
		hideBanner();
	updateBars();
}

int PlayLinkDock::closeBadStretch()
{
	int d = 0;
	if (badClock_.isValid()) {
		d = (int)(badClock_.elapsed() / 1000);
		longestBadSec_ = qMax(longestBadSec_, d);
		badClock_.invalidate();
	}
	return d;
}

// ===================== الجلسة (من أول ضغطة تشغيل حتى الإيقاف النهائي) =====================
void PlayLinkDock::beginSession()
{
	sessionActive_ = true;
	sessionClock_.start();
	sessionDropped_ = 0;
	longestBadSec_ = 0;
	badEvents_ = 0;
	disconnects_ = 0;
	sampleCount_ = 0;
	for (int i = 0; i < kHist; ++i)
		totHist_[i] = drpHist_[i] = devHist_[i] = 0;
	shownLevel_ = 0;
	upTicks_ = downTicks_ = 0;
	badClock_.invalidate();
	lastReason_.clear();
	graph_->clear();
	log_->clear();
	hideBanner();
	updateCounters();

	// ملف CSV لتحليل الجلسة لاحقاً (داخل مجلد plugin_config/playlink/sessions)
	if (char *dir = obs_module_config_path("sessions")) {
		os_mkdirs(dir);
		const QString path = QString::fromUtf8(dir) + "/session-" +
				     QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + ".csv";
		bfree(dir);
		csv_.setFileName(path);
		if (csv_.open(QIODevice::WriteOnly | QIODevice::Text))
			csv_.write("elapsed_s,kbps,frames,dropped,congestion,device_lag,level\n");
	}
}

void PlayLinkDock::endSession()
{
	if (!sessionActive_)
		return;
	sessionActive_ = false;

	closeBadStretch();
	const int secs = (int)(sessionClock_.elapsed() / 1000);
	logEvent(ar("ملخص البث: المدة %1 | إطارات مفقودة %2 | فترات سوء %3 (أطولها %4ث) | انقطاعات %5")
			 .arg(fmtDuration(secs))
			 .arg(sessionDropped_)
			 .arg(badEvents_)
			 .arg(longestBadSec_)
			 .arg(disconnects_),
		 COL_INFO);
	blog(LOG_INFO, "[PlayLink] session: duration=%ds dropped=%d badEvents=%d longestBad=%ds disconnects=%d", secs,
	     sessionDropped_, badEvents_, longestBadSec_, disconnects_);

	if (csv_.isOpen())
		csv_.close();
	shownLevel_ = 0;
	hideBanner();
	updateCounters();
}

// ===================== التشغيل والإيقاف وإعادة الاتصال =====================
bool PlayLinkDock::connectNow()
{
	QString err;
	if (!createOutput(err)) {
		logEvent(ar("تعذّر إنشاء المخرج: ") + err, COL_ERR);
		return false;
	}
	if (!obs_output_start(output_)) {
		destroyOutput();
		logEvent(ar("تعذّر بدء البث"), COL_ERR);
		return false;
	}
	running_ = true;
	setUiRunning(true);
	setStatus(ar("الحالة: جاري الاتصال..."), COL_WAIT, COL_WAIT);
	return true;
}

void PlayLinkDock::startBroadcast()
{
	if (running_ || reconnecting_ || output_)
		return;

	userStop_ = false;
	wasReconnect_ = false;
	reconnectAttempt_ = 0;
	beginSession();

	if (!connectNow()) {
		setStatus(ar("الحالة: تعذّر بدء البث"), COL_WAIT, COL_IDLE_DOT);
		endSession();
	}
}

void PlayLinkDock::scheduleReconnect()
{
	if (reconnectAttempt_ >= RECONNECT_MAX) {
		logEvent(ar("توقفت محاولات إعادة الاتصال"), COL_ERR);
		reconnecting_ = false;
		setUiRunning(false);
		setStatus(ar("الحالة: انقطع الاتصال"), COL_WAIT, COL_IDLE_DOT);
		endSession();
		return;
	}

	++reconnectAttempt_;
	const int delay = qMin(RECONNECT_MAX_DELAY_SEC, 2 << (reconnectAttempt_ - 1)); // 2,4,8,16,30...
	reconnecting_ = true;
	setUiRunning(true); // زر الإيقاف يبقى فعالاً لإلغاء المحاولات
	setStatus(ar("الحالة: إعادة الاتصال خلال %1ث (محاولة %2/%3)")
			  .arg(delay)
			  .arg(reconnectAttempt_)
			  .arg(RECONNECT_MAX),
		  COL_WAIT, COL_WAIT);
	setBanner(2, ar("⚠ انقطع الاتصال — جاري إعادة المحاولة"));
	logEvent(ar("إعادة المحاولة خلال %1ث (%2/%3)").arg(delay).arg(reconnectAttempt_).arg(RECONNECT_MAX), COL_WAIT);
	reconnectTimer_->start(delay * 1000);
}

void PlayLinkDock::onReconnectTimer()
{
	reconnecting_ = false;
	if (userStop_ || !sessionActive_)
		return;
	wasReconnect_ = true;
	if (!connectNow())
		scheduleReconnect();
}

void PlayLinkDock::onOutputStarted()
{
	if (!running_)
		return;
	setStatus(ar("الحالة: البث مباشر الآن"), COL_LIVE_TEXT, COL_LIVE_DOT);

	logEvent(wasReconnect_ ? ar("تمت إعادة الاتصال بنجاح") : ar("تم الاتصال، البث مباشر"), COL_OK);
	wasReconnect_ = false;

	shownLevel_ = 0;
	upTicks_ = downTicks_ = 0;
	hideBanner();

	elapsed_.start();
	lastTickMs_ = 0;
	lastBytes_ = 0;
	lastTotal_ = 0;
	lastDropped_ = 0;
	histCount_ = 0;
	lastLagged_ = obs_get_lagged_frames();
	video_t *v = obs_get_video();
	lastSkipped_ = v ? video_output_get_skipped_frames(v) : 0;

	graph_->setTarget(targetKbps_);
	statsTimer_->start();
	updateStats();
}

void PlayLinkDock::resetStats()
{
	if (statsTimer_)
		statsTimer_->stop();
	timeLabel_->setText("00:00:00");
	bitrateLabel_->setText("");
	bars_->setState(0, QColor());
}

void PlayLinkDock::stopBroadcast()
{
	userStop_ = true;

	if (reconnecting_) { // نحن في انتظار إعادة المحاولة: ألغِها
		reconnectTimer_->stop();
		reconnecting_ = false;
		setUiRunning(false);
		setStatus(ar("الحالة: البث متوقف"), COL_IDLE_TEXT, COL_IDLE_DOT);
		endSession();
		return;
	}

	if (output_ && running_) {
		setStatus(ar("الحالة: جاري الإيقاف..."), COL_WAIT, COL_WAIT);
		obs_output_stop(output_); // التنظيف يتم عند وصول إشارة stop
	}
}

void PlayLinkDock::onOutputStopped(int code)
{
	const bool wasLive = statsTimer_->isActive();
	const int liveSec = wasLive ? (int)(elapsed_.elapsed() / 1000) : 0;

	resetStats();
	destroyOutput();
	running_ = false;
	closeBadStretch();
	shownLevel_ = 0;
	upTicks_ = downTicks_ = 0;

	// إيقاف عادي (من المستخدم أو خروج OBS) أو إيقاف نظيف
	if (userStop_ || code == 0 || !sessionActive_) {
		setUiRunning(false);
		hideBanner();
		if (code == 0)
			setStatus(ar("الحالة: البث متوقف"), COL_IDLE_TEXT, COL_IDLE_DOT);
		else
			setStatus(ar("الحالة: انقطع الاتصال"), COL_WAIT, COL_IDLE_DOT);
		endSession();
		return;
	}

	// انقطاع غير متوقع
	++disconnects_;
	logEvent(ar("انقطع الاتصال (رمز %1)").arg(code), COL_ERR);
	notifyAlert(ar("انقطع الاتصال بالسيرفر"));
	updateCounters();
	if (liveSec >= RECONNECT_STABLE_SEC)
		reconnectAttempt_ = 0; // كان مستقراً قبل الانقطاع، فابدأ العد من جديد

	if (AUTO_RECONNECT) {
		scheduleReconnect();
		return;
	}
	setUiRunning(false);
	setStatus(ar("الحالة: انقطع الاتصال"), COL_WAIT, COL_IDLE_DOT);
	endSession();
}

void PlayLinkDock::shutdown()
{
	userStop_ = true;
	reconnecting_ = false;
	if (reconnectTimer_)
		reconnectTimer_->stop();

	if (output_) {
		signal_handler_t *sh = obs_output_get_signal_handler(output_);
		signal_handler_disconnect(sh, "start", sigStart, this);
		signal_handler_disconnect(sh, "stop", sigStop, this);
		obs_output_force_stop(output_);
	}
	destroyOutput();
	running_ = false;
	if (statsTimer_)
		statsTimer_->stop();
	endSession();
}

// ===================== الإحصائيات (كل ثانية) =====================
void PlayLinkDock::updateStats()
{
	if (!output_ || !running_)
		return;

	const qint64 ms = elapsed_.elapsed();
	const int s = (int)(ms / 1000);
	timeLabel_->setText(fmtDuration(s));

	if (ms - lastTickMs_ < 300) // استدعاء مبكر جداً (مثل أول لحظة)
		return;

	// --- معدل الرفع الفعلي (متوسط آخر 4 ثواني لتنعيم القراءة) ---
	const uint64_t bytes = obs_output_get_total_bytes(output_);
	const qint64 dt = ms - lastTickMs_;
	double curKbps = 0;
	if (dt > 0 && bytes >= lastBytes_) {
		curKbps = (double)(bytes - lastBytes_) * 8.0 / (double)dt; // بت/مللي ثانية = kb/s
		kbpsHist_[histCount_ % 4] = curKbps;
		++histCount_;
	}
	lastBytes_ = bytes;
	lastTickMs_ = ms;

	const int n = histCount_ < 4 ? histCount_ : 4;
	double avg = 0;
	for (int i = 0; i < n; ++i)
		avg += kbpsHist_[i];
	if (n > 0)
		avg /= n;
	bitrateLabel_->setText(QString("%1 kb/s").arg((int)avg));

	// --- الإطارات المفقودة في هذه الثانية ---
	const int total = obs_output_get_total_frames(output_);
	const int dropped = obs_output_get_frames_dropped(output_);
	const int dTotal = qMax(0, total - lastTotal_);
	const int dDropped = qMax(0, dropped - lastDropped_);
	lastTotal_ = total;
	lastDropped_ = dropped;
	const float cong = obs_output_get_congestion(output_);

	// --- مشاكل الجهاز نفسه (تأخر الرندر / تخطي الترميز) لتمييزها عن الشبكة ---
	const uint32_t lagged = obs_get_lagged_frames();
	video_t *vid = obs_get_video();
	const uint32_t skipped = vid ? video_output_get_skipped_frames(vid) : 0;
	const int dDev = qMax(0, (int)(lagged - lastLagged_)) + qMax(0, (int)(skipped - lastSkipped_));
	lastLagged_ = lagged;
	lastSkipped_ = skipped;

	// --- تخزين العيّنة ثم حساب نافذة آخر WINDOW_SEC ثوانٍ ---
	const int idx = sampleCount_ % kHist;
	totHist_[idx] = dTotal;
	drpHist_[idx] = dDropped;
	devHist_[idx] = dDev;
	++sampleCount_;
	sessionDropped_ += dDropped;

	int wTot = 0, wDrp = 0, wDev = 0;
	const int wn = qMin(sampleCount_, WINDOW_SEC);
	for (int k = 1; k <= wn; ++k) {
		const int i = (sampleCount_ - k) % kHist;
		wTot += totHist_[i];
		wDrp += drpHist_[i];
		wDev += devHist_[i];
	}
	const double dropPct = wTot > 0 ? wDrp * 100.0 / wTot : 0.0;

	// --- المستوى اللحظي: 0 = ممتاز، 1 = متوسط، 2 = سيئ ---
	int level = 0;
	if (dropPct >= DROP_BAD_PCT || cong >= 0.5f)
		level = 2;
	else if (dropPct >= DROP_WARN_PCT || cong >= 0.2f)
		level = 1;

	bool stalled = false;
	double ratio = 0;
	if (s >= WARMUP_SEC && n >= 4) {
		if (avg < 5.0) { // لا يكاد يخرج شيء
			stalled = true;
			level = 2;
		} else if (targetKbps_ > 0) { // نزول البت ريت الفعلي عن المطلوب = الشبكة لا تستوعب البث
			ratio = avg / targetKbps_;
			if (ratio < RATIO_BAD)
				level = 2;
			else if (ratio < RATIO_WARN && level < 1)
				level = 1;
		}
	}

	// --- سبب المشكلة ---
	QString reason;
	if (level > 0) {
		if (stalled) {
			reason = ar("الإرسال متوقف تقريباً");
		} else if (wDev > 0) {
			reason = ar("الجهاز مثقل (تأخر الرندر/الترميز) وليس الشبكة، خفّض الإعدادات");
		} else {
			reason = ar("الشبكة لا تستوعب البث — فقد %1%").arg(dropPct, 0, 'f', 1);
			if (ratio > 0)
				reason += ar("، المعدل %1% من المطلوب").arg((int)(ratio * 100));
		}
	}

	// --- سجل الأحداث: كل ثانية فيها فقد إطارات ---
	if (dDropped > 0) {
		const double p = dTotal > 0 ? dDropped * 100.0 / dTotal : 0.0;
		logEvent(ar("فُقد %1 إطار (%2%)").arg(dDropped).arg(p, 0, 'f', 1),
			 dropPct >= DROP_BAD_PCT ? COL_ERR : COL_WAIT);
	}

	graph_->push(curKbps, dDropped);
	applyLevel(level, reason);
	updateCounters();

	if (csv_.isOpen()) {
		const QString row = QString("%1,%2,%3,%4,%5,%6,%7\n")
					    .arg(s)
					    .arg(curKbps, 0, 'f', 0)
					    .arg(dTotal)
					    .arg(dDropped)
					    .arg((double)cong, 0, 'f', 2)
					    .arg(dDev)
					    .arg(shownLevel_);
		csv_.write(row.toUtf8());
		csv_.flush();
	}
}
