#include "InputRedirection.hpp"

// Reads the gyroscope and accelerometer of a game controller (Joy-Con, Pro Controller, DualShock/DualSense, ...)
// through SDL2 >= 2.0.14, which is the only common library that exposes controller sensors. SDL is only used for
// the sensors: buttons and sticks still come from SFML. All the functions here must be called from one thread.

#if defined(CC3DSFS_USE_SDL2_MOTION)

#include <SDL.h>

#include <chrono>

#if !SDL_VERSION_ATLEAST(2, 0, 14)
#error "Input redirection motion needs SDL 2.0.14 or newer (game controller sensor API)"
#endif

namespace ir {

namespace {

struct SdlMotionState {
	bool initialized = false;
	bool init_failed = false;
	SDL_GameController *controller = nullptr;
	SDL_JoystickID instance_id = -1;
	bool has_gyro = false;
	bool has_accel = false;
	std::chrono::steady_clock::time_point next_scan{};
};

SdlMotionState state;

void close_controller() {
	if(state.controller != nullptr)
		SDL_GameControllerClose(state.controller);
	state.controller = nullptr;
	state.instance_id = -1;
	state.has_gyro = state.has_accel = false;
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
		SDL_GameController *candidate = SDL_GameControllerOpen(i);
		if(candidate == nullptr)
			continue;
		const bool gyro = SDL_GameControllerHasSensor(candidate, SDL_SENSOR_GYRO) == SDL_TRUE;
		const bool accel = SDL_GameControllerHasSensor(candidate, SDL_SENSOR_ACCEL) == SDL_TRUE;
		if(!gyro && !accel) {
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
		return;
	}
}

}

bool motion_backend_available() {
	return true;
}

MotionSnapshot poll_motion_sdl() {
	MotionSnapshot out;
	if(!init_sdl())
		return out;

	SDL_Event event;
	while(SDL_PollEvent(&event)) {
		if((event.type == SDL_CONTROLLERDEVICEREMOVED) && (event.cdevice.which == state.instance_id))
			close_controller();
	}

	if(state.controller == nullptr) {
		// Hotplug: look again once a second
		const auto now = std::chrono::steady_clock::now();
		if(now < state.next_scan)
			return out;
		state.next_scan = now + std::chrono::seconds(1);
		scan_for_controller();
		if(state.controller == nullptr)
			return out;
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

MotionSnapshot poll_motion_sdl() {
	return MotionSnapshot();
}

void close_motion_sdl() {
}

}

#endif
