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
MODULE_EXPORT const char *obs_module_description(void)
{
	return "Maengcom local OBS bridge";
}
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

static bool recording_can_pause(void)
{
	obs_output_t *output = obs_frontend_get_recording_output();
	bool can_pause = output && obs_output_can_pause(output);
	if (output)
		obs_output_release(output);
	return can_pause;
}

static void recording_status(obs_data_t *reply)
{
	bool active = obs_frontend_recording_active();
	obs_data_set_bool(reply, "recording", active);
	obs_data_set_bool(reply, "paused", active && obs_frontend_recording_paused());
	obs_data_set_bool(reply, "canPause", active && recording_can_pause());
}

/* Enumerate targets on the OBS UI thread. Names are matched exactly. */
struct target_ctx {
	obs_data_array_t *array;
	const char *target;
	int kind;
	bool found;
	const char *scene_name;
};
static void append_state(struct target_ctx *ctx, const char *name, const char *key, bool state)
{
	obs_data_t *entry = obs_data_create();
	obs_data_set_string(entry, "name", name);
	obs_data_set_bool(entry, key, state);
	obs_data_array_push_back(ctx->array, entry);
	obs_data_release(entry);
}
static bool target_match(struct target_ctx *ctx, const char *name)
{
	if (!ctx->target) {
		append_name(ctx->array, name);
		return false;
	}
	if (ctx->found || strcmp(ctx->target, name) != 0)
		return false;
	ctx->found = true;
	return true;
}
static void filter_target(obs_source_t *parent, obs_source_t *filter, void *param)
{
	struct target_ctx *ctx = param;
	char label[4096];
	int n = snprintf(label, sizeof(label), "%s / %s", obs_source_get_name(parent), obs_source_get_name(filter));
	if (n < 0 || n >= (int)sizeof(label))
		return;
	if (!ctx->target)
		append_state(ctx, label, "enabled", obs_source_enabled(filter));
	else if (target_match(ctx, label))
		obs_source_set_enabled(filter, !obs_source_enabled(filter));
}
static bool scene_item_target(obs_scene_t *scene, obs_sceneitem_t *item, void *param)
{
	UNUSED_PARAMETER(scene);
	struct target_ctx *ctx = param;
	obs_source_t *source = obs_sceneitem_get_source(item);
	char label[4096];
	int n = snprintf(label, sizeof(label), "%s / %s [%lld]", ctx->scene_name, obs_source_get_name(source),
			 (long long)obs_sceneitem_get_id(item));
	if (n >= 0 && n < (int)sizeof(label)) {
		if (!ctx->target)
			append_state(ctx, label, "visible", obs_sceneitem_visible(item));
		else if (target_match(ctx, label))
			obs_sceneitem_set_visible(item, !obs_sceneitem_visible(item));
	}
	if (obs_sceneitem_is_group(item))
		obs_sceneitem_group_enum_items(item, scene_item_target, ctx);
	return !ctx->found;
}
static bool source_target(obs_source_t *source, struct target_ctx *ctx)
{
	const char *name = obs_source_get_name(source);
	if (!name)
		return true;
	uint32_t flags = obs_source_get_output_flags(source);
	if (ctx->kind == 3) {
		obs_source_enum_filters(source, filter_target, ctx);
	} else if ((ctx->kind == 2 && (flags & OBS_SOURCE_AUDIO)) ||
		   (ctx->kind == 4 && (flags & OBS_SOURCE_CONTROLLABLE_MEDIA))) {
		const char *audio[] = {"Mute toggle", "Volume +5%", "Volume -5%"};
		const char *media[] = {"Play / Pause", "Stop", "Restart"};
		for (int i = 0; i < 3; i++) {
			char label[4096];
			int n = snprintf(label, sizeof(label), "%s / %s", name, ctx->kind == 2 ? audio[i] : media[i]);
			if (n < 0 || n >= (int)sizeof(label))
				continue;
			if (!ctx->target) {
				obs_data_t *entry = obs_data_create();
				obs_data_set_string(entry, "name", label);
				if (ctx->kind == 2) {
					obs_data_set_bool(entry, "muted", obs_source_muted(source));
					obs_data_set_double(entry, "volume", obs_source_get_volume(source));
				} else {
					enum obs_media_state state = obs_source_media_get_state(source);
					obs_data_set_int(entry, "mediaState", (long long)state);
					obs_data_set_bool(entry, "playing", state == OBS_MEDIA_STATE_PLAYING);
				}
				obs_data_array_push_back(ctx->array, entry);
				obs_data_release(entry);
				continue;
			}
			if (!target_match(ctx, label))
				continue;
			if (ctx->kind == 2) {
				if (i == 0)
					obs_source_set_muted(source, !obs_source_muted(source));
				else {
					float v = obs_source_get_volume(source) + (i == 1 ? 0.05f : -0.05f);
					obs_source_set_volume(source, v < 0 ? 0 : (v > 1 ? 1 : v));
				}
			} else if (i == 0) {
				bool playing = obs_source_media_get_state(source) == OBS_MEDIA_STATE_PLAYING;
				obs_source_media_play_pause(source, playing);
			} else if (i == 1)
				obs_source_media_stop(source);
			else
				obs_source_media_restart(source);
		}
	}
	return !ctx->found;
}
static bool enum_target_source(void *param, obs_source_t *source)
{
	return source_target(source, param);
}
static bool action_targets(obs_data_t *reply, const char *key, const char *target, int kind)
{
	struct target_ctx ctx = {obs_data_array_create(), target, kind, false, NULL};
	if (kind == 1 || kind == 3) {
		struct obs_frontend_source_list list = {0};
		obs_frontend_get_scenes(&list);
		for (size_t i = 0; i < list.sources.num && !ctx.found; i++) {
			obs_source_t *source = list.sources.array[i];
			if (kind == 1) {
				ctx.scene_name = obs_source_get_name(source);
				obs_scene_enum_items(obs_scene_from_source(source), scene_item_target, &ctx);
			} else
				source_target(source, &ctx);
		}
		obs_frontend_source_list_free(&list);
	}
	if (kind != 1 && !ctx.found)
		obs_enum_sources(enum_target_source, &ctx);
	if (!target)
		obs_data_set_array(reply, key, ctx.array);
	obs_data_array_release(ctx.array);
	return !target || ctx.found;
}

