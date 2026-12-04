sudo apt-get update && sudo apt-get install -y clang-format-19 && python3 - <<'PY'
from pathlib import Path
import json
import subprocess

p = Path("src/plugin-main.c")
b = Path("buildspec.json")
s = p.read_text(encoding="utf-8")
spec = json.loads(b.read_text(encoding="utf-8"))

if spec.get("version") != "0.3.2":
    raise SystemExit("Expected version 0.3.2")

def replace(old, new):
    global s
    if s.count(old) != 1:
        raise SystemExit("Source mismatch")
    s = s.replace(old, new, 1)

replace(
    "static bool target_match(struct target_ctx *ctx, const char *name)",
    """static void append_state(struct target_ctx *ctx,
        const char *name, const char *key, bool state)
{
    obs_data_t *entry = obs_data_create();
    obs_data_set_string(entry, "name", name);
    obs_data_set_bool(entry, key, state);
    obs_data_array_push_back(ctx->array, entry);
    obs_data_release(entry);
}

static bool target_match(struct target_ctx *ctx, const char *name)"""
)

replace(
    "if (target_match(ctx, label)) obs_source_set_enabled(filter, !obs_source_enabled(filter));",
    """if (!ctx->target)
        append_state(ctx, label, "enabled", obs_source_enabled(filter));
    else if (target_match(ctx, label))
        obs_source_set_enabled(filter, !obs_source_enabled(filter));"""
)

replace(
    "if (n >= 0 && n < (int)sizeof(label) && target_match(ctx, label))\n   obs_sceneitem_set_visible(item, !obs_sceneitem_visible(item));",
    """if (n >= 0 && n < (int)sizeof(label)) {
        if (!ctx->target)
            append_state(ctx, label, "visible", obs_sceneitem_visible(item));
        else if (target_match(ctx, label))
            obs_sceneitem_set_visible(item, !obs_sceneitem_visible(item));
    }"""
)

replace(
    "if (n < 0 || n >= (int)sizeof(label) || !target_match(ctx, label)) continue;",
    """if (n < 0 || n >= (int)sizeof(label))
        continue;

    if (!ctx->target) {
        obs_data_t *entry = obs_data_create();
        obs_data_set_string(entry, "name", label);

        if (ctx->kind == 2) {
            obs_data_set_bool(entry, "muted", obs_source_muted(source));
            obs_data_set_double(entry, "volume", obs_source_get_volume(source));
        } else {
            obs_data_set_int(entry, "mediaState", obs_source_media_get_state(source));
            obs_data_set_bool(entry, "playing",
                obs_source_media_get_state(source) == OBS_MEDIA_STATE_PLAYING);
        }

        obs_data_array_push_back(ctx->array, entry);
        obs_data_release(entry);
        continue;
    }

    if (!target_match(ctx, label))
        continue;"""
)

replace(
    "static void dispatch(const char *request)",
    """static void live_status(obs_data_t *reply)
{
    recording_status(reply);

    obs_data_set_bool(reply, "streaming",
        obs_frontend_streaming_active());
    obs_data_set_bool(reply, "virtualcam",
        obs_frontend_virtualcam_active());
    obs_data_set_bool(reply, "replay",
        obs_frontend_replay_buffer_active());
    obs_data_set_bool(reply, "studio",
        obs_frontend_preview_program_mode_active());

    obs_source_t *current = obs_frontend_get_current_scene();

    if (current) {
        obs_data_set_string(reply, "current",
            obs_source_get_name(current));
        obs_source_release(current);
    }
}

static void dispatch(const char *request)"""
)

replace(
    '} else if (strcmp(request, "STATUS") == 0) {\n\t\trecording_status(reply);',
    """} else if (strcmp(request, "STATUS") == 0) {
        live_status(reply);

    } else if (strcmp(request, "STATE") == 0) {
        live_status(reply);
        action_targets(reply, "visibility", NULL, 1);
        action_targets(reply, "audio", NULL, 2);
        action_targets(reply, "filters", NULL, 3);
        action_targets(reply, "media", NULL, 4);"""
)

replace(
    '} else if (strcmp(request, "SCENES") == 0) {\n\t\trecording_status(reply);',
    """} else if (strcmp(request, "SCENES") == 0) {
        live_status(reply);"""
)

s = s.replace("0.3.2", "0.3.3")
spec["version"] = "0.3.3"

formatted = subprocess.run(
    ["clang-format-19",
     "--assume-filename=" + str(p.resolve())],
    input=s,
    text=True,
    capture_output=True,
    check=True
).stdout

p.write_text(formatted, encoding="utf-8")
b.write_text(
    json.dumps(spec, ensure_ascii=False, indent=4) + "\n",
    encoding="utf-8"
)

print("Maengcom OBS Plugin V0.3.3 source updated.")
PY
