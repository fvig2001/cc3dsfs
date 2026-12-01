#include "InputRedirection.hpp"

// Reads the gyroscope and accelerometer of a game controller (Joy-Con, Pro Controller, DualShock/DualSense, ...)
// through SDL2 >= 2.0.14, which is the only common library that exposes controller sensors. SDL is only used for
// the sensors: buttons and sticks still come from SFML. All the functions here must be called from one thread.

#if defined(CC3DSFS_USE_SDL2_MOTION)

#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>

#if !SDL_VERSION_ATLEAST(2, 0, 14)
#error "Input redirection motion needs SDL 2.0.14 or newer (game controller sensor API)"
#endif

namespace ir {

namespace {

std::mutex status_mutex;
std::string status_text = "not started yet (needs Input Redirection enabled with a 3DS address)";

void set_status(const std::string &text) {
	std::lock_guard<std::mutex> lock(status_mutex);
	status_text = text;
}

std::string yes_no(bool value) {
	return value ? "yes" : "no";
}

struct SdlMotionState {
	bool initialized = false;
	bool init_failed = false;
	SDL_GameController *controller = nullptr;
	SDL_JoystickID instance_id = -1;
	bool has_gyro = false;
	bool has_accel = false;
	std::chrono::steady_clock::time_point next_scan{};
	// Controllers opened while looking for one with motion sensors. They are kept open and checked again at every
	// scan, because some of them (Switch Pro controllers over Bluetooth, for example) only report their sensors a
	// little after being connected, or not at all when SDL's driver didn't finish setting them up.
	std::map<SDL_JoystickID, SDL_GameController *> candidates;
	// SDL only sets a controller's driver up when SDL starts or when the controller connects, so when nothing
	// reports sensors for a while the joystick part of SDL is restarted, which is the same as restarting the
	// program (and that is what fixed it by hand). The delay grows with every attempt.
	std::chrono::steady_clock::time_point next_restart{};
	std::chrono::steady_clock::time_point last_restart{};
	int restart_count = 0;
	// Which sensors are wanted (see configure_motion_sdl()): the other ones are left off, which saves Bluetooth traffic
	bool want_gyro = true;
	bool want_accel = true;
};

#ifdef CC3DSFS_SDL_RETRY_TIME_DIVISOR
#define RESTART_QUIET_MS (5000 / CC3DSFS_SDL_RETRY_TIME_DIVISOR)
#else
#define RESTART_QUIET_MS 5000
#endif

// Controllers that can't have motion sensors, so there is no point in restarting SDL for them
bool can_never_have_sensors(SDL_GameController *controller) {
	const SDL_GameControllerType type = SDL_GameControllerGetType(controller);
	return (type == SDL_CONTROLLER_TYPE_XBOX360) || (type == SDL_CONTROLLER_TYPE_XBOXONE);
}

// Wait before restarting SDL to look for sensors again, for the first attempts and then every 5 minutes
std::chrono::milliseconds restart_delay(int attempt) {
	static const int seconds[] = {30, 60, 60, 120, 300};
	int value = seconds[std::min(attempt, (int)(sizeof(seconds) / sizeof(seconds[0])) - 1)];
	int divisor = 1;
#ifdef CC3DSFS_SDL_RETRY_TIME_DIVISOR
	divisor = CC3DSFS_SDL_RETRY_TIME_DIVISOR; // Only for tests, to not wait minutes
#endif
	return std::chrono::milliseconds((value * 1000) / divisor);
}

SdlMotionState state;

void close_controller() {
	if(state.controller != nullptr)
		SDL_GameControllerClose(state.controller);
	state.controller = nullptr;
	state.instance_id = -1;
	state.has_gyro = state.has_accel = false;
}

void close_candidates() {
	for(auto &entry : state.candidates)
		SDL_GameControllerClose(entry.second);
	state.candidates.clear();
}

std::string sdl_version_text() {
	SDL_version linked;
	SDL_GetVersion(&linked);
	return "SDL " + std::to_string((int)linked.major) + "." + std::to_string((int)linked.minor) + "." + std::to_string((int)linked.patch);
}

const char *controller_type_name(SDL_GameControllerType type) {
	switch(type) {
		case SDL_CONTROLLER_TYPE_XBOX360: return "Xbox 360/XInput";
		case SDL_CONTROLLER_TYPE_XBOXONE: return "Xbox One";
		case SDL_CONTROLLER_TYPE_PS3: return "PS3";
		case SDL_CONTROLLER_TYPE_PS4: return "PS4";
		case SDL_CONTROLLER_TYPE_PS5: return "PS5";
		case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: return "Switch Pro";
#if SDL_VERSION_ATLEAST(2, 24, 0)
		case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT: return "Joy-Con (L)";
		case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: return "Joy-Con (R)";
		case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return "Joy-Con pair";
#endif
		case SDL_CONTROLLER_TYPE_VIRTUAL: return "virtual";
		default: return "generic/unknown";
	}
}

std::string describe_joysticks() {
	const int count = SDL_NumJoysticks();
	std::string out = sdl_version_text() + " sees " + std::to_string(count) + " joystick(s)";
	for(int i = 0; i < count; i++) {
		const char *name = SDL_JoystickNameForIndex(i);
		char ids[32];
		snprintf(ids, sizeof(ids), "%04X:%04X", (unsigned int)SDL_JoystickGetDeviceVendor(i), (unsigned int)SDL_JoystickGetDeviceProduct(i));
		out += std::string("; [") + std::to_string(i) + "] '" + ((name != nullptr) ? name : "?") + "' (VID:PID " + ids;
		if(!SDL_IsGameController(i)) {
			out += ") is not a game controller for SDL (no mapping)";
			continue;
		}
		const SDL_GameControllerType type = SDL_GameControllerTypeForIndex(i);
		out += std::string(", SDL type: ") + controller_type_name(type) + ")";
		auto it = state.candidates.find(SDL_JoystickGetDeviceInstanceID(i));
		if(it != state.candidates.end()) {
			out += " has no gyroscope/accelerometer (yet)";
			if((type == SDL_CONTROLLER_TYPE_XBOX360) || (type == SDL_CONTROLLER_TYPE_XBOXONE))
				out += " (it shows up as an Xbox/XInput controller, and those have no motion sensors: set the controller or its dongle to its Switch/Pro Controller mode)";
		}
	}
	if(!state.candidates.empty() && (state.next_restart != std::chrono::steady_clock::time_point{})) {
		const auto left = std::chrono::duration_cast<std::chrono::seconds>(state.next_restart - std::chrono::steady_clock::now()).count();
		out += "; checking again, and restarting SDL in " + std::to_string(std::max<long long>(left, 0)) + " s if there are still no sensors (attempt " + std::to_string(state.restart_count + 1) + ")";
	}
	return out;
}

bool init_sdl() {
	if(state.initialized)
		return true;
	if(state.init_failed)
		return false;
	// Sensors keep reporting while cc3dsfs is not the focused window
	SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
	// Buttons by position (A = bottom) on every controller, so Nintendo controllers behave like the others
	SDL_SetHint("SDL_GAMECONTROLLER_USE_BUTTON_LABELS", "0");
	// Joy-Cons are only reachable through HIDAPI on some platforms; these are ignored by SDL if unknown
	// The Switch Pro/Joy-Con/8BitDo (Switch mode) drivers are the ones that expose gyroscope and accelerometer
	SDL_SetHint("SDL_JOYSTICK_HIDAPI", "1");
	SDL_SetHint("SDL_JOYSTICK_HIDAPI_SWITCH", "1");
	SDL_SetHint("SDL_JOYSTICK_HIDAPI_JOY_CONS", "1");
	SDL_SetHint("SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS", "1");
	if(SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_SENSOR | SDL_INIT_EVENTS) != 0) {
		state.init_failed = true;
		set_status(std::string("SDL initialization failed: ") + SDL_GetError());
		return false;
	}
	state.initialized = true;
	return true;
}

// Selects the first controller that has a gyroscope and/or an accelerometer. Controllers without sensors stay open
// as candidates and are looked at again at the next scan.
void scan_for_controller() {
	const int count = SDL_NumJoysticks();
	for(int i = 0; i < count; i++) {
		if(!SDL_IsGameController(i))
			continue;
		const SDL_JoystickID instance_id = SDL_JoystickGetDeviceInstanceID(i);
		SDL_GameController *candidate = nullptr;
		auto known = state.candidates.find(instance_id);
		if(known != state.candidates.end())
			candidate = known->second;
		else {
			candidate = SDL_GameControllerOpen(i);
			if(candidate == nullptr)
				continue;
			state.candidates[instance_id] = candidate;
		}
		const bool gyro = SDL_GameControllerHasSensor(candidate, SDL_SENSOR_GYRO) == SDL_TRUE;
		const bool accel = SDL_GameControllerHasSensor(candidate, SDL_SENSOR_ACCEL) == SDL_TRUE;
		// Without any sensor wanted a controller is only used for its buttons, so it doesn't need to have any
		if((state.want_gyro || state.want_accel) && !gyro && !accel)
			continue;
		if(gyro)
			SDL_GameControllerSetSensorEnabled(candidate, SDL_SENSOR_GYRO, state.want_gyro ? SDL_TRUE : SDL_FALSE);
		if(accel)
			SDL_GameControllerSetSensorEnabled(candidate, SDL_SENSOR_ACCEL, state.want_accel ? SDL_TRUE : SDL_FALSE);
		// This one is used from now on: it is not a candidate anymore and the others are not needed
		state.candidates.erase(instance_id);
		close_candidates();
		state.controller = candidate;
		state.instance_id = instance_id;
		state.has_gyro = gyro;
		state.has_accel = accel;
		state.restart_count = 0;
		state.next_restart = std::chrono::steady_clock::time_point{};
		const char *name = SDL_GameControllerName(candidate);
		set_status(sdl_version_text() + ": using '" + ((name != nullptr) ? name : "?") + "' (gyroscope: " + yes_no(gyro) + ", accelerometer: " + yes_no(accel) + ")");
		return;
	}
}

// Restarts the joystick part of SDL, so the drivers set the controllers up again from scratch
void restart_sdl() {
	close_candidates();
	close_controller();
	if(state.initialized)
		SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_SENSOR | SDL_INIT_EVENTS);
	state.initialized = false;
	state.restart_count++;
	state.last_restart = std::chrono::steady_clock::now();
	state.next_restart = std::chrono::steady_clock::time_point{};
	state.next_scan = std::chrono::steady_clock::time_point{};
	if(init_sdl())
		set_status(sdl_version_text() + ": restarted SDL to look for controller sensors again (attempt " + std::to_string(state.restart_count) + ")");
}

}

