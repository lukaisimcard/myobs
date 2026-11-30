-- myobs VFX runtime test. Attached to the "vfx-test" collection by vfx_test_setup.py.
-- Builds a 3x3 grid of test images with every myobs-vfx filter, takes program
-- screenshots, exercises shader hot reload (good -> broken -> fixed) and runs the
-- three 3D transitions with a screenshot in the middle of each.
obs = obslua

local cache = nil
local tick = 0
local grid, sceneb
local shake_filter

local function log(s)
	obs.script_log(obs.LOG_INFO, "[vfx-test] " .. s)
end

local function write_file(path, text)
	local f = io.open(path, "w")
	f:write(text)
	f:close()
end

local good_shader = [[
float4 mainImage(VertData v_in) : TARGET
{
	float2 uv = v_in.uv;
	uv.x += sin(uv.y * 20.0 + elapsed_time * 4.0) * 0.03 * param1;
	return image.Sample(textureSampler, uv);
}
]]

local broken_shader = [[
float4 mainImage(VertData v_in) : TARGET
{
	return this_does_not_exist(v_in.uv);
}
]]

local fixed_shader = [[
float4 mainImage(VertData v_in) : TARGET
{
	float4 c = image.Sample(textureSampler, v_in.uv);
	return float4(c.a - c.rgb, c.a);
}
]]

local function new_source(id, name, setter)
	local s = obs.obs_data_create()
	if setter then
		setter(s)
	end
	local src = obs.obs_source_create(id, name, s, nil)
	obs.obs_data_release(s)
	return src
end

local function add_filter(src, id, name, setter)
	local f = new_source(id, name, setter)
	obs.obs_source_filter_add(src, f)
	return f
end

local function add_image(scene, name, file, x, y)
	local src = new_source("image_source", name, function(s)
		obs.obs_data_set_string(s, "file", file)
	end)
	local item = obs.obs_scene_add(scene, src)
	local pos = obs.vec2()
	pos.x = x
	pos.y = y
	obs.obs_sceneitem_set_pos(item, pos)
	return src
end

local function add_at(scene, src, x, y)
	local item = obs.obs_scene_add(scene, src)
	local pos = obs.vec2()
	pos.x = x
	pos.y = y
	obs.obs_sceneitem_set_pos(item, pos)
end

local move_a, move_b

local function build_move()
	local img = cache .. "test.png"
	local a = obs.obs_scene_create("VFX Move A")
	move_a = obs.obs_scene_get_source(a)
	local src = add_image(a, "mv1", img, 40, 40)
	local item = obs.obs_scene_find_source(a, "mv1")
	local crop = obs.obs_sceneitem_crop()
	crop.left = 100
	crop.right = 100
	obs.obs_sceneitem_set_crop(item, crop)
	local b = obs.obs_scene_create("VFX Move B")
	move_b = obs.obs_scene_get_source(b)
	obs.obs_scene_add(b, src)
	obs.obs_source_release(src)
	item = obs.obs_scene_find_source(b, "mv1")
	local pos = obs.vec2()
	pos.x = 1100
	pos.y = 500
	obs.obs_sceneitem_set_pos(item, pos)
	local sc = obs.vec2()
	sc.x = 1.2
	sc.y = 1.2
	obs.obs_sceneitem_set_scale(item, sc)
	obs.obs_sceneitem_set_rot(item, 30)
	obs.obs_source_release(add_image(a, "mv_only_a", cache .. "test_b.png", 1200, 60))
	obs.obs_source_release(add_image(b, "mv_only_b", cache .. "test_b.png", 60, 600))
end

local anim_scene

local function build_anim()
	local img = cache .. "test.png"
	local a = obs.obs_scene_create("VFX Anim")
	anim_scene = obs.obs_scene_get_source(a)
	local specs = {
		{"an bounce", 100, 100, 0, 1, 200},
		{"an spin", 1100, 100, 4, 0, 40},
		{"an coin", 100, 600, 5, 0, 40},
		{"an custom", 1100, 600, 12, 0, 40},
	}
	for _, sp in ipairs(specs) do
		local s = add_image(a, sp[1], img, sp[2], sp[3])
		obs.obs_source_release(add_filter(s, "myobs_animate_filter", "Animate", function(d)
			obs.obs_data_set_int(d, "preset", sp[4])
			obs.obs_data_set_int(d, "pivot", sp[5])
			obs.obs_data_set_double(d, "amount", sp[6])
			obs.obs_data_set_double(d, "duration", 1.7)
			obs.obs_data_set_string(d, "keyframes", "0: 0 0 1 0 1\n50%: 200 -80 0.6 45 0.5\n1: 0 0 1 0 1")
		end))
		obs.obs_source_release(s)
	end
