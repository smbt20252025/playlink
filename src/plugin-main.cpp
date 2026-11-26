#include <obs-module.h>
#include <obs-frontend-api.h>
#include <QPointer>
#include <QMetaObject>
#include "playlink-dock.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("playlink", "en-US")

static QPointer<PlayLinkDock> g_dock;

static void on_frontend_event(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		// OBS يتولى ملكية الـ widget بعد الإضافة
		auto *dock = new PlayLinkDock();
		g_dock = dock;
		obs_frontend_add_dock_by_id("playlink_dock", "PlayLink", dock);
	} else if (event == OBS_FRONTEND_EVENT_STREAMING_STOPPED) {
		if (g_dock)
			QMetaObject::invokeMethod(g_dock, "onObsStreamingStopped", Qt::QueuedConnection);
	}
}

bool obs_module_load(void)
{
	obs_frontend_add_event_callback(on_frontend_event, nullptr);
	return true;
}

void obs_module_unload(void)
{
	obs_frontend_remove_event_callback(on_frontend_event, nullptr);
}

const char *obs_module_name(void) { return "PlayLink"; }
const char *obs_module_description(void) { return "PlayLink SRT relay dock"; }
