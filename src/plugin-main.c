
/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <plugin-support.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

static void maengcom_menu(void *data)
{
	(void)data;
	obs_log(LOG_INFO, "Maengcom Launcher menu clicked");
}

bool obs_module_load(void)
{
	obs_frontend_add_tools_menu_item(
		"Maengcom Launcher", maengcom_menu, NULL);

	obs_log(LOG_INFO, "Maengcom Launcher loaded");
	return true;
}

void obs_module_unload(void)
{
	obs_log(LOG_INFO, "Maengcom Launcher unloaded");
}
