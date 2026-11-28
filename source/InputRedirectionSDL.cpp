#include "InputRedirection.hpp"

// Reads the gyroscope and accelerometer of a game controller (Joy-Con, Pro Controller, DualShock/DualSense, ...)
// through SDL2 >= 2.0.14, which is the only common library that exposes controller sensors. SDL is only used for
// the sensors: buttons and sticks still come from SFML. All the functions here must be called from one thread.

#if defined(CC3DSFS_USE_SDL2_MOTION)

#include <SDL.h>

#include <chrono>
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
	// Joysticks already opened and found without motion sensors, so rescanning doesn't reopen them every second
	std::map<SDL_JoystickID, std::string> no_sensors;
};

SdlMotionState state;

void close_controller() {
	if(state.controller != nullptr)
		SDL_GameControllerClose(state.controller);
	state.controller = nullptr;
	state.instance_id = -1;
	state.has_gyro = state.has_accel = false;
}

std::string sdl_version_text() {
	SDL_version linked;
	SDL_GetVersion(&linked);
	return "SDL " + std::to_string((int)linked.major) + "." + std::to_string((int)linked.minor) + "." + std::to_string((int)linked.patch);
}

std::string describe_joysticks() {
	const int count = SDL_NumJoysticks();
	std::string out = sdl_version_text() + " sees " + std::to_string(count) + " joystick(s)";
	for(int i = 0; i < count; i++) {
		const char *name = SDL_JoystickNameForIndex(i);
		out += std::string("; [") + std::to_string(i) + "] '" + ((name != nullptr) ? name : "?") + "'";
		if(!SDL_IsGameController(i)) {
			out += " is not a game controller for SDL (no mapping)";
			continue;
		}
		auto it = state.no_sensors.find(SDL_JoystickGetDeviceInstanceID(i));
		if(it != state.no_sensors.end())
			out += " has no gyroscope/accelerometer";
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
	// Joy-Cons are only reachable through HIDAPI on some platforms; these are ignored by SDL if unknown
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

// Opens the first controller that has a gyroscope and/or an accelerometer
void scan_for_controller() {
	const int count = SDL_NumJoysticks();
	for(int i = 0; i < count; i++) {
		if(!SDL_IsGameController(i))
			continue;
		const SDL_JoystickID instance_id = SDL_JoystickGetDeviceInstanceID(i);
		if(state.no_sensors.find(instance_id) != state.no_sensors.end())
			continue;
		SDL_GameController *candidate = SDL_GameControllerOpen(i);
		if(candidate == nullptr) {
			state.no_sensors[instance_id] = std::string("could not be opened: ") + SDL_GetError();
			continue;
		}
		const bool gyro = SDL_GameControllerHasSensor(candidate, SDL_SENSOR_GYRO) == SDL_TRUE;
		const bool accel = SDL_GameControllerHasSensor(candidate, SDL_SENSOR_ACCEL) == SDL_TRUE;
		if(!gyro && !accel) {
			state.no_sensors[instance_id] = "no sensors";
			SDL_GameControllerClose(candidate);
			continue;
		}
		if(gyro)
			SDL_GameControllerSetSensorEnabled(candidate, SDL_SENSOR_GYRO, SDL_TRUE);
		if(accel)
			SDL_GameControllerSetSensorEnabled(candidate, SDL_SENSOR_ACCEL, SDL_TRUE);
		state.controller = candidate;
		state.instance_id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(candidate));
		state.has_gyro = gyro;
		state.has_accel = accel;
		const char *name = SDL_GameControllerName(candidate);
		set_status(sdl_version_text() + ": using '" + ((name != nullptr) ? name : "?") + "' (gyroscope: " + yes_no(gyro) + ", accelerometer: " + yes_no(accel) + ")");
		return;
	}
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
		if((event.type == SDL_CONTROLLERDEVICEADDED) || (event.type == SDL_CONTROLLERDEVICEREMOVED))
			state.no_sensors.clear(); // Devices changed: check them again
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
			set_status(describe_joysticks() + "; waiting for a controller with a gyroscope or accelerometer");
			return out;
		}
	}

	SDL_GameControllerUpdate();
	float data[3];
	if(state.has_gyro && (SDL_GameControllerGetSensorData(state.controller, SDL_SENSOR_GYRO, data, 3) == 0)) {
		out.gyro_valid = true;
		out.gyro = {data[0], data[1], data[2]};
	}
	if(state.has_accel && (SDL_GameControllerGetSensorData(state.controller, SDL_SENSOR_ACCEL, data, 3) == 0)) {
		out.accel_valid = true;
		out.accel = {data[0], data[1], data[2]};
	}
	return out;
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

void close_motion_sdl() {
}

}

#endif