bool motion_backend_available() {
	return true;
}

std::string motion_backend_status() {
	std::lock_guard<std::mutex> lock(status_mutex);
	return status_text;
}

MotionSnapshot poll_motion_sdl() {
	MotionSnapshot out;
	if(!init_sdl())
		return out;

	SDL_Event event;
	while(SDL_PollEvent(&event)) {
		if((event.type == SDL_CONTROLLERDEVICEREMOVED) && (event.cdevice.which == state.instance_id)) {
			close_controller();
			set_status(sdl_version_text() + ": the controller was disconnected, waiting for another one with motion sensors");
		}
		if(event.type == SDL_CONTROLLERDEVICEREMOVED) {
			auto gone = state.candidates.find(event.cdevice.which);
			if(gone != state.candidates.end()) {
				SDL_GameControllerClose(gone->second);
				state.candidates.erase(gone);
			}
		}
		if((event.type == SDL_CONTROLLERDEVICEADDED) || (event.type == SDL_CONTROLLERDEVICEREMOVED)) {
			// Devices changed: start the waiting over for the new set of controllers. Right after restarting SDL, it
			// announces the controllers it already had again, and that must not reset the attempts.
			if(std::chrono::steady_clock::now() - state.last_restart > std::chrono::milliseconds(RESTART_QUIET_MS)) {
				state.restart_count = 0;
				state.next_restart = std::chrono::steady_clock::time_point{};
			}
		}
		if(event.type == SDL_JOYDEVICEADDED)
			state.next_scan = std::chrono::steady_clock::time_point{};
	}

	if(state.controller == nullptr) {
		// Hotplug: look again once a second
		const auto now = std::chrono::steady_clock::now();
		if(now < state.next_scan)
			return out;
		state.next_scan = now + std::chrono::seconds(1);
		scan_for_controller();
		if(state.controller == nullptr) {
			bool worth_retrying = false;
			for(const auto &entry : state.candidates)
				worth_retrying = worth_retrying || (!can_never_have_sensors(entry.second));
			if(!worth_retrying) {
				// Nothing connected, or only controllers that never have sensors: nothing to retry. A controller
				// showing up is picked up by the scan.
				state.next_restart = std::chrono::steady_clock::time_point{};
			}
			else if(state.next_restart == std::chrono::steady_clock::time_point{}) {
				state.next_restart = now + restart_delay(state.restart_count);
			}
			else if(now >= state.next_restart) {
				// Controllers are there but still report no sensors: set the drivers up again
				restart_sdl();
				return out;
			}
			set_status(describe_joysticks() + "; waiting for a controller with a gyroscope or accelerometer");
			return out;
		}
	}

	SDL_GameControllerUpdate();
	out.pad_valid = true;
	out.pad_vendor = SDL_GameControllerGetVendor(state.controller);
	out.pad_product = SDL_GameControllerGetProduct(state.controller);
	{
		const char *pad_name = SDL_GameControllerName(state.controller);
		snprintf(out.pad_name, sizeof(out.pad_name), "%s", (pad_name != nullptr) ? pad_name : "");
#if SDL_VERSION_ATLEAST(2, 24, 0)
		switch(SDL_GameControllerGetType(state.controller)) {
			case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: out.pad_joycon = MotionSnapshot::JOYCON_PAIR; break;
			case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT: out.pad_joycon = MotionSnapshot::JOYCON_LEFT; break;
			case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: out.pad_joycon = MotionSnapshot::JOYCON_RIGHT; break;
			default: break;
		}
#endif
	}
	{
		// SDL's standard layout, by position like the default bindings (SLOT_A is the bottom button, as on an Xbox
		// controller: the invert_ab/invert_xy settings then swap them to the 3DS layout). SDL_GAMECONTROLLER_USE_BUTTON_LABELS
		// is turned off in init_sdl() so that Nintendo controllers follow the same rule.
		auto button = [&](SDL_GameControllerButton b) { return SDL_GameControllerGetButton(state.controller, b) != 0; };
		auto axis = [&](SDL_GameControllerAxis a) { return SDL_GameControllerGetAxis(state.controller, a); };
		const struct { Slot slot; SDL_GameControllerButton button; } buttons[] = {
			{SLOT_A, SDL_CONTROLLER_BUTTON_A}, {SLOT_B, SDL_CONTROLLER_BUTTON_B},
			{SLOT_X, SDL_CONTROLLER_BUTTON_X}, {SLOT_Y, SDL_CONTROLLER_BUTTON_Y},
			{SLOT_UP, SDL_CONTROLLER_BUTTON_DPAD_UP}, {SLOT_DOWN, SDL_CONTROLLER_BUTTON_DPAD_DOWN},
			{SLOT_LEFT, SDL_CONTROLLER_BUTTON_DPAD_LEFT}, {SLOT_RIGHT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT},
			{SLOT_L, SDL_CONTROLLER_BUTTON_LEFTSHOULDER}, {SLOT_R, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER},
			{SLOT_SELECT, SDL_CONTROLLER_BUTTON_BACK}, {SLOT_START, SDL_CONTROLLER_BUTTON_START},
			{SLOT_HOME, SDL_CONTROLLER_BUTTON_GUIDE},
			{SLOT_L3, SDL_CONTROLLER_BUTTON_LEFTSTICK}, {SLOT_R3, SDL_CONTROLLER_BUTTON_RIGHTSTICK},
		};
		for(const auto &entry : buttons)
			out.pad_active[entry.slot] = button(entry.button);
		// ZL/ZR are digital buttons on some controllers (reported as a fully pressed trigger) and analog on others
		out.pad_active[SLOT_ZL] = axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16384;
		out.pad_active[SLOT_ZR] = axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16384;
		auto norm = [](int16_t value) { return std::min(std::max((float)value / 32767.0f, -1.0f), 1.0f); };
		out.pad_lx = norm(axis(SDL_CONTROLLER_AXIS_LEFTX));
		out.pad_ly = -norm(axis(SDL_CONTROLLER_AXIS_LEFTY)); // SDL: down is positive
		out.pad_rx = norm(axis(SDL_CONTROLLER_AXIS_RIGHTX));
		out.pad_ry = -norm(axis(SDL_CONTROLLER_AXIS_RIGHTY));
	}
	float data[3];
	if(state.has_gyro && state.want_gyro && (SDL_GameControllerGetSensorData(state.controller, SDL_SENSOR_GYRO, data, 3) == 0)) {
		out.gyro_valid = true;
		out.gyro = {data[0], data[1], data[2]};
	}
	if(state.has_accel && state.want_accel && (SDL_GameControllerGetSensorData(state.controller, SDL_SENSOR_ACCEL, data, 3) == 0)) {
		out.accel_valid = true;
		out.accel = {data[0], data[1], data[2]};
	}
	return out;
}

