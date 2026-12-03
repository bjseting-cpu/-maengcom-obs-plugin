/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <plugin-support.h>
#include <string.h>
#include <util/bmem.h>
#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")
MODULE_EXPORT const char *obs_module_description(void) { return "Maengcom local OBS bridge"; }
#ifdef _WIN32
#define LIMIT 65536
static HANDLE pipe_handle = INVALID_HANDLE_VALUE;
static UINT_PTR timer_id;
static bool client_connected;
static char response[LIMIT];
static DWORD response_size;
static void reset_client(void)
{
	DisconnectNamedPipe(pipe_handle);
	client_connected = false;
	response_size = 0;
}
static void append_name(obs_data_array_t *array, const char *name)
{
	if (!name)
		return;
	obs_data_t *entry = obs_data_create();
	obs_data_set_string(entry, "name", name);
	obs_data_array_push_back(array, entry);
	obs_data_release(entry);
}

static bool source_list(obs_data_t *reply, const char *key, const char *target, bool transitions)
{
	struct obs_frontend_source_list list = {0};
	if (transitions)
		obs_frontend_get_transitions(&list);
	else
		obs_frontend_get_scenes(&list);
	bool found = target == NULL;
	obs_data_array_t *array = obs_data_array_create();
	for (size_t i = 0; i < list.sources.num; i++) {
		obs_source_t *source = list.sources.array[i];
		const char *name = obs_source_get_name(source);
		if (!name)
			continue;
		if (!target) {
			append_name(array, name);
		} else if (strcmp(name, target) == 0) {
			if (transitions)
				obs_frontend_set_current_transition(source);
			else
				obs_frontend_set_current_scene(source);
			found = true;
			break;
		}
	}
	if (!target)
		obs_data_set_array(reply, key, array);
	obs_data_array_release(array);
	obs_frontend_source_list_free(&list);
	return found;
}

static bool string_list(obs_data_t *reply, const char *key, const char *target, bool profiles)
{
	char **names = profiles ? obs_frontend_get_profiles() : obs_frontend_get_scene_collections();
	bool found = target == NULL;
	obs_data_array_t *array = obs_data_array_create();
	for (size_t i = 0; names && names[i]; i++) {
		if (!target) {
			append_name(array, names[i]);
		} else if (strcmp(names[i], target) == 0) {
			found = true;
			break;
		}
	}
	if (!target)
		obs_data_set_array(reply, key, array);
	obs_data_array_release(array);
	bfree(names);
	if (target && found) {
		if (profiles)
			obs_frontend_set_current_profile(target);
		else
			obs_frontend_set_current_scene_collection(target);
	}
	return found;
}

