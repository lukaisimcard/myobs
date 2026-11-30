-- Probe for move_zoom_test.py: logs the Picture item transform and the Color Correction
-- saturation every 250 ms, so the Move Source / Move Value runs can be checked in the log.
obs = obslua
local n = 0

local function check_props(src, fname)
	local f = obs.obs_source_get_filter_by_name(src, fname)
	if f == nil then
		return
	end
	local props = obs.obs_source_properties(f)
	local s = obs.obs_source_get_settings(f)
	obs.obs_properties_apply_settings(props, s) -- runs the modified callbacks
	local n = obs.obs_properties_first(props) ~= nil and 1 or 0
	local setting = obs.obs_properties_get(props, "setting")
	local items = setting ~= nil and obs.obs_property_list_item_count(setting) or -1
	obs.script_log(obs.LOG_INFO, string.format("[move-probe] props '%s': %d first, setting list %d", fname, n, items))
	obs.obs_data_release(s)
	obs.obs_properties_destroy(props)
	obs.obs_source_release(f)
end

local function probe()
	n = n + 1
	if n == 2 then
		for _, pair in ipairs({{"Main", "MS"}, {"Main", "MV-color"}, {"Picture", "MV-sat"}, {"Picture", "Scale"},
				{"Display", "Zoom"}}) do
			local src = obs.obs_get_source_by_name(pair[1])
			if src ~= nil then
				check_props(src, pair[2])
				obs.obs_source_release(src)
			end
		end
	end
	local scene_src = obs.obs_get_source_by_name("Main")
	if scene_src ~= nil then
		local scene = obs.obs_scene_from_source(scene_src)
		local item = obs.obs_scene_find_source(scene, "Picture")
		if item ~= nil then
			local pos = obs.vec2()
			obs.obs_sceneitem_get_pos(item, pos)
			local crop = obs.obs_sceneitem_crop()
			obs.obs_sceneitem_get_crop(item, crop)
			obs.script_log(obs.LOG_INFO, string.format("[move-probe] t=%d pos=%.1f,%.1f rot=%.1f crop_l=%d",
				n, pos.x, pos.y, obs.obs_sceneitem_get_rot(item), crop.left))
		end
		obs.obs_source_release(scene_src)
	end
	local pic = obs.obs_get_source_by_name("Picture")
	if pic ~= nil then
		local cc = obs.obs_source_get_filter_by_name(pic, "CC")
		if cc ~= nil then
			local s = obs.obs_source_get_settings(cc)
			obs.script_log(obs.LOG_INFO, string.format("[move-probe] t=%d saturation=%.3f color=%08x", n,
				obs.obs_data_get_double(s, "saturation"), obs.obs_data_get_int(s, "color_multiply")))
			obs.obs_data_release(s)
			obs.obs_source_release(cc)
		end
		obs.obs_source_release(pic)
	end
end

function script_load(settings)
	obs.timer_add(probe, 250)
end
