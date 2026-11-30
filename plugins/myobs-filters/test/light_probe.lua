-- Probe for the Virtual Key Light properties (attached by make_light_collection.py to light-props):
-- builds the properties, runs the modified callbacks (preset and palette) and logs the results.
obs = obslua
local done = false

local function log(fmt, ...)
	obs.script_log(obs.LOG_INFO, string.format("[light-probe] " .. fmt, ...))
end

local function probe()
	if done then
		return
	end
	done = true
	local src = obs.obs_get_source_by_name("Props")
	if src == nil then
		log("no source")
		return
	end
	local f = obs.obs_source_get_filter_by_name(src, "KeyLight")
	local props = obs.obs_source_properties(f)
	local s = obs.obs_source_get_settings(f)
	local preset = obs.obs_properties_get(props, "preset")
	log("presets %d, light2 group %s, shading %s", obs.obs_property_list_item_count(preset),
		tostring(obs.obs_properties_get(props, "l2_on") ~= nil), tostring(obs.obs_properties_get(props, "shading_group") ~= nil))

	-- palette on light 2
	obs.obs_data_set_string(s, "l2_palette", "Club")
	obs.obs_properties_apply_settings(props, s)
	log("palette Club -> l2 stops %d mode %d color4 %08x palette '%s'", obs.obs_data_get_int(s, "l2_stops"),
		obs.obs_data_get_int(s, "l2_color_mode"), obs.obs_data_get_int(s, "l2_color4"),
		obs.obs_data_get_string(s, "l2_palette"))
	local c3 = obs.obs_properties_get(props, "l2_color3")
	log("l2_color3 visible %s, l2_kelvin visible %s", tostring(obs.obs_property_visible(c3)),
		tostring(obs.obs_property_visible(obs.obs_properties_get(props, "l2_kelvin"))))

	-- preset through the dropdown
	obs.obs_data_set_string(s, "preset", "Candle")
	obs.obs_properties_apply_settings(props, s)
	log("preset Candle -> l1_type %d kelvin %.0f anim %d shadow %.0f l2_on %s applied '%s'",
		obs.obs_data_get_int(s, "l1_type"), obs.obs_data_get_double(s, "l1_kelvin"),
		obs.obs_data_get_int(s, "l1_anim"), obs.obs_data_get_double(s, "shadow"),
		tostring(obs.obs_data_get_bool(s, "l2_on")), obs.obs_data_get_string(s, "applied_preset"))
	obs.obs_source_update(f, s)

	obs.obs_data_release(s)
	obs.obs_properties_destroy(props)
	obs.obs_source_release(f)
	obs.obs_source_release(src)
end

function script_load(settings)
	obs.timer_add(probe, 3000)
end
