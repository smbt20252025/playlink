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
#include <QGridLayout>
#include <QPainter>
#include <QPaintEvent>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QMetaObject>
#include <QTimer>
#include <QColor>
#include <QPolygonF>
#include <QFont>

#include <functional>
#include <QMessageBox>
#include <QApplication>
#include <QAction>
#include <QSystemTrayIcon>
#include <QStyle>

#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#endif

// ===== ألوان الواجهة =====
static const char *COL_LIVE_TEXT = "#00e676"; // نص "متصل بالسيرفر" - أخضر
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

// ===== الرسم البياني وإعادة الاتصال وتمييز السبب =====
static const bool AUTO_RESTART_ON_CHANGE = false; // true = يعيد تشغيل البث تلقائياً عند تغيّر إعدادات OBS بدون سؤال
static const int GRAPH_N = 60;               // عدد الثواني في الرسم البياني
static const int DEVICE_HOLD_SEC = 5;        // مدة بقاء الحكم "الجهاز مثقل" بعد آخر تأخر
static const bool AUTO_RECONNECT = true;     // إعادة الاتصال تلقائياً عند الانقطاع
static const int RECONNECT_MAX = 10;         // أقصى عدد محاولات
static const int RECONNECT_MAX_DELAY_SEC = 30;
static const int RECONNECT_STABLE_SEC = 30;  // إن بقي الاتصال هذه المدة تُصفَّر المحاولات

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
	explicit LinkGraph(QWidget *parent = nullptr) : QWidget(parent)
	{
		setFixedHeight(58);
		idleTimer_ = new QTimer(this);
		idleTimer_->setInterval(1000);
		connect(idleTimer_, &QTimer::timeout, this, [this]() { onIdleTick(); });
	}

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
		idleTimer_->stop();
		kbps_.clear();
		drops_.clear();
		update();
	}

	// عند توقف البث: يستمر الرسم بقيمة صفر فينزل الخط، ثم يختفي كله بعد 60 ثانية
	void beginIdle()
	{
		if (idleTimer_->isActive())
			return; // العد التنازلي يعمل أصلاً
		if (kbps_.isEmpty()) {
			if (onIdleFinished_)
				onIdleFinished_();
			return;
		}
		idleTicks_ = 0;
		idleTimer_->start();
	}
	// عند بدء البث: يتوقف الهبوط ويعود الرسم الطبيعي
	void endIdle() { idleTimer_->stop(); }

	// تُستدعى عند انتهاء مهلة الـ60 ثانية بعد التوقف (لإخفاء المجموعة كلها)
	void setOnIdleFinished(std::function<void()> f) { onIdleFinished_ = std::move(f); }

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

		// المطلوب = منتصف الصندوق تماماً (والقيم الأعلى منه تُقصّ عند الحافة العليا)
		double maxV = 1.0;
		if (target_ > 0) {
			maxV = target_ * 2.0;
		} else {
			for (double v : kbps_)
				maxV = qMax(maxV, v * 1.1);
		}

		const int c = kbps_.size();
		const double pad = 3.0;
		const double step = r.width() / double(GRAPH_N - 1);
		auto X = [&](int i) { return r.right() - (c - 1 - i) * step; };
		auto Y = [&](double v) { return r.bottom() - pad - (qMin(v, maxV) / maxV) * (r.height() - 2 * pad); };

		// أعمدة حمراء = إطارات مفقودة في تلك الثانية
		for (int i = 0; i < c; ++i) {
			if (drops_[i] <= 0)
				continue;
			const double h = 6 + qMin(drops_[i], 10) * (r.height() * 0.5 - 6) / 10.0;
			p.fillRect(QRectF(X(i) - step * 0.35, r.bottom() - h, step * 0.7, h), QColor(255, 82, 82, 210));
		}

		// خط البت ريت المطلوب (في المنتصف)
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

		// كتابة صغيرة للمدة فقط (بدون أرقام البت ريت)
		QFont f = font();
		f.setPixelSize(10);
		p.setFont(f);
		p.setPen(QColor(255, 255, 255, 130));
		p.drawText(QRectF(r.left() + 4, r.top() + 2, r.width() - 8, 12), Qt::AlignRight, "60s");
	}

