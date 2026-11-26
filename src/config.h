#pragma once
// ===== بيانات سيرفر SRT (تُترجم داخل الـ DLL ولا تظهر في واجهة OBS) =====
#define PL_SERVER_IP   "185.18.235.47"
#define PL_SERVER_PORT "4000"
#define PL_STREAM_KEY  "uAQCiBfWVJzEi6nS1qCIDRcXvNBCbf"
#define PL_LATENCY_MS  2750

// ===== الترحيل المحلي: OBS يرى RTMP عادي على هذا المنفذ =====
#define PL_LOCAL_PORT  "19355"
#define PL_LOCAL_KEY   "playlink_local_key"
