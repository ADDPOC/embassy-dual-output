#include "remote-control.hpp"
#include "obs-websocket-api.h"
#include "plugin-state.hpp"
#include "portrait-canvas.hpp"

#include <obs-module.h>
#include <plugin-support.h>

#include <cctype>
#include <functional>
#include <string>
#include <vector>

#define VENDOR_NAME "embassy-dual-output"

static obs_websocket_vendor vendor = nullptr;

/* ------------------------------------------------------------------------ */
/* Helpers                                                                   */

/* Runs fn on OBS's UI thread and waits for it, so requests never race the
 * dock. obs-websocket calls us from its own thread. */
static void run_on_ui(const std::function<void()> &fn)
{
	if (obs_in_task_thread(OBS_TASK_UI)) {
		fn();
		return;
	}
	auto call = [](void *param) {
		(*static_cast<const std::function<void()> *>(param))();
	};
	obs_queue_task(OBS_TASK_UI, call, (void *)&fn, true);
}

static std::vector<StreamGroup *> pick_groups(const std::string &which)
{
	if (which == "portrait")
		return {&PortraitGroup()};
	if (which == "landscape")
		return {&LandscapeGroup()};
	if (which == "all" || which.empty())
		return {&PortraitGroup(), &LandscapeGroup()};
	return {};
}

static StreamGroup *pick_one(obs_data_t *req, obs_data_t *res)
{
	std::string which = obs_data_get_string(req, "group");
	if (which == "portrait")
		return &PortraitGroup();
	if (which == "landscape")
		return &LandscapeGroup();
	obs_data_set_bool(res, "ok", false);
	obs_data_set_string(res, "error", "Pick a group: portrait or landscape.");
	return nullptr;
}

static void fail(obs_data_t *res, const std::string &error)
{
	obs_data_set_bool(res, "ok", false);
	obs_data_set_string(res, "error", error.c_str());
}

static void ok(obs_data_t *res)
{
	obs_data_set_bool(res, "ok", true);
}

static bool valid_key(const std::string &key, std::string &error)
{
	if (key.empty()) {
		error = "The stream key is empty.";
		return false;
	}
	for (char c : key) {
		if (std::isspace((unsigned char)c)) {
			error = "That doesn't look like a stream key (it has spaces). Copy just the key.";
			return false;
		}
	}
	if (key.rfind("rtmp", 0) == 0) {
		error = "That's a server URL, not a stream key.";
		return false;
	}
	return true;
}

static bool valid_server(const std::string &server, std::string &error)
{
	if (server.empty())
		return true;
	if (server.rfind("rtmp://", 0) != 0 && server.rfind("rtmps://", 0) != 0) {
		error = "The server URL should start with rtmp:// or rtmps://";
		return false;
	}
	return true;
}

static void changed()
{
	SaveStreamSettings();
	ReloadStreamsDock();
}

/* ------------------------------------------------------------------------ */
/* Requests                                                                  */