private:
	void onIdleTick()
	{
		push(0, 0);
		if (++idleTicks_ >= GRAPH_N) { // مرت 60 ثانية: تختفي المجموعة كلها
			clear();
			if (onIdleFinished_)
				onIdleFinished_();
		}
	}

	QList<double> kbps_;
	QList<int> drops_;
	double target_ = 0;
	QTimer *idleTimer_ = nullptr;
	int idleTicks_ = 0;
	std::function<void()> onIdleFinished_;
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

// قراءة إعدادات المخرج الحالية من OBS (بسيط/متقدم): المرمّز، البروفايل، البت ريت، الصوت...
static bool readObsOutputConfig(ObsOutCfg &o, bool verbose = false)
{
	config_t *cfg = obs_frontend_get_profile_config();
	if (!cfg)
		return false;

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
		if (verbose)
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

	o.vid = vid;
	o.aid = aid;
	o.abit = abit;
	o.track = track;
	const char *json = vs ? obs_data_get_json(vs) : nullptr;
	o.videoJson = json ? QByteArray(json) : QByteArray("{}");
	if (vs)
		obs_data_release(vs);
	return true;
}

// أيقونة OBS مع دائرة حمراء (علامة البث) في الزاوية السفلية اليمنى
static QIcon makeLiveIcon(const QIcon &base)
{
	QIcon out;
	const int sizes[] = {16, 24, 32, 48, 64, 128, 256};
	for (int sz : sizes) {
		QPixmap pm = base.pixmap(QSize(sz, sz));
		if (pm.isNull())
			continue;

		QPainter p(&pm);
		p.setRenderHint(QPainter::Antialiasing);
		const int w = pm.width();
		const int h = pm.height();
		const int d = qMax(6, (int)(w * 0.45)); // قطر الدائرة
		const double border = qMax(1.0, w / 14.0);
		p.setPen(QPen(QColor(255, 255, 255), border));
		p.setBrush(QColor("#e53935"));
		p.drawEllipse(QRectF(w - d - 1, h - d - 1, d, d));
		p.end();
		out.addPixmap(pm);
	}
	return out;
}

#ifdef _WIN32
// دائرة حمراء بحدّ أبيض تُعرض كشارة (Overlay) على زر OBS في شريط المهام
static QImage makeBadgeImage()
{
	QImage img(32, 32, QImage::Format_ARGB32);
	img.fill(Qt::transparent);
	QPainter p(&img);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(QPen(QColor(255, 255, 255), 3));
	p.setBrush(QColor("#e53935"));
	p.drawEllipse(QRectF(3, 3, 26, 26));
	p.end();
	return img;
}