static void dispatch(const char *request)
{
	obs_data_t *reply = obs_data_create();
	bool ok = true;
	obs_data_set_string(reply, "version", "0.3.0");
	if (strcmp(request, "PING") == 0) {
		/* version identifies the bridge protocol */
	} else if (strcmp(request, "SCENES") == 0) {
		source_list(reply, "scenes", NULL, false);
		source_list(reply, "transitions", NULL, true);
		string_list(reply, "collections", NULL, false);
		string_list(reply, "profiles", NULL, true);
		obs_source_t *current = obs_frontend_get_current_scene();
		if (current) {
			obs_data_set_string(reply, "current", obs_source_get_name(current));
			obs_source_release(current);
		}
	} else if (strncmp(request, "SWITCH\t", 7) == 0) {
		ok = source_list(reply, "scenes", request + 7, false);
	} else if (strncmp(request, "TRANSITION\t", 11) == 0) {
		ok = source_list(reply, "transitions", request + 11, true);
	} else if (strncmp(request, "COLLECTION\t", 11) == 0) {
		ok = string_list(reply, "collections", request + 11, false);
	} else if (strncmp(request, "PROFILE\t", 8) == 0) {
		ok = string_list(reply, "profiles", request + 8, true);
	} else if (strcmp(request, "RECORD") == 0) {
		if (obs_frontend_recording_active())
			obs_frontend_recording_stop();
		else
			obs_frontend_recording_start();
	} else if (strcmp(request, "PAUSE") == 0) {
		ok = obs_frontend_recording_active();
		if (ok)
			obs_frontend_recording_pause(!obs_frontend_recording_paused());
	} else if (strcmp(request, "CHAPTER") == 0) {
		ok = obs_frontend_recording_add_chapter(NULL);
	} else if (strcmp(request, "STREAM") == 0) {
		if (obs_frontend_streaming_active())
			obs_frontend_streaming_stop();
		else
			obs_frontend_streaming_start();
	} else if (strcmp(request, "VIRTUALCAM") == 0) {
		if (obs_frontend_virtualcam_active())
			obs_frontend_stop_virtualcam();
		else
			obs_frontend_start_virtualcam();
	} else if (strcmp(request, "REPLAY") == 0) {
		if (obs_frontend_replay_buffer_active())
			obs_frontend_replay_buffer_stop();
		else
			obs_frontend_replay_buffer_start();
	} else if (strcmp(request, "REPLAYSAVE") == 0) {
		ok = obs_frontend_replay_buffer_active();
		if (ok)
			obs_frontend_replay_buffer_save();
	} else if (strcmp(request, "STUDIO") == 0) {
		obs_frontend_set_preview_program_mode(!obs_frontend_preview_program_mode_active());
	} else if (strcmp(request, "TAKE") == 0) {
		ok = obs_frontend_preview_program_mode_active();
		if (ok)
			obs_frontend_preview_program_trigger_transition();
	} else if (strcmp(request, "SCREENSHOT") == 0) {
		obs_frontend_take_screenshot();
	} else {
		ok = false;
	}
	obs_data_set_bool(reply, "ok", ok);
	if (!ok)
		obs_data_set_string(reply, "error", "UNSUPPORTED_OR_UNAVAILABLE");
	const char *json = obs_data_get_json(reply);
	if (!json || strlen(json) >= LIMIT)
		json = "{\"ok\":false,\"error\":\"RESPONSE_TOO_LARGE\"}";
	response_size = (DWORD)strlen(json);
	memcpy(response, json, response_size);
	obs_data_release(reply);
}
static void CALLBACK tick(HWND hwnd, UINT msg, UINT_PTR id, DWORD time)
{
	UNUSED_PARAMETER(hwnd); UNUSED_PARAMETER(msg); UNUSED_PARAMETER(id); UNUSED_PARAMETER(time);
	if (pipe_handle == INVALID_HANDLE_VALUE) return;
	if (!client_connected) {
		if (ConnectNamedPipe(pipe_handle, NULL) || GetLastError() == ERROR_PIPE_CONNECTED) client_connected = true;
		else { if (GetLastError() == ERROR_NO_DATA) reset_client(); return; }
	}
	DWORD available = 0;
	if (!PeekNamedPipe(pipe_handle, NULL, 0, NULL, &available, NULL)) { reset_client(); return; }
	if (response_size) {
		DWORD written = 0;
		if (!WriteFile(pipe_handle, response, response_size, &written, NULL) || written != response_size) { reset_client(); return; }
		response_size = 0;
		return;
	}
	if (!available) return;
	char request[LIMIT]; DWORD count = 0;
	if (available >= LIMIT || !ReadFile(pipe_handle, request, LIMIT - 1, &count, NULL) || !count || memchr(request, 0, count)) { reset_client(); return; }
	request[count] = 0;
	dispatch(request);
}
static void stop_bridge(void)
{
	if (timer_id) { KillTimer(NULL, timer_id); timer_id = 0; }
	if (pipe_handle != INVALID_HANDLE_VALUE) { CloseHandle(pipe_handle); pipe_handle = INVALID_HANDLE_VALUE; }
	client_connected = false; response_size = 0;
}
static void start_bridge(void)
{
	if (pipe_handle != INVALID_HANDLE_VALUE) return;
	HANDLE token = NULL; DWORD size = 0;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return;
	GetTokenInformation(token, TokenUser, NULL, 0, &size);
	TOKEN_USER *user = size ? malloc(size) : NULL;
	LPWSTR sid = NULL;
	if (user && GetTokenInformation(token, TokenUser, user, size, &size))
		ConvertSidToStringSidW(user->User.Sid, &sid);
	free(user); CloseHandle(token);
	if (!sid) return;
	wchar_t name[256], acl[256];
	int n = swprintf(name, 256, L"\\\\.\\pipe\\MaengcomOBS-%ls", sid);
	int a = swprintf(acl, 256, L"D:P(A;;GA;;;%ls)", sid);
	LocalFree(sid);
	if (n < 0 || a < 0) return;
	PSECURITY_DESCRIPTOR sd = NULL;
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl, SDDL_REVISION_1, &sd, NULL)) return;
	SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE};
	pipe_handle = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
		PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
		1, LIMIT, LIMIT, 0, &sa);
	LocalFree(sd);
	if (pipe_handle == INVALID_HANDLE_VALUE) { obs_log(LOG_WARNING, "Maengcom pipe creation failed"); return; }
	timer_id = SetTimer(NULL, 0, 35, tick);
	if (!timer_id) { stop_bridge(); return; }
	obs_log(LOG_INFO, "Maengcom OBS bridge 0.3.0 ready");
}
static void menu(void *data)
{
	UNUSED_PARAMETER(data);
	MessageBoxW(NULL, timer_id ? L"Maengcom OBS 0.3.0 - Local bridge ready" : L"Local bridge unavailable", L"Maengcom Launcher", MB_OK | MB_ICONINFORMATION);
}
static void event(enum obs_frontend_event e, void *data)
{
	UNUSED_PARAMETER(data);
	if (e == OBS_FRONTEND_EVENT_FINISHED_LOADING) start_bridge();
	if (e == OBS_FRONTEND_EVENT_EXIT) stop_bridge();
}
#endif
bool obs_module_load(void)
{
#ifdef _WIN32
	obs_frontend_add_tools_menu_item("Maengcom Launcher", menu, NULL);
	obs_frontend_add_event_callback(event, NULL);
#endif
	return true;
}
void obs_module_unload(void)
{
#ifdef _WIN32
	stop_bridge();
	obs_frontend_remove_event_callback(event, NULL);
#endif
}
