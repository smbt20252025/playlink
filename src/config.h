#pragma once
// ===== بيانات سيرفر SRT (تُترجم داخل الـ DLL ولا تظهر في واجهة OBS) =====
#define PL_SERVER_IP   "YOUR_SERVER_IP"
#define PL_SERVER_PORT "4000"
#define PL_STREAM_KEY  "YOUR_STREAM_KEY"
#define PL_LATENCY_MS  2750

// ===== الترحيل المحلي: OBS يرى RTMP عادي على هذا المنفذ =====
#define PL_LOCAL_PORT  "19355"
#define PL_LOCAL_KEY   "playlink_local_key"