static void live_status(obs_data_t *reply)
{
	recording_status(reply);
	obs_data_set_bool(reply, "streaming", obs_frontend_streaming_active());
	obs_data_set_bool(reply, "virtualcam", obs_frontend_virtualcam_active());
	obs_data_set_bool(reply, "replay", obs_frontend_replay_buffer_active());
	obs_data_set_bool(reply, "studio", obs_frontend_preview_program_mode_active());
	obs_source_t *current = obs_frontend_get_current_scene();
	if (current) {
		obs_data_set_string(reply, "current", obs_source_get_name(current));
		obs_source_release(current);
	}
}
static void dispatch(const char *request)
{
	obs_data_t *reply = obs_data_create();
	bool ok = true;
	obs_data_set_string(reply, "version", "0.3.3");
	if (strcmp(request, "PING") == 0) {
		/* version identifies the bridge protocol */
	} else if (strcmp(request, "STATUS") == 0) {
		live_status(reply);
	} else if (strcmp(request, "STATE") == 0) {
		live_status(reply);
		action_targets(reply, "visibility", NULL, 1);
		action_targets(reply, "audio", NULL, 2);
		action_targets(reply, "filters", NULL, 3);
		action_targets(reply, "media", NULL, 4);
	} else if (strcmp(request, "SCENES") == 0) {
		live_status(reply);
		source_list(reply, "scenes", NULL, false);
		action_targets(reply, "visibility", NULL, 1);
		action_targets(reply, "audio", NULL, 2);
		action_targets(reply, "filters", NULL, 3);
		action_targets(reply, "media", NULL, 4);
		source_list(reply, "transitions", NULL, true);
		string_list(reply, "collections", NULL, false);
		string_list(reply, "profiles", NULL, true);
		obs_source_t *current = obs_frontend_get_current_scene();
		if (current) {
			obs_data_set_string(reply, "current", obs_source_get_name(current));
			obs_source_release(current);
		}
	} else if (strncmp(request, "VISIBILITY\t", 11) == 0) {
		ok = action_targets(reply, "visibility", request + 11, 1);
	} else if (strncmp(request, "AUDIO\t", 6) == 0) {
		ok = action_targets(reply, "audio", request + 6, 2);
	} else if (strncmp(request, "FILTER\t", 7) == 0) {
		ok = action_targets(reply, "filters", request + 7, 3);
	} else if (strncmp(request, "MEDIA\t", 6) == 0) {
		ok = action_targets(reply, "media", request + 6, 4);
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
		if (!obs_frontend_recording_active()) {
			obs_data_set_string(reply, "result", "NOT_RECORDING");
		} else if (!recording_can_pause()) {
			obs_data_set_string(reply, "result", "PAUSE_UNAVAILABLE");
		} else {
			obs_frontend_recording_pause(!obs_frontend_recording_paused());
			obs_data_set_string(reply, "result", "REQUESTED");
		}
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
	UNUSED_PARAMETER(hwnd);
	UNUSED_PARAMETER(msg);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(time);
	if (pipe_handle == INVALID_HANDLE_VALUE)
		return;
	if (!client_connected) {
		if (ConnectNamedPipe(pipe_handle, NULL) || GetLastError() == ERROR_PIPE_CONNECTED)
			client_connected = true;
		else {
			if (GetLastError() == ERROR_NO_DATA)
				reset_client();
			return;
		}
	}
	DWORD available = 0;
	if (!PeekNamedPipe(pipe_handle, NULL, 0, NULL, &available, NULL)) {
		reset_client();
		return;
	}
	if (response_size) {
		DWORD written = 0;
		if (!WriteFile(pipe_handle, response, response_size, &written, NULL) || written != response_size) {
			reset_client();
			return;
		}
		response_size = 0;
		return;
	}
	if (!available)
		return;
	char request[LIMIT];
	DWORD count = 0;
	if (available >= LIMIT || !ReadFile(pipe_handle, request, LIMIT - 1, &count, NULL) || !count ||
	    memchr(request, 0, count)) {
		reset_client();
		return;
	}
	request[count] = 0;
	dispatch(request);
}
static void stop_bridge(void)
{
	if (timer_id) {
		KillTimer(NULL, timer_id);
		timer_id = 0;
	}
	if (pipe_handle != INVALID_HANDLE_VALUE) {
		CloseHandle(pipe_handle);
		pipe_handle = INVALID_HANDLE_VALUE;
	}
	client_connected = false;
	response_size = 0;
}
static void start_bridge(void)
{
	if (pipe_handle != INVALID_HANDLE_VALUE)
		return;
	HANDLE token = NULL;
	DWORD size = 0;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
		return;
	GetTokenInformation(token, TokenUser, NULL, 0, &size);
	TOKEN_USER *user = size ? malloc(size) : NULL;
	LPWSTR sid = NULL;
	if (user && GetTokenInformation(token, TokenUser, user, size, &size))
		ConvertSidToStringSidW(user->User.Sid, &sid);
	free(user);
	CloseHandle(token);
	if (!sid)
		return;
	wchar_t name[256], acl[256];
	int n = swprintf(name, 256, L"\\\\.\\pipe\\MaengcomOBS-%ls", sid);
	int a = swprintf(acl, 256, L"D:P(A;;GA;;;%ls)", sid);
	LocalFree(sid);
	if (n < 0 || a < 0)
		return;
	PSECURITY_DESCRIPTOR sd = NULL;
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl, SDDL_REVISION_1, &sd, NULL))
		return;
	SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE};
	pipe_handle =
		CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
				 PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
				 1, LIMIT, LIMIT, 0, &sa);
	LocalFree(sd);
	if (pipe_handle == INVALID_HANDLE_VALUE) {
		obs_log(LOG_WARNING, "Maengcom pipe creation failed");
		return;
	}
	timer_id = SetTimer(NULL, 0, 35, tick);
	if (!timer_id) {
		stop_bridge();
		return;
	}
	obs_log(LOG_INFO, "Maengcom OBS bridge 0.3.3 ready");
}
static void menu(void *data)
{
	UNUSED_PARAMETER(data);
	MessageBoxW(NULL, timer_id ? L"Maengcom OBS 0.3.3 - Local bridge ready" : L"Local bridge unavailable",
		    L"Maengcom Launcher", MB_OK | MB_ICONINFORMATION);
}
static void event(enum obs_frontend_event e, void *data)
{
	UNUSED_PARAMETER(data);
	if (e == OBS_FRONTEND_EVENT_FINISHED_LOADING)
		start_bridge();
	if (e == OBS_FRONTEND_EVENT_EXIT)
		stop_bridge();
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
