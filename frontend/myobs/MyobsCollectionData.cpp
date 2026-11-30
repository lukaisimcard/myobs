/* myobs: per scene collection data for myobs docks (Downstream Keyer, Auto Switcher...).
 * Each feature registers a key; its object is stored under "modules" in the collection json
 * through the frontend save callback. The collection that was loaded before MyobsInit ran is read
 * straight from its file. Load is called with nullptr when the collection is being unloaded. */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>

#include <vector>

using namespace std;

namespace myobs {

namespace {

struct Handler {
	string key;
	function<void(obs_data_t *)> load;
	function<void(obs_data_t *)> save;
};

vector<Handler> handlers;
bool registered = false;

void SaveCb(obs_data_t *data, bool saving, void *)
{
	for (Handler &h : handlers) {
		if (saving) {
			OBSDataAutoRelease obj = obs_data_create();
			h.save(obj);
			obs_data_set_obj(data, h.key.c_str(), obj);
		} else {
			OBSDataAutoRelease obj = obs_data_get_obj(data, h.key.c_str());
			if (!obj)
				obj = obs_data_create();
			h.load(obj);
		}
	}
}

void EventCb(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP || event == OBS_FRONTEND_EVENT_EXIT) {
		for (Handler &h : handlers)
			h.load(nullptr);
	}
}

} // namespace

void AddCollectionData(OBSBasic *main, const char *key, function<void(obs_data_t *)> load,
		       function<void(obs_data_t *)> save)
{
	if (!registered) {
		registered = true;
		obs_frontend_add_save_callback(SaveCb, nullptr);
		obs_frontend_add_event_callback(EventCb, nullptr);
	}
	handlers.push_back({key, load, save});

	/* the current collection was loaded before this feature existed: read it from its file */
	string path = main->GetCurrentSceneCollection().getFilePathString();
	OBSDataAutoRelease file = path.empty() ? nullptr : obs_data_create_from_json_file_safe(path.c_str(), "bak");
	OBSDataAutoRelease modules = file ? obs_data_get_obj(file, "modules") : nullptr; /* save callbacks live here */
	OBSDataAutoRelease obj = modules ? obs_data_get_obj(modules, key) : nullptr;
	if (!obj)
		obj = obs_data_create();
	load(obj);
}

} // namespace myobs
