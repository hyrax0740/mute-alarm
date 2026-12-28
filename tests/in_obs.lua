-- Test helper that runs inside a separate, portable OBS. It builds the sources and runs the Lua lines that
-- tests/in_obs.py writes to cmd.txt. Not part of the plugin.
obs = obslua
local dir = script_path()
local seen = 0

function add(kind, name, key, value)
	if obs.obs_get_source_by_name(name) ~= nil then return end
	local s = obs.obs_data_create()
	obs.obs_data_set_string(s, key, value)
	local source = obs.obs_source_create(kind, name, s, nil)
	local scene_source = obs.obs_frontend_get_current_scene()
	obs.obs_scene_add(obs.obs_scene_from_source(scene_source), source)
	obs.obs_source_release(scene_source)
	obs.obs_source_release(source)
	obs.obs_data_release(s)
end
function mute(name, on)
	local s = obs.obs_get_source_by_name(name)
	obs.obs_source_set_muted(s, on)
	obs.obs_source_release(s)
end
function push_to_talk(name, on)
	local s = obs.obs_get_source_by_name(name)
	obs.obs_source_enable_push_to_talk(s, on)
	obs.obs_source_release(s)
end
function setting(name, key, value)
	local s = obs.obs_get_source_by_name(name)
	local d = obs.obs_data_create()
	obs.obs_data_set_string(d, key, value)
	obs.obs_source_update(s, d)
	obs.obs_data_release(d)
	obs.obs_source_release(s)
end
function show(name, on)
	local scene_source = obs.obs_frontend_get_current_scene()
	obs.obs_sceneitem_set_visible(obs.obs_scene_find_source(obs.obs_scene_from_source(scene_source), name), on)
	obs.obs_source_release(scene_source)
end
local function poll()
	local f = io.open(dir .. "cmd.txt", "r")
	if not f then return end
	local n = 0
	for line in f:lines() do
		n = n + 1
		if n > seen then
			seen = n
			local fn, err = loadstring(line)
			local ok, err2 = false, err
			if fn then ok, err2 = pcall(fn) end
			obs.script_log(obs.LOG_INFO, "step " .. n .. (ok and " ok" or (" FAILED " .. tostring(err2))))
		end
	end
	f:close()
end
function script_load()
	local f = io.open(dir .. "cmd.txt", "r") -- lines from before a scene collection change are already done
	if f then
		for _ in f:lines() do seen = seen + 1 end
		f:close()
	end
	obs.timer_add(poll, 50)
end
