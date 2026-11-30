#ifndef __INPUTREDIRECTION_HPP
#define __INPUTREDIRECTION_HPP

// 3DS InputRedirection client (https://github.com/TuxSH/InputRedirection).
// Port of the protocol/mapping logic of jojo8356/InputRedirectionClient (Rust).
// This header and InputRedirection.cpp deliberately do not depend on SFML,
// so the logic can be unit tested on its own. The SFML glue lives in
// InputRedirectionSFML.cpp.

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace ir {

constexpr uint16_t UDP_PORT = 4950;
constexpr int TOUCH_SCREEN_WIDTH = 320;
constexpr int TOUCH_SCREEN_HEIGHT = 240;
constexpr int FRAME_SIZE = 20;
// Optional motion extension understood by the Luma3DS "Consolizer" fork: 16 more bytes after the base frame.
//   +20 s16 accel x,y,z   +26 s16 gyro x(roll),y(pitch),z(yaw)   +32 u32 flags (bit0 accel valid, bit1 gyro valid)
constexpr int MOTION_EXT_SIZE = 16;
constexpr int MOTION_FRAME_SIZE = FRAME_SIZE + MOTION_EXT_SIZE;
constexpr uint32_t MOTION_FLAG_ACCEL = 1u << 0;
constexpr uint32_t MOTION_FLAG_GYRO = 1u << 1;
constexpr int MIN_SEND_RATE_HZ = 20;
constexpr int MAX_SEND_RATE_HZ = 250;
constexpr int MAX_JOY_BUTTONS = 32;
constexpr int NUM_JOY_AXES = 8; // Same order as sf::Joystick::Axis: X, Y, Z, R, U, V, PovX, PovY

// The functions which can be bound. Same set as the source project (19).
enum Slot {
	SLOT_A, SLOT_B, SLOT_X, SLOT_Y,
	SLOT_UP, SLOT_DOWN, SLOT_LEFT, SLOT_RIGHT,
	SLOT_L, SLOT_R, SLOT_SELECT, SLOT_START,
	SLOT_ZL, SLOT_ZR,
	SLOT_HOME, SLOT_POWER, SLOT_POWER_LONG,
	SLOT_TOUCH1, SLOT_TOUCH2,
	SLOT_COUNT
};

const char* slot_name(Slot slot);

// What physical control triggers a slot. SFML has no standard gamepad
// layout, so a binding is either a button index or one direction of an axis.
struct PhysicalInput {
	enum Kind : uint8_t { NONE = 0, BUTTON = 1, AXIS_POS = 2, AXIS_NEG = 3 };
	Kind kind = NONE;
	uint8_t index = 0;
	bool operator==(const PhysicalInput &o) const { return (kind == o.kind) && (index == o.index); }
};

// Maps the 3 axes a sensor reports to the 3 axes the 3DS expects: out[i] = sign[i] * in[src[i]].
struct AxisMap {
	int src[3] = {0, 1, 2};
	int sign[3] = {1, 1, 1};
	bool operator==(const AxisMap &o) const;
};
// Text form used in the config: three comma separated axes, e.g. "z,x,-y" (x/y/z, optional +/- in front).
bool parse_axis_map(const std::string &text, AxisMap &out);
std::string format_axis_map(const AxisMap &map);

struct Config {
	bool enabled = false;
	std::string ip;
	bool touch_enabled = true;
	// Settings carried over from the source project
	bool invert_y = false;
	bool invert_ab = false;
	bool invert_xy = false;
	std::array<PhysicalInput, SLOT_COUNT> bindings;
	int touch1_x = 0, touch1_y = 0; // Preset positions triggered by SLOT_TOUCH1/2
	int touch2_x = 0, touch2_y = 0;
	// Additions (not in the source project, see notes in the README)
	float deadzone = 0.15f;         // Needed since SFML reports raw axis values
	int touch_offset_x = 0;         // Calibration, applied to pointer-based touch only
	int touch_offset_y = 0;
	// Which joystick axes are the sticks. Defaults assume the Linux Xbox layout.
	int left_x_axis = 0, left_y_axis = 1, right_x_axis = 4, right_y_axis = 5;

	// Sending rate (the 3DS side polls at about 100 Hz, so there is no point in going much higher)
	int send_rate_hz = 120;
	// Motion sensors (gyroscope/accelerometer of the controller, read through SDL2)
	bool motion_enabled = true;
	// Use the buttons and sticks SDL reads from the controller used for motion (instead of SFML for that controller)
	bool sdl_buttons = true;
	float gyro_counts_per_dps = 14.375f; // 3DS raw gyro units per degree per second
	float accel_counts_per_g = 512.0f;   // 3DS raw accelerometer units per g
	float gyro_deadzone_dps = 0.5f;      // Rates below this are sent as 0 (kills the noise of a resting controller)
	// From SDL's axes (x, y, z) to the 3DS's. Gyro 3DS order is roll, pitch, yaw. Defaults are a first guess,
	// use the "ir_debug" output to check them and change them in input_redirection.cfg if needed.
	AxisMap gyro_map;
	AxisMap accel_map;

	Config();
	void set_defaults();
};

// Values for each 3DS function and stick, already resolved from the physical inputs.
// Sticks are in [-1, 1], with up/right being positive.
struct RawState {
	std::array<bool, SLOT_COUNT> active{};
	float lx = 0.0f, ly = 0.0f, rx = 0.0f, ry = 0.0f;
};

struct TouchState {
	bool pressed = false;
	int x = 0, y = 0;
};

// What the motion backend reports, in SDL's units: rad/s for the gyroscope and m/s^2 for the accelerometer.
struct MotionSnapshot {
	bool accel_valid = false;
	bool gyro_valid = false;
	std::array<float, 3> accel{};
	std::array<float, 3> gyro{};
	// Buttons and sticks of the same controller as read by SDL with its standard layout (A, B, X, Y, shoulders,
	// triggers, D-pad, Start, Back, Guide, sticks), so it works even where SFML can't read the controller.
	bool pad_valid = false;
	std::array<bool, SLOT_COUNT> pad_active{};
	float pad_lx = 0.0f, pad_ly = 0.0f, pad_rx = 0.0f, pad_ry = 0.0f; // -1..1, up is positive (like RawState)
	uint16_t pad_vendor = 0, pad_product = 0;
	char pad_name[64] = {0}; // Name of the controller as SDL reports it
};

// What the joystick backend reports. Merged over all connected joysticks.
struct JoystickSnapshot {
	bool any_connected = false;
	std::array<bool, MAX_JOY_BUTTONS> buttons{};
	std::array<float, NUM_JOY_AXES> axes{}; // -1.0 to 1.0, SFML sign convention
};

// Implemented in InputRedirectionSDL.cpp. Only call both from the same thread (the sender thread does).
// Without SDL2 support compiled in, poll_motion_sdl() always reports no motion.
MotionSnapshot poll_motion_sdl();
void close_motion_sdl();
bool motion_backend_available();
// Joysticks SDL reads the buttons of are skipped by the SFML backend, so a controller is never read twice.
void set_sdl_owned_joystick(bool owned, uint16_t vendor, uint16_t product);
bool is_sdl_owned_joystick(uint16_t vendor, uint16_t product);
// One line describing what the motion backend is doing/seeing (SDL version, joysticks SDL sees, the controller in
// use, errors). Thread safe, meant to be printed whenever it changes.
std::string motion_backend_status();

// Implemented in InputRedirectionSFML.cpp. Merges every connected SFML joystick.
JoystickSnapshot take_joystick_snapshot();

// ---- Protocol / mapping (pure functions, unit tested) ----
RawState resolve_joystick(const JoystickSnapshot &snapshot, const Config &config);
float apply_deadzone(float &x, float &y, float deadzone);
uint32_t map_buttons(const RawState &raw, const Config &config);
uint32_t map_ir_buttons(const RawState &raw);
uint32_t map_interface_buttons(const RawState &raw);
uint32_t encode_circle_pad(float x, float y, bool invert_y);
uint32_t encode_cpp(float x, float y, bool invert_y, uint32_t ir_buttons);
uint32_t encode_touch(int x, int y, bool pressed);
void encode_frame(uint8_t out[FRAME_SIZE], const RawState &raw, const TouchState &pointer_touch, uint32_t ui_interface_bits, const Config &config);
// Converts a sensor sample to the 3DS raw units and writes the 16 bytes that follow the base frame.
// Returns false (and writes nothing) if the sample has no valid data.
bool encode_motion(uint8_t out[MOTION_EXT_SIZE], const MotionSnapshot &motion, const Config &config);

// ---- IPv4 helpers, used by the settings menu ----
// Strict dotted-quad parsing: exactly 4 numbers of 1-3 digits, each 0-255, nothing else
// (no spaces, no hostnames). On failure octets is left untouched.
bool parse_ipv4(const std::string &text, int octets[4]);
std::string format_ipv4(const int octets[4]);
// Adds delta to an octet, wrapping around inside 0-255 (so "-1" from 0 gives 255).
int step_octet(int value, int delta);
// Returns ip with one of its 4 numbers (octet 0-3) changed by delta, wrapping inside 0-255.
// An empty or non-numeric ip (e.g. a hostname written by hand in the config) starts from 0.0.0.0.
// An octet outside 0-3 returns ip unchanged.
std::string adjust_ipv4_octet(const std::string &ip, int octet, int delta);

// ---- Config I/O (key=value lines, same style as the rest of cc3dsfs) ----
enum class SettingResult { APPLIED, UNKNOWN_KEY, BAD_VALUE };
// Sets one setting by the same name used in input_redirection.cfg (e.g. "ip", "invert_y", "bind_home").
// Out of range numbers are clamped, as when loading the file.
SettingResult apply_config_setting(Config &config, const std::string &key, const std::string &value);
// Whether text is acceptable as the 3DS address: empty (clears it), a hostname, or a proper IPv4 address.
bool is_valid_host(const std::string &host);
// Returns 0 on success, non-zero if the file could not be read/written.
int load_config(const std::string &path, Config &config);
int save_config(const std::string &path, const Config &config);
std::string describe_input(const PhysicalInput &input);

// ---- Networking ----
class UdpSender {
public:
	UdpSender();
	~UdpSender();
	// Resolves the host and creates the socket. Re-resolves every time it is called.
	bool open(const std::string &host);
	bool is_open() const;
	bool send_frame(const uint8_t *frame, int size = FRAME_SIZE);
	void close();
private:
	struct Impl;
	Impl *impl;
};

// Controller profiles: settings that only apply while a given controller (identified by its USB VID:PID) is the
// one read through SDL, on top of input_redirection.cfg. They live in their own file, input_redirection_controllers.cfg:
//   [057E:2009]
//   name=Nintendo Switch Pro Controller
//   motion_gyro_map=-x,z,y
// Any setting of input_redirection.cfg can be used, except the ones about the connection (enabled, ip,
// send_rate_hz, touch_enabled). A controller without a section gets one added automatically the first time
// it is used (with the settings as comments), so there is something to edit.
struct ControllerProfile {
	uint16_t vendor = 0;
	uint16_t product = 0;
	std::string name;
	std::vector<std::pair<std::string, std::string>> settings;
};

std::string format_vid_pid(uint16_t vendor, uint16_t product); // "057E:2009"
bool parse_vid_pid(const std::string &text, uint16_t &vendor, uint16_t &product);
// Whether a setting can be given in a controller profile
bool is_profile_setting_allowed(const std::string &key);

class ControllerProfiles {
public:
	void set_path(const std::string &path);
	const std::string &get_path() const { return this->path; }
	// Reads the file if it is new or changed since the last time. Returns true if it was (re)read.
	bool reload_if_changed();
	const ControllerProfile *find(uint16_t vendor, uint16_t product) const;
	// Adds a section for the controller to the file (and to memory), with the effective settings as comments.
	// Returns false if the file could not be written.
	bool add_stub(uint16_t vendor, uint16_t product, const std::string &name, const Config &effective);
	// Applies the profile on top of the config. Returns the number of settings applied; problems (unknown or
	// refused settings, bad values) are described in `problems`.
	static int apply(const ControllerProfile &profile, Config &config, std::string &problems);
	// Used by tests
	void parse_text(const std::string &text);

private:
	std::string path;
	std::map<uint32_t, ControllerProfile> profiles;
	bool loaded_once = false;
	int64_t loaded_mtime = 0;
	int64_t loaded_size = -1;
};

enum class Status {
	DISABLED,   // Turned off in the settings
	NO_HOST_SET, // Enabled, but no IP/host was set
	SENDING,    // Packets are leaving this machine. UDP gives no confirmation that the 3DS got them.
	RETRYING    // The socket/address failed. Trying to open it again.
};

// Owns the sender thread. Handles automatic reconnection to the 3DS.
class Manager {
public:
	Manager();
	~Manager();
	void start();
	void stop();

	Config get_config() const;
	void set_config(const Config &config);
	int load(const std::string &path);
	int save(const std::string &path) const;
	// Where changes made from the menus are written to (empty = don't autosave).
	void set_autosave_path(const std::string &path);
	// Applies the config and, if an autosave path is set, writes it to disk right away.
	// Returns false if the file could not be written (the config is still applied).
	bool update_config_and_save(const Config &config);

	// Called from the thread(s) which pump the window events.
	// Where the motion samples come from. Called from the sender thread, so the backend can keep thread-bound state.
	// Set before start(). close_fn is called from the same thread when the sender stops.
	void set_motion_source(std::function<MotionSnapshot()> poll_fn, std::function<void()> close_fn);
	// File with the controller profiles (empty = no profiles). Set before start().
	void set_profiles_path(const std::string &path);
	// What the profile system did last (which profile is in use, one was added, problems in the file...)
	std::string get_profile_status() const;
	void update_joystick(const JoystickSnapshot &snapshot);
	JoystickSnapshot get_joystick_snapshot() const;
	void get_last_frame(uint8_t out[FRAME_SIZE]) const; // Last frame built for sending (debugging)
	// Last motion extension built for sending (debugging). Returns false if the last frame had no motion.
	bool get_last_motion(uint8_t out[MOTION_EXT_SIZE]) const;
	// Coordinates are in 3DS bottom screen pixels (0-319, 0-239).
	void set_touch(int x, int y);
	void release_touch();
	bool is_touch_redirect_active() const; // enabled && touch_enabled
	void set_interface_button(int bit, bool pressed);

	Status get_status() const;
	// Returns true (once) if the status changed since the last call, and fills in the new text.
	bool consume_status_change(Status &new_status, std::string &text);
	static std::string status_text(Status status, const std::string &ip);

private:
	void thread_main();
	// Returns the number of bytes to send (FRAME_SIZE, or MOTION_FRAME_SIZE if there is motion data)
	int build_frame(uint8_t out[MOTION_FRAME_SIZE], bool neutral, const MotionSnapshot &motion, const Config &cfg);

	mutable std::mutex mtx;
	std::mutex save_mtx; // Keeps two saves from writing the file at the same time
	std::string autosave_path;
	std::condition_variable cv;
	std::thread worker;
	bool running = false;
	Config config;
	JoystickSnapshot joy;
	TouchState touch;
	uint32_t ui_interface_bits = 0;
	uint8_t last_frame[FRAME_SIZE] = {};
	uint8_t last_motion[MOTION_EXT_SIZE] = {};
	bool last_motion_valid = false;
	bool input_dirty = false; // Something changed: send now instead of waiting for the next tick
	std::function<MotionSnapshot()> motion_poll;
	std::function<void()> motion_close;
	std::string profiles_path;
	std::string profile_status = "no controller read through SDL yet";
	uint32_t config_revision = 0; // Bumped every time the config changes
	Status status = Status::DISABLED;
	Status last_reported_status = Status::DISABLED;
	std::atomic<bool> touch_redirect_active{false};
};

}

#endif