void configure_motion_sdl(bool gyro, bool accel) {
	const bool had_sensors = state.want_gyro || state.want_accel;
	state.want_gyro = gyro;
	state.want_accel = accel;
	if(state.controller == nullptr)
		return;
	// Sensors that are not wanted are switched off on the controller, so it stops sending them
	if(state.has_gyro)
		SDL_GameControllerSetSensorEnabled(state.controller, SDL_SENSOR_GYRO, gyro ? SDL_TRUE : SDL_FALSE);
	if(state.has_accel)
		SDL_GameControllerSetSensorEnabled(state.controller, SDL_SENSOR_ACCEL, accel ? SDL_TRUE : SDL_FALSE);
	// Sensors wanted again, but the controller in use has none: look for another one
	if((gyro || accel) && (!had_sensors) && (!state.has_gyro) && (!state.has_accel))
		close_controller();
}

void close_motion_sdl() {
	close_controller();
	if(state.initialized) {
		SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_SENSOR | SDL_INIT_EVENTS);
		state.initialized = false;
	}
}

}

#else

namespace ir {

bool motion_backend_available() {
	return false;
}

std::string motion_backend_status() {
	return "SDL2 support was not compiled in, so there is no gyroscope/accelerometer redirection. Delete the build folder and run CMake again (SDL2 is downloaded automatically, or install libsdl2-dev), and don't use -DUSE_SDL2_MOTION=OFF";
}

MotionSnapshot poll_motion_sdl() {
	return MotionSnapshot();
}

void configure_motion_sdl(bool, bool) {
}

void close_motion_sdl() {
}

}

#endif