// QImage -> HICON (Qt6 لا يوفّر QtWin::toHICON)
static HICON imageToHicon(const QImage &src)
{
	const QImage img = src.convertToFormat(QImage::Format_ARGB32);

	BITMAPV5HEADER bi = {};
	bi.bV5Size = sizeof(bi);
	bi.bV5Width = img.width();
	bi.bV5Height = -img.height(); // من الأعلى للأسفل
	bi.bV5Planes = 1;
	bi.bV5BitCount = 32;
	bi.bV5Compression = BI_BITFIELDS;
	bi.bV5RedMask = 0x00FF0000;
	bi.bV5GreenMask = 0x0000FF00;
	bi.bV5BlueMask = 0x000000FF;
	bi.bV5AlphaMask = 0xFF000000;

	void *bits = nullptr;
	HDC dc = GetDC(nullptr);
	HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO *>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
	ReleaseDC(nullptr, dc);
	if (!color || !bits)
		return nullptr;
	std::memcpy(bits, img.constBits(), (size_t)img.sizeInBytes());

	HBITMAP mask = CreateBitmap(img.width(), img.height(), 1, 1, nullptr);
	ICONINFO ii = {};
	ii.fIcon = TRUE;
	ii.hbmColor = color;
	ii.hbmMask = mask;
	HICON icon = CreateIconIndirect(&ii);
	DeleteObject(color);
	DeleteObject(mask);
	return icon;
}
#endif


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
			padding: 7px; font-weight: bold; font-size: 13px;
		}
		#toggleBtn[mode="start"] { background: #28a745; }
		#toggleBtn[mode="stop"] { background: #dc3545; }
		#toggleBtn:disabled { background: #5b6068; color: #cfd8dc; }
		#gearBtn { background: rgba(255, 255, 255, 38); font-size: 16px; padding: 4px 11px; }
		#gearBtn:hover { background: rgba(255, 255, 255, 70); }
	)");

	auto *lay = new QVBoxLayout(this);
	lay->setContentsMargins(12, 12, 12, 12);
	lay->setSpacing(10);

	statusLabel_ = new QLabel(this);
	statusLabel_->setObjectName("statusLabel");
	statusLabel_->setTextFormat(Qt::RichText);
	statusLabel_->setAlignment(Qt::AlignCenter);

	// زر واحد: بدء البث <-> إيقاف البث
	toggleBtn_ = new QPushButton(this);
	toggleBtn_->setObjectName("toggleBtn");
	toggleBtn_->setCursor(Qt::PointingHandCursor);
	setUiRunning(false);

	// زر الترس: إعدادات المخرج (البت ريت يتعدل أثناء البث)
	gearBtn_ = new QPushButton(QString::fromUtf8("⚙"), this);
	gearBtn_->setObjectName("gearBtn");
	gearBtn_->setCursor(Qt::PointingHandCursor);
	gearBtn_->setToolTip(ar("إعدادات OBS"));

	auto *btnRow = new QHBoxLayout();
	btnRow->setSpacing(6);
	btnRow->addWidget(toggleBtn_, 1);
	btnRow->addWidget(gearBtn_);

	pendingLabel_ = new QLabel(ar("⚠ إعدادات OBS تغيّرت — ستُطبَّق عند إعادة تشغيل البث"), this);
	pendingLabel_->setAlignment(Qt::AlignCenter);
	pendingLabel_->setWordWrap(true);
	pendingLabel_->setStyleSheet("color:#ffca28; font-size:11px; font-weight:bold;");
	pendingLabel_->setVisible(false);

	lay->addWidget(statusLabel_);
	lay->addLayout(btnRow);
	lay->addWidget(pendingLabel_);

	// مؤشر الاتصال + مدة البث (+ المعدل اختيارياً)
	statsRow_ = new QWidget(this);
	auto *stats = new QGridLayout(statsRow_);
	stats->setContentsMargins(0, 0, 0, 0);
	bars_ = new SignalBars(this);
	timeLabel_ = new QLabel("00:00:00", this);
	timeLabel_->setObjectName("timeLabel");
	bitrateLabel_ = new QLabel(this);
	bitrateLabel_->setObjectName("bitrateLabel");
	bitrateLabel_->setVisible(SHOW_BITRATE);
	stats->addWidget(bars_, 0, 0, Qt::AlignLeft | Qt::AlignVCenter);
	stats->addWidget(bitrateLabel_, 0, 1, Qt::AlignCenter);
	stats->addWidget(timeLabel_, 0, 2, Qt::AlignRight | Qt::AlignVCenter);
	for (int c = 0; c < 3; ++c)
		stats->setColumnStretch(c, 1); // أعمدة متساوية: المعدل في المنتصف تماماً

	// الصف يختفي عند الإيقاف ويحتفظ بمكانه حتى لا يقفز الرسم البياني للأعلى
	QSizePolicy rowPolicy = statsRow_->sizePolicy();
	rowPolicy.setRetainSizeWhenHidden(true);
	statsRow_->setSizePolicy(rowPolicy);

	graph_ = new LinkGraph(this);

	// المجموعة: صف (الإشارة + المعدل + الوقت) + الرسم البياني
	// الصف يظهر عند بدء البث ويختفي فور الإيقاف، والرسم البياني يبقى 60 ثانية ثم تختفي المجموعة
	liveGroup_ = new QWidget(this);
	auto *groupLay = new QVBoxLayout(liveGroup_);
	groupLay->setContentsMargins(0, 0, 0, 0);
	groupLay->setSpacing(10);
	groupLay->addWidget(statsRow_);
	groupLay->addWidget(graph_);
	liveGroup_->setVisible(false);
	lay->addWidget(liveGroup_);
	graph_->setOnIdleFinished([this]() { liveGroup_->setVisible(false); });

	causeLabel_ = new QLabel(this);
	causeLabel_->setAlignment(Qt::AlignCenter);
	causeLabel_->setWordWrap(true);
	causeLabel_->setVisible(false);
	lay->addWidget(causeLabel_);
	lay->addStretch();

	statsTimer_ = new QTimer(this);
	statsTimer_->setInterval(STATS_INTERVAL_MS);
	connect(statsTimer_, &QTimer::timeout, this, &PlayLinkDock::updateStats);

	reconnectTimer_ = new QTimer(this);
	reconnectTimer_->setSingleShot(true);
	connect(reconnectTimer_, &QTimer::timeout, this, &PlayLinkDock::onReconnectTimer);

	resetStats();

	setStatus(QString::fromUtf8("الحالة: جاهز"), COL_IDLE_TEXT, COL_IDLE_DOT);

	connect(toggleBtn_, &QPushButton::clicked, this, &PlayLinkDock::onToggleClicked);
	connect(gearBtn_, &QPushButton::clicked, this, &PlayLinkDock::openSettings);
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
	toggleBtn_->setProperty("mode", r ? "stop" : "start");
	toggleBtn_->setText(QString::fromUtf8(r ? "إيقاف البث" : "بدء البث"));
	toggleBtn_->setEnabled(true);
	toggleBtn_->style()->unpolish(toggleBtn_);
	toggleBtn_->style()->polish(toggleBtn_);
}