end

local function build()
	local img = cache .. "test.png"
	local g = obs.obs_scene_create("VFX Grid")
	grid = obs.obs_scene_get_source(g)

	local s
	s = add_image(g, "t3d", img, 0, 0)
	obs.obs_source_release(add_filter(s, "myobs_transform3d_filter", "3D", function(d)
		obs.obs_data_set_double(d, "yaw", -35)
		obs.obs_data_set_double(d, "pitch", 15)
		obs.obs_data_set_double(d, "zoom", 0.8)
	end))
	obs.obs_source_release(s)

	s = add_image(g, "glitch", img, 640, 0)
	obs.obs_source_release(add_filter(s, "myobs_glitch_filter", "Glitch", function(d)
		obs.obs_data_set_double(d, "strength", 100)
		obs.obs_data_set_double(d, "frequency", 100)
	end))
	obs.obs_source_release(s)

	s = add_image(g, "vhs", img, 1280, 0)
	obs.obs_source_release(add_filter(s, "myobs_vhs_filter", "VHS", nil))
	obs.obs_source_release(s)

	s = add_image(g, "pixelate", img, 0, 360)
	obs.obs_source_release(add_filter(s, "myobs_pixelate_filter", "Pixelate", function(d)
		obs.obs_data_set_double(d, "pixel_size", 20)
		obs.obs_data_set_double(d, "gap", 10)
	end))
	obs.obs_source_release(s)

	s = add_image(g, "bloom", img, 640, 360)
	obs.obs_source_release(add_filter(s, "myobs_bloom_filter", "Bloom", function(d)
		obs.obs_data_set_double(d, "threshold", 70)
		obs.obs_data_set_double(d, "intensity", 2.5)
		obs.obs_data_set_double(d, "radius", 60)
	end))
	obs.obs_source_release(s)

	s = add_image(g, "shake", img, 1280, 360)
	shake_filter = add_filter(s, "myobs_shake_filter", "Shake", function(d)
		obs.obs_data_set_double(d, "handheld", 100)
		obs.obs_data_set_double(d, "zoom", 60)
		obs.obs_data_set_double(d, "zoom_duration", 3)
	end)
	obs.obs_source_release(s)

	write_file(cache .. "test.shader", good_shader)
	s = add_image(g, "shader", img, 0, 720)
	obs.obs_source_release(add_filter(s, "myobs_shader_filter", "Shader", function(d)
		obs.obs_data_set_string(d, "file", cache .. "test.shader")
		obs.obs_data_set_double(d, "param1", 1.0)
	end))
	obs.obs_source_release(s)

	local media = new_source("ffmpeg_source", "testaudio", function(d)
		obs.obs_data_set_string(d, "local_file", cache .. "test.wav")
		obs.obs_data_set_bool(d, "looping", true)
	end)
	add_at(g, media, 0, 0)
	obs.obs_source_release(media)

	local viz = new_source("myobs_audio_visualizer", "viz bars", function(d)
		obs.obs_data_set_string(d, "audio_source", "testaudio")
		obs.obs_data_set_int(d, "width", 640)
		obs.obs_data_set_int(d, "height", 360)
	end)
	add_at(g, viz, 640, 720)
	obs.obs_source_release(viz)

	viz = new_source("myobs_audio_visualizer", "viz circle", function(d)
		obs.obs_data_set_string(d, "audio_source", "testaudio")
		obs.obs_data_set_int(d, "mode", 2)
		obs.obs_data_set_int(d, "width", 640)
		obs.obs_data_set_int(d, "height", 360)
	end)
	add_at(g, viz, 1280, 720)
	obs.obs_source_release(viz)

	local b = obs.obs_scene_create("VFX B")
	sceneb = obs.obs_scene_get_source(b)
	local bs = new_source("image_source", "bimg", function(d)
		obs.obs_data_set_string(d, "file", cache .. "test_b.png")
	end)
	local item = obs.obs_scene_add(b, bs)
	local sc = obs.vec2()
	sc.x = 3
	sc.y = 3
	obs.obs_sceneitem_set_scale(item, sc)
	obs.obs_source_release(bs)

	build_move()
	build_anim()
	obs.obs_frontend_set_current_scene(grid)
	log("built")