static void req_get_status(obs_data_t *, obs_data_t *res, void *)
{
	run_on_ui([res]() {
		obs_data_set_string(res, "version", PLUGIN_VERSION);
		obs_data_array_t *groups = obs_data_array_create();
		for (StreamGroup *g : pick_groups("all")) {
			obs_data_t *go = obs_data_create();
			obs_data_set_string(go, "id", g->Id().c_str());
			obs_data_set_string(go, "label", g->Label().c_str());
			obs_data_set_bool(go, "active", g->Active());
			obs_data_set_bool(go, "followMainStream", g->followMainStream);
			obs_data_set_int(go, "videoBitrate", g->videoBitrate);
			obs_data_set_string(go, "encoder", g->encoderId.c_str());

			obs_data_array_t *dests = obs_data_array_create();
			for (size_t i = 0; i < g->destinations.size(); i++) {
				const Destination &d = g->destinations[i];
				obs_data_t *dobj = obs_data_create();
				obs_data_set_int(dobj, "index", (long long)i);
				obs_data_set_string(dobj, "name", d.name.c_str());
				obs_data_set_string(dobj, "server", d.server.c_str());
				obs_data_set_bool(dobj, "enabled", d.enabled);
				/* Never the key itself */
				obs_data_set_bool(dobj, "hasKey", !d.key.empty());
				obs_data_set_string(dobj, "status", g->DestinationStatus(i).c_str());
				obs_data_array_push_back(dests, dobj);
				obs_data_release(dobj);
			}
			obs_data_set_array(go, "destinations", dests);
			obs_data_array_release(dests);
			obs_data_array_push_back(groups, go);
			obs_data_release(go);
		}
		obs_data_set_array(res, "groups", groups);
		obs_data_array_release(groups);

		PortraitCanvas &pc = PortraitCanvas::Get();
		obs_data_array_t *scenes = obs_data_array_create();
		for (const auto &name : pc.SceneNames()) {
			obs_data_t *s = obs_data_create();
			obs_data_set_string(s, "name", name.c_str());
			obs_data_array_push_back(scenes, s);
			obs_data_release(s);
		}
		obs_data_set_array(res, "portraitScenes", scenes);
		obs_data_array_release(scenes);
		obs_data_set_string(res, "portraitScene", pc.CurrentSceneName().c_str());
		ok(res);
	});
}

static void req_start(obs_data_t *req, obs_data_t *res, void *)
{
	std::string which = obs_data_get_string(req, "group");
	run_on_ui([res, which]() {
		auto groups = pick_groups(which);
		if (groups.empty())
			return fail(res, "Pick a group: portrait, landscape or all.");
		std::string errors;
		int started = 0;
		for (StreamGroup *g : groups) {
			if (g->Active()) {
				started++;
				continue;
			}
			bool any = false;
			for (const auto &d : g->destinations)
				any = any || (d.enabled && !d.server.empty() && !d.key.empty());
			if (!any && which == "all")
				continue; /* "all" skips a group that has nothing set up */
			std::string error;
			if (g->Start(error))
				started++;
			else
				errors += (errors.empty() ? "" : " ") + g->Label() + ": " + error;
		}
		ReloadStreamsDock();
		if (!errors.empty())
			return fail(res, errors);
		if (!started)
			return fail(res,
				    "Nothing to start: tick a destination that has a server URL and a stream key.");
		ok(res);
	});
}

static void req_stop(obs_data_t *req, obs_data_t *res, void *)
{
	std::string which = obs_data_get_string(req, "group");
	run_on_ui([res, which]() {
		auto groups = pick_groups(which);
		if (groups.empty())
			return fail(res, "Pick a group: portrait, landscape or all.");
		for (StreamGroup *g : groups)
			g->Stop();
		ReloadStreamsDock();
		ok(res);
	});
}

static void req_set_destination(obs_data_t *req, obs_data_t *res, void *)
{
	run_on_ui([req, res]() {
		StreamGroup *g = pick_one(req, res);
		if (!g)
			return;
		long long index = obs_data_get_int(req, "index");
		if (index < 0 || (size_t)index >= g->destinations.size())
			return fail(res, "That destination no longer exists.");

		bool live = g->Active();
		bool wantsEnabled = obs_data_has_user_value(req, "enabled");
		bool wantsName = obs_data_has_user_value(req, "name");
		bool wantsServer = obs_data_has_user_value(req, "server");
		bool wantsKey = obs_data_has_user_value(req, "key");
		if (live && (wantsEnabled || wantsName || wantsServer))
			return fail(res, "Stop this group first. While it's live only the stream key can change.");

		Destination &d = g->destinations[(size_t)index];
		std::string error;
		std::string server = obs_data_get_string(req, "server");
		if (wantsServer && !valid_server(server, error))
			return fail(res, error);
		std::string key = obs_data_get_string(req, "key");
		if (wantsKey && !valid_key(key, error))
			return fail(res, error);

		if (wantsName)
			d.name = obs_data_get_string(req, "name");
		if (wantsServer)
			d.server = server;
		if (wantsEnabled)
			d.enabled = obs_data_get_bool(req, "enabled");

		bool reconnectOk = true;
		if (wantsKey) {
			/* Pasting a key means "I want this one on" (same as the dock) */
			if (!live && !wantsEnabled)
				d.enabled = true;
			reconnectOk = g->UpdateKey((size_t)index, key, error);
		}
		changed();
		if (!reconnectOk)
			return fail(res, error);
		ok(res);
	});
}