// ===================== إنشاء مخرج SRT مستقل (مثل Multi Output) =====================
bool PlayLinkDock::createOutput(QString &err)
{
	ServerCfg sc;
	if (!loadServerConfig(sc, err))
		return false;

	ObsOutCfg oc;
	if (!readObsOutputConfig(oc, true)) {
		err = "no profile config";
		return false;
	}
	cur_ = oc; // اللقطة المعتمدة: نقارنها لاحقاً لاكتشاف أي تعديل في إعدادات OBS

	const QString vid = oc.vid;
	const QString aid = oc.aid;
	const int abit = oc.abit;
	const int track = oc.track;
	audioKbps_ = abit;
	obs_data_t *vs = obs_data_create_from_json(oc.videoJson.constData());
	if (!vs)
		vs = obs_data_create();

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
	isCbr_ = false;
	if (venc_) {
		obs_data_t *eff = obs_encoder_get_settings(venc_);
		const int vb = (int)obs_data_get_int(eff, "bitrate");
		const QString rc = QString::fromUtf8(obs_data_get_string(eff, "rate_control")).toUpper();
		blog(LOG_INFO, "[PlayLink] encoder=%s bitrate=%d rate_control=%s audio=%s abitrate=%d",
		     vid.toUtf8().constData(), vb, rc.toUtf8().constData(), aid.toUtf8().constData(), abit);
		isCbr_ = (rc == "CBR");
		if (isCbr_)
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

// ===================== التشغيل والإيقاف وإعادة الاتصال =====================
bool PlayLinkDock::connectNow()
{
	QString err;
	if (!createOutput(err))
		return false;
	if (!obs_output_start(output_)) {
		destroyOutput();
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
	reconnectAttempt_ = 0;
	// لا نمسح الرسم البياني هنا: إن كان ما زال ظاهراً (قبل مرور 60 ثانية) يكمل الخط من الصفر ويصعد
	causeLabel_->setVisible(false);

	if (!connectNow()) {
		setStatus(ar("الحالة: تعذّر بدء البث"), COL_WAIT, COL_IDLE_DOT);
		graph_->beginIdle(); // إن لم تكن هناك بيانات يُخفى الصندوق
	}
}

void PlayLinkDock::scheduleReconnect()
{
	if (reconnectAttempt_ >= RECONNECT_MAX) {
		reconnecting_ = false;
		graph_->beginIdle(); // يبقى الصندوق 60 ثانية ثم يختفي
		setUiRunning(false);
		setStatus(ar("الحالة: انقطع الاتصال"), COL_WAIT, COL_IDLE_DOT);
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
	reconnectTimer_->start(delay * 1000);
}

void PlayLinkDock::onReconnectTimer()
{
	reconnecting_ = false;
	if (userStop_)
		return;
	if (!connectNow())
		scheduleReconnect();
}

void PlayLinkDock::onOutputStarted()
{
	if (!running_)
		return;
	setStatus(ar("الحالة: متصل بالسيرفر"), COL_LIVE_TEXT, COL_LIVE_DOT);
	setLiveIcon(true);

	elapsed_.start();
	lastTickMs_ = 0;
	lastBytes_ = 0;
	lastTotal_ = 0;
	lastDropped_ = 0;
	histCount_ = 0;
	devTicksLeft_ = 0;
	ignoredSig_.clear();
	settingsTick_ = 0;
	graph_->endIdle();
	statsRow_->setVisible(true);
	liveGroup_->setVisible(true);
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
	statsRow_->setVisible(false); // الإشارة والمعدل والوقت تختفي فور الإيقاف
	causeLabel_->setVisible(false);
	pendingLabel_->setVisible(false); // البث القادم سيقرأ إعدادات OBS الجديدة
}

void PlayLinkDock::updateStats()
{
	if (!output_ || !running_)
		return;

	if ((++settingsTick_ & 1) == 0)
		QTimer::singleShot(0, this, [this]() { checkObsSettings(); });
	setLiveIcon(true); // يعيد تطبيق العلامة إن أعاد OBS أيقونته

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

	// --- الإطارات المفقودة خلال آخر ثانية فقط (وليس التراكمي) ---
	const int total = obs_output_get_total_frames(output_);
	const int dropped = obs_output_get_frames_dropped(output_);
	const int dTotal = total - lastTotal_;
	const int dDropped = dropped - lastDropped_;
	lastTotal_ = total;
	lastDropped_ = dropped;
	const double dropPct = dTotal > 0 ? dDropped * 100.0 / dTotal : 0.0;
	const float cong = obs_output_get_congestion(output_);

	// --- مشاكل الجهاز نفسه (تأخر الرندر / تخطي الترميز) لتمييزها عن الشبكة ---
	const uint32_t lagged = obs_get_lagged_frames();
	video_t *vid = obs_get_video();
	const uint32_t skipped = vid ? video_output_get_skipped_frames(vid) : 0;
	const int dDev = qMax(0, (int)(lagged - lastLagged_)) + qMax(0, (int)(skipped - lastSkipped_));
	lastLagged_ = lagged;
	lastSkipped_ = skipped;
	if (dDev > 0)
		devTicksLeft_ = DEVICE_HOLD_SEC; // نبقي الحكم "الجهاز" عدة ثوانٍ حتى لا يتذبذب النص
	else if (devTicksLeft_ > 0)
		--devTicksLeft_;

	// --- الرسم البياني ---
	graph_->push(curKbps, dDropped > 0 ? dDropped : 0);

	// 0 = ممتاز، 1 = متوسط، 2 = سيئ
	int level = 0;
	if (dropPct >= DROP_BAD_PCT || cong >= 0.5f)
		level = 2;
	else if (dropPct >= DROP_WARN_PCT || cong >= 0.2f)
		level = 1;

	// نزول البت ريت الفعلي عن المطلوب = الشبكة لا تستوعب البث
	if (s >= WARMUP_SEC && n >= 4 && targetKbps_ > 0) {
		const double ratio = avg / targetKbps_;
		if (ratio < RATIO_BAD)
			level = 2;
		else if (ratio < RATIO_WARN && level < 1)
			level = 1;
	}

	if (level == 2)
		bars_->setState(2, QColor("#ff5252")); // أحمر: سيئ
	else if (level == 1)
		bars_->setState(3, QColor("#ffca28")); // أصفر: متوسط
	else
		bars_->setState(5, QColor("#00e676")); // أخضر: ممتاز

	// --- سطر سبب المشكلة (يظهر فقط عند وجود مشكلة) ---
	if (level > 0) {
		causeLabel_->setText(devTicksLeft_ > 0 ? ar("السبب: الجهاز مثقل (تأخر الرندر/الترميز)، خفّض الإعدادات")
						       : ar("السبب: الشبكة لا تستوعب البث"));
		causeLabel_->setStyleSheet(QString("color:%1; font-size:11px; font-weight:bold;")
						   .arg(level == 2 ? "#ff5252" : "#ffca28"));
		causeLabel_->setVisible(true);
	} else {
		causeLabel_->setVisible(false);
	}
}

void PlayLinkDock::stopBroadcast()
{
	userStop_ = true;

	if (reconnecting_) { // في انتظار إعادة المحاولة: ألغِها
		reconnectTimer_->stop();
		reconnecting_ = false;
		graph_->beginIdle(); // يبقى الصندوق 60 ثانية ثم يختفي
		setUiRunning(false);
		setStatus(ar("الحالة: غير متصل"), COL_IDLE_TEXT, COL_IDLE_DOT);
		return;
	}

	if (output_ && running_) {
		setStatus(ar("الحالة: جاري الإيقاف..."), COL_WAIT, COL_WAIT);
		toggleBtn_->setEnabled(false);
		toggleBtn_->setText(ar("جاري الإيقاف..."));
		obs_output_stop(output_); // التنظيف يتم عند وصول إشارة stop
	}
}

void PlayLinkDock::onOutputStopped(int code)
{
	const int liveSec = statsTimer_->isActive() ? (int)(elapsed_.elapsed() / 1000) : 0;

	setLiveIcon(false);
	resetStats();
	destroyOutput();
	running_ = false;

	// إعادة تشغيل مقصودة لتطبيق إعدادات OBS الجديدة
	if (restartPending_ && !userStop_) {
		restartPending_ = false;
		reconnectAttempt_ = 0;
		reconnecting_ = true;
		setUiRunning(true);
		setStatus(ar("الحالة: إعادة التشغيل بإعدادات OBS الجديدة..."), COL_WAIT, COL_WAIT);
		reconnectTimer_->start(500);
		return;
	}
	restartPending_ = false;

	// إيقاف من المستخدم أو إيقاف نظيف
	if (userStop_ || code == 0) {
		graph_->beginIdle(); // يبقى الصندوق 60 ثانية ثم يختفي
		setUiRunning(false);
		if (code == 0)
			setStatus(ar("الحالة: غير متصل"), COL_IDLE_TEXT, COL_IDLE_DOT);
		else
			setStatus(ar("الحالة: انقطع الاتصال"), COL_WAIT, COL_IDLE_DOT);
		return;
	}

	// انقطاع غير متوقع: حاول إعادة الاتصال
	if (liveSec >= RECONNECT_STABLE_SEC)
		reconnectAttempt_ = 0; // كان مستقراً قبل الانقطاع، فابدأ العد من جديد

	if (AUTO_RECONNECT) {
		graph_->beginIdle(); // أثناء إعادة الاتصال ينزل الخط إلى الصفر
		scheduleReconnect();
		return;
	}
	graph_->beginIdle(); // يبقى الصندوق 60 ثانية ثم يختفي
	setUiRunning(false);
	setStatus(ar("الحالة: انقطع الاتصال"), COL_WAIT, COL_IDLE_DOT);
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
	setLiveIcon(false);
}

// ===================== زر التشغيل/الإيقاف الموحّد =====================
bool PlayLinkDock::confirmStop()
{
	auto *mainWin = static_cast<QWidget *>(obs_frontend_get_main_window());

	QMessageBox box(mainWin ? mainWin : this);
	box.setLayoutDirection(Qt::RightToLeft);
	box.setIcon(QMessageBox::Warning);
	box.setWindowTitle(ar("تأكيد إيقاف البث"));
	box.setText(ar("هل تريد إيقاف البث؟"));
	box.setInformativeText(ar("سيتوقف الإرسال إلى السيرفر فوراً."));
	QPushButton *yes = box.addButton(ar("نعم، أوقف البث"), QMessageBox::DestructiveRole);
	QPushButton *no = box.addButton(ar("إلغاء"), QMessageBox::RejectRole);
	box.setDefaultButton(no);
	box.setEscapeButton(no);
	box.exec();
	return box.clickedButton() == yes;
}

void PlayLinkDock::onToggleClicked()
{
	if (running_ || reconnecting_) {
		// الحالة قد تتغير أثناء ظهور رسالة التأكيد، لذلك نتحقق منها مرة ثانية
		if (confirmStop() && (running_ || reconnecting_))
			stopBroadcast();
		return;
	}
	startBroadcast();
}

// ===================== إعدادات المخرج (زر الترس) =====================
// يغيّر بت ريت الفيديو على المرمّز العامل فوراً، ويحدّث الخط المتقطع ومعيار التقييم
void PlayLinkDock::applyLiveBitrate(int kbps)
{
	if (!running_ || !venc_)
		return;

	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "bitrate", kbps);
	obs_encoder_update(venc_, s);
	obs_data_release(s);

	targetKbps_ = isCbr_ ? kbps + audioKbps_ : 0;
	graph_->setTarget(targetKbps_);
	histCount_ = 0; // نعيد حساب المتوسط حتى لا يظهر تحذير كاذب أثناء انتقال المعدل
	blog(LOG_INFO, "[PlayLink] live video bitrate changed to %d kbps", kbps);
}

// زر الترس: يفتح نافذة إعدادات OBS الأصلية كاملة. تعديلاتك تُلتقط وتُطبَّق على البث تلقائياً
void PlayLinkDock::openSettings()
{
	auto *mainWin = static_cast<QWidget *>(obs_frontend_get_main_window());
	if (!mainWin)
		return;

	if (auto *act = mainWin->findChild<QAction *>("action_Settings")) {
		QMetaObject::invokeMethod(act, "trigger", Qt::QueuedConnection);
	} else if (auto *btn = mainWin->findChild<QPushButton *>("settingsButton")) {
		QMetaObject::invokeMethod(btn, "click", Qt::QueuedConnection);
	}
}

// ===================== مراقبة إعدادات المخرج في OBS =====================
// البت ريت فقط  -> يُطبَّق فوراً على المرمّز العامل
// أي شيء آخر (المرمّز، preset، بروفايل، الصوت...) -> يحتاج إعادة تشغيل البث
void PlayLinkDock::checkObsSettings()
{
	if (!running_ || !venc_ || askingRestart_ || restartPending_)
		return;

	ObsOutCfg now;
	if (!readObsOutputConfig(now))
		return;

	const QString sig = now.signature();
	if (sig == cur_.signature() || sig == ignoredSig_)
		return;

	// هل الفرق في البت ريت وحده؟
	bool bitrateOnly = (now.vid == cur_.vid && now.aid == cur_.aid && now.abit == cur_.abit &&
			    now.track == cur_.track);
	int newBitrate = 0;
	obs_data_t *a = obs_data_create_from_json(now.videoJson.constData());
	obs_data_t *b = obs_data_create_from_json(cur_.videoJson.constData());
	if (a && b) {
		newBitrate = (int)obs_data_get_int(a, "bitrate");
		obs_data_erase(a, "bitrate");
		obs_data_erase(b, "bitrate");
		if (bitrateOnly)
			bitrateOnly = QByteArray(obs_data_get_json(a)) == QByteArray(obs_data_get_json(b));
	} else {
		bitrateOnly = false;
	}
	if (a)
		obs_data_release(a);
	if (b)
		obs_data_release(b);

	if (bitrateOnly && newBitrate > 0) {
		cur_ = now;
		applyLiveBitrate(newBitrate);
		return;
	}

	if (AUTO_RESTART_ON_CHANGE || askRestart()) {
		restartWithNewSettings();
	} else {
		ignoredSig_ = sig; // لا نسأل مرة ثانية عن نفس التغيير
		pendingLabel_->setVisible(true);
	}
}

bool PlayLinkDock::askRestart()
{
	askingRestart_ = true;

	QWidget *parent = QApplication::activeModalWidget(); // نافذة إعدادات OBS إن كانت مفتوحة
	if (!parent)
		parent = static_cast<QWidget *>(obs_frontend_get_main_window());

	QMessageBox box(parent ? parent : this);
	box.setLayoutDirection(Qt::RightToLeft);
	box.setIcon(QMessageBox::Question);
	box.setWindowTitle(ar("تغيّرت إعدادات OBS"));
	box.setText(ar("تغيّرت إعدادات المخرج في OBS (مثل المرمّز أو البروفايل أو الصوت)."));
	box.setInformativeText(ar("لتطبيقها يجب إعادة تشغيل البث وسينقطع لثوانٍ قليلة. هل تريد إعادة التشغيل الآن؟"));
	QPushButton *yes = box.addButton(ar("نعم، أعد التشغيل"), QMessageBox::AcceptRole);
	QPushButton *later = box.addButton(ar("لاحقاً"), QMessageBox::RejectRole);
	box.setDefaultButton(later);
	box.setEscapeButton(later);
	box.exec();

	askingRestart_ = false;
	return box.clickedButton() == yes && running_ && output_; // الحالة قد تتغير أثناء ظهور الرسالة
}

void PlayLinkDock::restartWithNewSettings()
{
	if (!running_ || !output_)
		return;
	restartPending_ = true;
	ignoredSig_.clear();
	pendingLabel_->setVisible(false);
	setStatus(ar("الحالة: إعادة التشغيل بإعدادات OBS الجديدة..."), COL_WAIT, COL_WAIT);
	toggleBtn_->setEnabled(false);
	obs_output_stop(output_); // onOutputStopped يعيد الاتصال بعد نصف ثانية بإعدادات OBS الجديدة
}

// ===================== علامة البث الحمراء على أيقونة OBS في شريط المهام =====================
// شارة حمراء فوق أيقونة OBS في شريط مهام ويندوز (تعمل مع الأيقونة المثبّتة أيضاً)
void PlayLinkDock::setTaskbarOverlay(bool on)
{
#ifdef _WIN32
	if (on == overlayOn_)
		return;
	auto *mainWin = static_cast<QWidget *>(obs_frontend_get_main_window());
	if (!mainWin)
		return;

	ITaskbarList3 *tbl = nullptr;
	if (FAILED(CoCreateInstance(__uuidof(TaskbarList), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&tbl))) || !tbl)
		return;

	HWND hwnd = reinterpret_cast<HWND>(mainWin->winId());
	if (SUCCEEDED(tbl->HrInit())) {
		if (on) {
			if (!overlayIcon_)
				overlayIcon_ = imageToHicon(makeBadgeImage());
			HICON badge = static_cast<HICON>(overlayIcon_);
			if (badge && SUCCEEDED(tbl->SetOverlayIcon(hwnd, badge, L"PlayLink")))
				overlayOn_ = true;
		} else {
			tbl->SetOverlayIcon(hwnd, nullptr, nullptr);
			overlayOn_ = false;
			if (overlayIcon_) {
				DestroyIcon(static_cast<HICON>(overlayIcon_));
				overlayIcon_ = nullptr;
			}
		}
	}
	tbl->Release();
#else
	Q_UNUSED(on);
#endif
}

void PlayLinkDock::setLiveIcon(bool on)
{
	auto *mainWin = static_cast<QWidget *>(obs_frontend_get_main_window());
	auto *tray = static_cast<QSystemTrayIcon *>(obs_frontend_get_system_tray());
	if (!mainWin)
		return;

	if (on) {
		setTaskbarOverlay(true); // شارة حمراء على زر OBS في شريط المهام (مرة واحدة)
		if (liveIconSet_) {
			// OBS قد يستبدل أيقونته (مثلاً عند انتهاء تسجيل)، فنعيد أيقونتنا إن تغيّرت
			if (mainWin->windowIcon().cacheKey() != liveIcon_.cacheKey())
				mainWin->setWindowIcon(liveIcon_);
			if (tray && !liveTrayIcon_.isNull() && tray->icon().cacheKey() != liveTrayIcon_.cacheKey())
				tray->setIcon(liveTrayIcon_);
			return;
		}
		// إن كان OBS نفسه يبث أو يسجّل فأيقونته حمراء أصلاً
		if (obs_frontend_streaming_active() || obs_frontend_recording_active())
			return;

		origIcon_ = mainWin->windowIcon();
		liveIcon_ = makeLiveIcon(origIcon_);
		if (liveIcon_.isNull())
			return;
		mainWin->setWindowIcon(liveIcon_);

		if (tray && !tray->icon().isNull()) {
			origTrayIcon_ = tray->icon();
			liveTrayIcon_ = makeLiveIcon(origTrayIcon_);
			if (!liveTrayIcon_.isNull())
				tray->setIcon(liveTrayIcon_);
		}
		liveIconSet_ = true;
		return;
	}

	setTaskbarOverlay(false);
	if (!liveIconSet_)
		return;
	liveIconSet_ = false;
	// لا نلمس الأيقونة إن كان OBS نفسه يبث أو يسجّل الآن
	if (!obs_frontend_streaming_active() && !obs_frontend_recording_active()) {
		mainWin->setWindowIcon(origIcon_);
		if (tray && !origTrayIcon_.isNull())
			tray->setIcon(origTrayIcon_);
	}
	liveTrayIcon_ = QIcon();
	origTrayIcon_ = QIcon();
}