end

local function find_transition(id)
	local list = obs.obs_frontend_get_transitions()
	local found = nil
	for _, t in ipairs(list) do
		if obs.obs_source_get_unversioned_id(t) == id then
			found = t
		end
	end
	if found then
		obs.obs_frontend_set_current_transition(found)
	else
		log("transition not found: " .. id)
	end
	obs.source_list_release(list)
	return found ~= nil
end

local function press_punch()
	local props = obs.obs_source_properties(shake_filter)
	local p = obs.obs_properties_get(props, "test_punch")
	if p then
		obs.obs_property_button_clicked(p, shake_filter)
		log("punch pressed")
	else
		log("punch button not found")
	end
	obs.obs_properties_destroy(props)
end

local function step()
	tick = tick + 1
	if tick == 3 then
		build()
	elseif tick == 6 then
		press_punch()
	elseif tick == 7 then
		log("screenshot grid")
		obs.obs_frontend_take_screenshot()
	elseif tick == 8 then
		write_file(cache .. "test.shader", broken_shader)
		log("wrote broken shader")
	elseif tick == 10 then
		write_file(cache .. "test.shader", fixed_shader)
		log("wrote fixed shader")
	elseif tick == 12 then
		log("screenshot grid2")
		obs.obs_frontend_take_screenshot()
	elseif tick == 13 then
		obs.obs_frontend_set_transition_duration(4000)
		if find_transition("myobs_cube_transition") then
			obs.obs_frontend_set_current_scene(sceneb)
		end
	elseif tick == 15 then
		log("screenshot cube")
		obs.obs_frontend_take_screenshot()
	elseif tick == 18 then
		if find_transition("myobs_flip_transition") then
			obs.obs_frontend_set_current_scene(grid)
		end
	elseif tick == 19 or tick == 21 then
		log("screenshot flip")
		obs.obs_frontend_take_screenshot()
	elseif tick == 23 then
		if find_transition("myobs_zoom_transition") then
			obs.obs_frontend_set_current_scene(sceneb)
		end
	elseif tick == 25 then
		log("screenshot zoom")
		obs.obs_frontend_take_screenshot()
	elseif tick == 28 then
		if find_transition("myobs_move_transition") then
			obs.obs_frontend_set_current_scene(move_a)
		end
	elseif tick == 33 then
		obs.obs_frontend_set_current_scene(move_b)
	elseif tick == 35 then
		log("screenshot move")
		obs.obs_frontend_take_screenshot()
	elseif tick == 38 then
		log("screenshot move end")
		obs.obs_frontend_take_screenshot()
	elseif tick == 39 then
		if find_transition("myobs_pagecurl_transition") then
			obs.obs_frontend_set_current_scene(grid)
		end
	elseif tick == 41 then
		log("screenshot curl")
		obs.obs_frontend_take_screenshot()
	elseif tick == 44 then
		if find_transition("myobs_shatter_transition") then
			obs.obs_frontend_set_current_scene(sceneb)
		end
	elseif tick == 45 or tick == 46 then
		log("screenshot shatter")
		obs.obs_frontend_take_screenshot()
	elseif tick == 48 then
		if find_transition("myobs_cube_transition") then
			obs.obs_frontend_set_transition_duration(300)
			obs.obs_frontend_set_current_scene(anim_scene)
		end
	elseif tick == 50 then
		log("screenshot anim")
		obs.obs_frontend_take_screenshot()
	elseif tick == 51 then
		log("screenshot anim2")
		obs.obs_frontend_take_screenshot()
	elseif tick == 52 then
		log("done")
		obs.remove_current_callback()
	end
end

function script_description()
	return "myobs VFX runtime test"
end

function script_load(settings)
	cache = script_path() .. "../../.cache/vfx/"
	log("loaded, cache=" .. cache)
	obs.timer_add(step, 1000)
end

function script_unload()
	if shake_filter then
		obs.obs_source_release(shake_filter)
	end
end
