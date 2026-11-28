#include <obs-module.h>
#include <obs-frontend-api.h>
#include <QPointer>
#include "playlink-dock.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("playlink", "en-US")

static QPointer<PlayLinkDock> g_dock;

static void on_frontend_event(enum obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_EXIT:
		if (g_dock)
			g_dock->shutdown();
		break;
	default:
		break;
	}
}

bool obs_module_load(void)
{
	obs_frontend_add_event_callback(on_frontend_event, nullptr);
	return true;
}

// مهم: الدوك يجب أن يُضاف هنا (قبل أن يستعيد OBS أماكن الدوكات المحفوظة)
// وليس في FINISHED_LOADING، وإلا لن يتذكر OBS مكانه وظهوره بعد الإغلاق.
void obs_module_post_load(void)
{
	auto *dock = new PlayLinkDock(); // OBS يتولى ملكية الـ widget بعد الإضافة
	g_dock = dock;
	obs_frontend_add_dock_by_id("playlink_dock", "PlayLink", dock);
}

void obs_module_unload(void)
{
	obs_frontend_remove_event_callback(on_frontend_event, nullptr);
}

const char *obs_module_name(void) { return "PlayLink"; }
const char *obs_module_description(void) { return "PlayLink SRT output dock"; }