static void req_add_destination(obs_data_t *req, obs_data_t *res, void *)
{
	run_on_ui([req, res]() {
		StreamGroup *g = pick_one(req, res);
		if (!g)
			return;
		if (g->Active())
			return fail(res, "Stop this group first, then add the destination.");
		Destination d;
		d.name = obs_data_get_string(req, "name");
		d.server = obs_data_get_string(req, "server");
		d.key = obs_data_get_string(req, "key");
		std::string error;
		if (!valid_server(d.server, error))
			return fail(res, error);
		if (!d.key.empty() && !valid_key(d.key, error))
			return fail(res, error);
		if (d.name.empty())
			d.name = "New destination";
		d.enabled = !d.key.empty() && !d.server.empty();
		g->destinations.push_back(d);
		changed();
		obs_data_set_int(res, "index", (long long)g->destinations.size() - 1);
		ok(res);
	});
}

static void req_remove_destination(obs_data_t *req, obs_data_t *res, void *)
{
	run_on_ui([req, res]() {
		StreamGroup *g = pick_one(req, res);
		if (!g)
			return;
		if (g->Active())
			return fail(res, "Stop this group first, then remove the destination.");
		long long index = obs_data_get_int(req, "index");
		if (index < 0 || (size_t)index >= g->destinations.size())
			return fail(res, "That destination no longer exists.");
		g->destinations.erase(g->destinations.begin() + index);
		changed();
		ok(res);
	});
}

static void req_set_group(obs_data_t *req, obs_data_t *res, void *)
{
	run_on_ui([req, res]() {
		StreamGroup *g = pick_one(req, res);
		if (!g)
			return;
		bool wantsBitrate = obs_data_has_user_value(req, "videoBitrate");
		if (g->Active() && wantsBitrate)
			return fail(res, "Stop this group first to change the bitrate.");
		if (obs_data_has_user_value(req, "followMainStream"))
			g->followMainStream = obs_data_get_bool(req, "followMainStream");
		if (wantsBitrate) {
			long long kbps = obs_data_get_int(req, "videoBitrate");
			if (kbps < 500 || kbps > 50000)
				return fail(res, "Bitrate must be between 500 and 50000 kbps.");
			g->videoBitrate = (int)kbps;
		}
		changed();
		ok(res);
	});
}

static void req_set_portrait_scene(obs_data_t *req, obs_data_t *res, void *)
{
	std::string scene = obs_data_get_string(req, "scene");
	run_on_ui([res, scene]() {
		if (!PortraitCanvas::Get().SetCurrentScene(scene))
			return fail(res, "There's no portrait scene called \"" + scene + "\".");
		ok(res);
	});
}

/* ------------------------------------------------------------------------ */

void RemoteControlRegister()
{
	vendor = obs_websocket_register_vendor(VENDOR_NAME);
	if (!vendor) {
		obs_log(LOG_INFO, "obs-websocket not found; remote control is off");
		return;
	}

	struct {
		const char *type;
		obs_websocket_request_callback_function fn;
	} requests[] = {
		{"GetStatus", req_get_status},
		{"Start", req_start},
		{"Stop", req_stop},
		{"SetDestination", req_set_destination},
		{"AddDestination", req_add_destination},
		{"RemoveDestination", req_remove_destination},
		{"SetGroup", req_set_group},
		{"SetPortraitScene", req_set_portrait_scene},
	};
	for (const auto &r : requests) {
		if (!obs_websocket_vendor_register_request(vendor, r.type, r.fn, nullptr))
			obs_log(LOG_WARNING, "could not register remote request %s", r.type);
	}
	obs_log(LOG_INFO, "remote control ready (obs-websocket vendor \"%s\")", VENDOR_NAME);
}
