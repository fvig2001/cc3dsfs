#ifndef __INPUTREDIRECTION_HPP
#define __INPUTREDIRECTION_HPP

// 3DS InputRedirection client (https://github.com/TuxSH/InputRedirection).
// Port of the protocol/mapping logic of jojo8356/InputRedirectionClient (Rust).
// This header and InputRedirection.cpp deliberately do not depend on SFML,
// so the logic can be unit tested on its own. The SFML glue lives in
// InputRedirectionSFML.cpp.

#include "DsControls.hpp"
#include "Remap.hpp"
#include "MenuOverlay.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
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
// Bottom screen mirror: how often (milliseconds) the picture of the bottom screen is sent to the slave 3DS
constexpr int MIN_MIRROR_INTERVAL_MS = 1;
constexpr int MAX_MIRROR_INTERVAL_MS = 5000;
constexpr int DEFAULT_MIRROR_INTERVAL_MS = 200;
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
	// The clicks of the left and right sticks. They are not sent to the 3DS: R3 held for a few seconds switches the
	// virtual mouse on/off and is its left click, L3 held switches the motion data on/off and is its right click.
	SLOT_L3, SLOT_R3,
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

// Which two controllers are the left and right Joy-Con of one pair, that are then handled as a single controller.
// Text form (joycon_pair in the config): "none" (every controller is separate), "auto" (a Joy-Con (L) 057E:2006 and a
// Joy-Con (R) 057E:2007) or "LEFT,RIGHT" with each side being a VID:PID ("057E:2006") or the number of the joystick
// with a # in front ("#0"), when the Joy-Cons are not recognized by themselves.
struct JoyconSelector {
	bool by_index = false;
	uint16_t vendor = 0, product = 0;
	int index = -1;
	bool operator==(const JoyconSelector &o) const { return (by_index == o.by_index) && (vendor == o.vendor) && (product == o.product) && (index == o.index); }
};
struct JoyconPair {
	enum Mode { NONE, AUTO, MANUAL } mode = AUTO;
	JoyconSelector left, right;
	bool operator==(const JoyconPair &o) const { return (mode == o.mode) && (left == o.left) && (right == o.right); }
};
bool parse_joycon_pair(const std::string &text, JoyconPair &out);
std::string format_joycon_pair(const JoyconPair &pair);

// Maps the 3 axes a sensor reports to the 3 axes the 3DS expects: out[i] = sign[i] * in[src[i]].
struct AxisMap {
	int src[3] = {0, 1, 2};
	int sign[3] = {1, 1, 1};
	bool operator==(const AxisMap &o) const;
};
// Text form used in the config: three comma separated axes, e.g. "z,x,-y" (x/y/z, optional +/- in front).
bool parse_axis_map(const std::string &text, AxisMap &out);
std::string format_axis_map(const AxisMap &map);

// Controller state for the serial pad (an RP2040 posing as a Wii Classic Controller).
struct SerialState {
	uint16_t mask = 0;   // SERIAL_* bits, 1 = pressed
	int8_t x = 0, y = 0; // Circle pad, -100..100, up is positive
	bool operator==(const SerialState &o) const { return (mask == o.mask) && (x == o.x) && (y == o.y); }
	bool operator!=(const SerialState &o) const { return !(*this == o); }
};
constexpr uint16_t SERIAL_HOME = 0x0800;
// From the frame's active-low HID bits to the pad's mask
uint16_t serial_mask_from_hid(uint32_t hid_pad);

// Implemented in SerialPad.cpp (tests may use a fake). All methods are thread safe.
class SerialSink {
public:
	virtual ~SerialSink() {}
	virtual void configure(bool enabled, const std::string &port, bool ds_mode) = 0;
	virtual bool connected() const = 0; // The pad answers, and its controller board is polling it
	virtual void set_local(const SerialState &state) = 0;
	// From a remote client. seq drops late and duplicated datagrams.
	virtual void set_remote(const SerialState &state, uint32_t seq) = 0;
	virtual void clear_remote() = 0;
};

struct Config {
	bool enabled = false;
	bool serial_enabled = true;
	std::string serial_port;     // Empty: find a Pico automatically
	bool serial_home = false;    // Off: Home is not wired on the controller board, so it stays on the network
	bool serial_ds_mode = false; // Toggled by holding Select+L+R, see DsControls.hpp
	bool serial_ds_dpad = false; // Old DS mode behaviour too: the pad turns the circle pad into the D-pad
	std::string whoosh_path;     // Empty: whoosh.wav next to the settings file, then in the working directory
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
	// Gyroscope/accelerometer can be sent separately (motion_enabled turns both off). Turning one off also stops
	// SDL from reading it from the controller, which saves Bluetooth traffic.
	bool send_gyro = true;
	bool send_accel = true;
	// "active": only the controller used last is read (the others are ignored until they are used).
	// "all": every connected controller is read at once and their inputs are merged.
	bool all_controllers = false;
	JoyconPair joycon_pair; // Default: auto
	// Virtual mouse (Linux, through uinput): hold R3 (right stick click) for mouse_toggle_seconds to switch it on/off.
	// While on, the right stick moves the system cursor, which can't leave the bottom screen (it is not sent to the
	// 3DS), R3 is the left click and L3 the right click. Holding L3 for the same time turns the motion data on/off.
	bool virtual_mouse = true;
	bool virtual_mouse_right_click = true;
	float mouse_toggle_seconds = 3.0f;
	// Cursor speed with the stick fully tilted, in widths of the bottom screen per second. It follows the size of the
	// bottom screen, so it feels the same on a 320x240 window and on a full screen one.
	float virtual_mouse_speed = 1.0f;
	// How many times per second at most the system cursor is moved. Every move makes the system redraw the cursor and
	// tell the windows under it: lower it if drawing is slow while the virtual mouse is on.
	int virtual_mouse_update_hz = 60;
	// Bottom screen mirror (see BottomMirror.hpp): sends the picture of the bottom screen to a second 3DS (the
	// "3DS slave console") running the Input Redirection Client, so its user can see where to touch.
	// It works with the bottom screen hidden too. There is no switch for it here: it is on while a slave 3DS is
	// connected (the 3DS decides), and the input redirection of this program pauses meanwhile.
	// mirror_ip is the address of that slave 3DS.
	std::string mirror_ip;
	// The first 3DS that connects while no slave is connected becomes the slave: mirror_ip is set to its address (and saved)
	bool mirror_auto_ip = true;
	// Audio output the slave's microphone is played on (see MicOutput.hpp). Empty: system default
	std::string mic_output_device;
	RemapTable remap{}; // ZL/ZR/right stick reassignment, applied by the Android client
	int mic_gain_db = 0;  // Boost for the client's microphone, limited so it can't clip
	int mirror_interval_ms = DEFAULT_MIRROR_INTERVAL_MS;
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
	// SDL's own idea of a Joy-Con: a pair it joined into one controller, or a single one
	enum JoyconKind { JOYCON_NONE, JOYCON_PAIR, JOYCON_LEFT, JOYCON_RIGHT } pad_joycon = JOYCON_NONE;
};

// What the joystick backend reports. Merged over all connected joysticks.
struct JoystickSnapshot {
	bool any_connected = false;
	std::array<bool, MAX_JOY_BUTTONS> buttons{};
	std::array<float, NUM_JOY_AXES> axes{}; // -1.0 to 1.0, SFML sign convention
	// The same for each connected joystick separately (buttons/axes above are the merge of all of them), so only the
	// one in use can be read.
	struct Device {
		unsigned int index = 0;
		uint16_t vendor = 0, product = 0;
		bool buttons_present = false;
		std::array<bool, MAX_JOY_BUTTONS> buttons{};
		std::array<float, NUM_JOY_AXES> axes{};
	};
	std::vector<Device> devices;
};

// Implemented in InputRedirectionSDL.cpp. Only call both from the same thread (the sender thread does).
// Without SDL2 support compiled in, poll_motion_sdl() always reports no motion.
MotionSnapshot poll_motion_sdl();
// Tells which sensors are used, so the other ones are not enabled on the controller (less data over Bluetooth)
void configure_motion_sdl(bool gyro, bool accel);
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

// Decides when the window has to ask the system where it is and where the cursor is (calls that wait for the window
// system and can stall drawing): when the layout changed, when the stick starts moving, and otherwise only now and
// then. Not at every poll.
class MouseQueryScheduler {
public:
	// True when the queries must be done now. Call queried() right after doing them.
	bool due(std::chrono::steady_clock::time_point now, bool layout_changed, bool stick_active);
	void queried(std::chrono::steady_clock::time_point now);
	void reset();
	static constexpr double IDLE_SECONDS = 1.0;   // Stick at rest: a window moved or a real mouse used is noticed within this
	static constexpr double MOVING_SECONDS = 3.0; // Stick moving: the cursor is being driven, only keep the area fresh
private:
	bool valid = false;
	bool stick_was_active = false;
	std::chrono::steady_clock::time_point last{};
};

// The virtual mouse. The real one (Linux uinput) is in InputRedirectionMouse.cpp; tests use a fake one.
class MouseBackend {
public:
	virtual ~MouseBackend() {}
	// Returns false (with a text explaining why) if the mouse can't be created, for example without access to /dev/uinput
	virtual bool open(std::string &error) = 0;
	virtual void move_relative(int dx, int dy) = 0;
	virtual void set_buttons(bool left, bool right) = 0;
	// Puts the cursor at a position of the desktop (pixels from its top left corner)
	virtual void move_absolute(int x, int y, int desktop_width, int desktop_height) = 0;
};
// nullptr where there is no implementation (everything but Linux)
MouseBackend *create_system_mouse_backend();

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
	PAUSED,     // Enabled, but the bottom screen mirror is on: the slave 3DS sends its inputs, so this program sends none.
	            // The sources are still read (the virtual mouse keeps working) and all settings are kept.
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
	std::string get_autosave_path() const;
	// Applies the config and, if an autosave path is set, writes it to disk right away.
	// Returns false if the file could not be written (the config is still applied).
	bool update_config_and_save(const Config &config);

	// Called from the thread(s) which pump the window events.
	// Where the motion samples come from. Called from the sender thread, so the backend can keep thread-bound state.
	// Set before start(). close_fn is called from the same thread when the sender stops.
	void set_motion_source(std::function<MotionSnapshot()> poll_fn, std::function<void()> close_fn, std::function<void(bool, bool)> configure_fn = nullptr);
	// Takes ownership. Set before start().
	void set_serial_sink(SerialSink *sink) { this->serial.reset(sink); }
	bool is_serial_connected() const { return this->serial && this->serial->connected(); }
	// extra: bit 0 ZL, bit 1 ZR. ry: right stick, -100..100, up positive
	void set_remote_serial(const SerialState &state, uint32_t seq, uint8_t extra = 0, int8_t ry = 0);
	void clear_remote_serial();
	// Plays the DS mode blowing sound on the mic output; false if the file can't be read. Set before start().
	void set_whoosh_player(std::function<bool(const std::string &device, const std::string &path)> player) { this->whoosh_player = player; }
	// Replaces the virtual mouse implementation (tests). Takes ownership. Set before start().
	void set_mouse_backend(MouseBackend *backend);
	bool is_mouse_mode_active() const { return this->mouse_mode_flag.load(); }
	// The right stick moved (to move the cursor) in the last milliseconds
	bool is_mouse_stick_active(int within_milliseconds) const;
	// Diagnostics: what the virtual mouse costs. The window reports how long its queries took, and the number of
	// cursor position events sent to the system is counted. Returns false when there is nothing new.
	void report_mouse_gui_cost(double microseconds);
	bool consume_mouse_stats(uint32_t &gui_queries, double &gui_average_us, double &gui_maximum_us, uint32_t &position_events);
	// Messages for the user (virtual mouse on/off, motion data on/off...), one per call. kind: 0 normal, 1 success, 2 error.
	bool consume_notification(std::string &text, int &kind);
	// Told by the window showing the bottom screen at every poll, while the virtual mouse is on: where that screen is on
	// the desktop (pixels), how big the desktop is, and where the system cursor is. The cursor is kept inside the area.
	void set_mouse_area(int x, int y, int width, int height, int desktop_width, int desktop_height);
	void set_mouse_actual_position(int x, int y);
	// A window tells that a menu is open (true) or closed (false). While any window has a menu open, the virtual mouse
	// cursor is not kept inside the bottom screen area, so the whole menu can be reached. Once all menus are closed,
	// the area applies again. While a menu is open the window must repeat the call (at least every
	// MOUSE_MENU_LEASE_SECONDS / 2): without a renewal the menu counts as closed after that time.
	void set_mouse_menu_open(const void *window, bool open);
	bool is_mouse_unbounded() const { return this->mouse_unbounded_flag.load(); }
	// The motion data was turned off with L3 (see Config::virtual_mouse)
	bool is_motion_turned_off() const;
	// File with the controller profiles (empty = no profiles). Set before start().
	void set_profiles_path(const std::string &path);
	// What the profile system did last (which profile is in use, one was added, problems in the file...)
	std::string get_profile_status() const;
	// How long reading the controller sensors takes (the sender waits for it): average and maximum in microseconds
	// since the last call. Returns false if nothing was read.
	bool consume_motion_poll_stats(double &average_us, double &maximum_us);
	void update_joystick(const JoystickSnapshot &snapshot);
	JoystickSnapshot get_joystick_snapshot() const;
	void get_last_frame(uint8_t out[FRAME_SIZE]) const; // Last frame built for sending (debugging)
	// Last motion extension built for sending (debugging). Returns false if the last frame had no motion.
	bool get_last_motion(uint8_t out[MOTION_EXT_SIZE]) const;
	// Coordinates are in 3DS bottom screen pixels (0-319, 0-239).
	void set_touch(int x, int y);
	void release_touch();
	bool is_touch_redirect_active() const; // enabled && touch_enabled && no slave 3DS connected
	// While a slave 3DS is connected it is the one that sends inputs to the 3DS, so this program must not (every frame
	// holds the whole state, the 3DS applies whichever arrives last: two senders overwrite each other). Sending pauses;
	// the controllers are still read (virtual mouse) and no setting changes. Called by BottomMirror. Thread safe.
	void set_slave_pause(bool paused);
	bool is_slave_pause() const;
	// L3 / R3 / right stick of a slave that isn't a 3DS, for the virtual mouse
	void set_remote_pad(bool l3, bool r3, float rx, float ry, int dpad = 0);
	TouchState get_touch() const;
	// Touch key mode: the L3 [0] and R3 [1] assignments, in bottom screen coordinates
	struct TouchKeys : TouchSet { bool mode = false;
		bool pointer = false; int px = 0, py = 0;
		// Every pixel of the marks and the pointer, as plot(x, y, rgb565) in bottom screen coordinates.
		// A tap is a circle, a slide an arrow to where it ends. L3 is yellow, R3 green, both edged in black.
		template<class Plot> void paint(Plot plot) const {
			for(int i = 0; i < 2; i++) {
				if((!mode) || (!set[i]))
					continue;
				const uint16_t color = i ? 0x07E0 : 0xFFE0;
				if(dir[i] == 0) {
					for(int dy = -2; dy <= 2; dy++)
						for(int dx = -2; dx <= 2; dx++) {
							const int d = dx * dx + dy * dy;
							if(d <= 5)
								plot(x[i] + dx, y[i] + dy, (uint16_t)((d > 2) ? 0 : color));
						}
					continue;
				}
				const int sx = dir_x(dir[i]), sy = dir_y(dir[i]);
				const int ex = x[i] + sx * SLIDE_PIXELS, ey = y[i] + sy * SLIDE_PIXELS;
				std::vector<std::pair<int, int>> line;
				for(int n = 0; n <= SLIDE_PIXELS; n++)
					line.push_back({x[i] + sx * n, y[i] + sy * n});
				const bool diagonal = (sx != 0) && (sy != 0);
				for(int n = 1; n <= (diagonal ? 7 : 5); n++)
					for(int side = -1; side <= 1; side += 2) {
						if(diagonal)
							line.push_back({(side < 0) ? ex - sx * n : ex, (side < 0) ? ey : ey - sy * n});
						else
							line.push_back({ex - sx * n + (sy ? side * n : 0), ey - sy * n + (sx ? side * n : 0)});
					}
				for(const auto &p : line) // The edge first, so the color stays on top of it
					for(int dy = -1; dy <= 1; dy++)
						for(int dx = -1; dx <= 1; dx++)
							plot(p.first + dx, p.second + dy, (uint16_t)0);
				for(const auto &p : line)
					plot(p.first, p.second, color);
			}
			for(int dy = -5; pointer && (dy <= 5); dy++) // White cross with a black edge
				for(int dx = -5; dx <= 5; dx++) {
					const int a = std::min(std::abs(dx), std::abs(dy)), b = std::max(std::abs(dx), std::abs(dy));
					if(((a <= 1) && (b <= 4)) || ((a == 0) && (b == 5)))
						plot(px + dx, py + dy, (uint16_t)(((a == 0) && (b <= 4)) ? 0xFFFF : 0));
				}
		}
	};
	TouchKeys get_touch_keys() { std::lock_guard<std::mutex> lock(this->mouse_mtx); return this->mouse_state.keys; }
	// Menus on the mirrored screen. The mirror says whether an Android client is receiving it, the window showing
	// the menu hands over its pixels, the mirror puts them on the pictures.
	void set_menu_peer(bool connected) { this->menu_peer = connected; if(!connected) this->set_menu_overlay(MenuOverlay()); }
	bool has_menu_peer() const { return this->menu_peer.load(); }
	void set_menu_overlay(MenuOverlay overlay) {
		std::lock_guard<std::mutex> lock(this->overlay_mtx);
		this->menu_overlay = std::move(overlay);
	}
	MenuOverlay get_menu_overlay() const {
		std::lock_guard<std::mutex> lock(this->overlay_mtx);
		return this->menu_overlay;
	}
	// While menus are on the mirrored screen, the virtual mouse is this program's own: no window shows the bottom
	// screen for the system pointer to be on. Clicks are handed to the window that has the menu.
	struct MirrorClick { bool right; double u, v; }; // u, v: 0 to 1 across the bottom screen crop
	void set_mirror_host(bool host) { this->mirror_host = host; }
	std::vector<MirrorClick> take_mirror_clicks() {
		std::lock_guard<std::mutex> lock(this->mouse_mtx);
		std::vector<MirrorClick> out;
		out.swap(this->mirror_clicks);
		return out;
	}
	// The bottom screen crop, rows counted from the top
	void get_touch_crop(int &x, int &y, int &width, int &height) const {
		std::lock_guard<std::mutex> lock(this->mouse_mtx);
		const int *c = this->mouse_state.crop;
		x = c[0]; y = c[1]; width = c[2]; height = c[3];
	}
	void set_touch_keys(const TouchSet &keys) {
		std::lock_guard<std::mutex> lock(this->mouse_mtx);
		static_cast<TouchSet&>(this->mouse_state.keys) = keys;
	}
	// The part of the bottom screen the window shows, to turn the cursor position into coordinates
	void set_touch_crop(int x, int y, int w, int h) {
		std::lock_guard<std::mutex> lock(this->mouse_mtx);
		int *c = this->mouse_state.crop;
		c[0] = x; c[1] = y; c[2] = w; c[3] = h;
	}
	bool is_motion_user_off() const { return this->motion_user_off.load(); }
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
	std::unique_ptr<SerialSink> serial;
	std::function<bool(const std::string &, const std::string &)> whoosh_player;
	// Guarded by mtx
	DsControls ds_controls;
	DsControls::Result ds_pending;
	uint16_t pad_remote_mask = 0;
	uint8_t pad_remote_extra = 0;
	int8_t pad_remote_ry = 0;
	std::chrono::steady_clock::time_point pad_remote_time{};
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
	std::atomic<bool> slave_pause{false};
	std::atomic<bool> slave_takes_touch{false}; // Window clicks are forwarded to the slave
	std::atomic<bool> sliding{false};
	std::atomic<bool> menu_peer{false};
	std::atomic<bool> mirror_host{false};
	std::vector<MirrorClick> mirror_clicks; // Guarded by mouse_mtx
	mutable std::mutex overlay_mtx;
	MenuOverlay menu_overlay;
	int remote_dpad = 0, remote_dpad_now = 0; // Guarded by mtx
	bool remote_l3 = false, remote_r3 = false;  // Guarded by mtx, like the two below
	float remote_rx = 0.0f, remote_ry = 0.0f;
	std::chrono::steady_clock::time_point remote_time{};
	std::function<MotionSnapshot()> motion_poll;
	std::function<void()> motion_close;
	std::function<void(bool, bool)> motion_configure;
	double motion_poll_total_us = 0.0;
	double motion_poll_max_us = 0.0;
	uint32_t motion_poll_count = 0;
	std::string profiles_path;
	std::string profile_status = "no controller read through SDL yet";
	uint32_t config_revision = 0; // Bumped every time the config changes

	// R3 / L3 handling: virtual mouse and motion data switches. mouse_state is only used by the sender thread; what
	// the windows tell (area, cursor) and the notifications are shared and protected by mouse_mtx.
	struct MouseState {
		bool active = false;
		TouchKeys keys;
		int crop[4] = {0, 0, 320, 240};
		bool was[2] = {false, false}, chord = false; // L3, R3 last time; both were down together
		double clear_seconds = 0.0;
		int touching = -1; // Which assignment is holding the touch screen
		bool toggle_used[2] = {false, false}; // This press of L3 / R3 switched a mode: it is not a click
		int held_dir[2] = {0, 0}; // D-pad direction seen while L3 / R3 is down
		std::chrono::steady_clock::time_point slide_start{};
		double r3_hold_seconds = 0.0, l3_hold_seconds = 0.0;
		bool r3_need_release = false, l3_need_release = false; // After a switch: ignore the button until released
		// A click: nothing is sent when the button goes down, so that holding it for a switch doesn't click. It is sent
		// when the button is released (as a short press), or as soon as the stick moves (a drag).
		struct Click {
			enum State { IDLE, PENDING, DOWN, TAP } state = IDLE;
			double tap_remaining = 0.0;
		};
		Click left, right;                      // R3, L3
		bool left_sent = false, right_sent = false;
		// Position of the cursor in the bottom screen, 0 to 1 on each axis (so it follows the screen when it changes)
		double u = 0.0, v = 0.0;
		double remainder_x = 0.0, remainder_y = 0.0; // Only used without an area (relative movements)
		bool command_valid = false;
		bool command_dirty = false;             // The cursor has to go somewhere else, waiting for the minimum time between moves
		std::chrono::steady_clock::time_point last_command_time{};
		int command_x = 0, command_y = 0;       // Where the cursor was last put
		int command_area[4] = {0, 0, 0, 0};     // The area it was computed for
		bool feedback_ok = false;               // The cursor was seen where it was put: its position can be trusted
		double mismatch_seconds = 0.0;
		std::chrono::steady_clock::time_point last_sample_checked{}; // Cursor reading already compared
		std::chrono::steady_clock::time_point last_update{};
		// While a menu is open the cursor is not kept in the area. When the menu closes, the cursor position is read
		// again from the system, so the bounded cursor continues from where the unbounded one was left.
		bool was_unbounded = false;
		std::chrono::steady_clock::time_point unbounded_last_time{};
	};
	MouseState mouse_state;
	mutable std::mutex mouse_mtx;
	std::unique_ptr<MouseBackend> mouse_backend;
	bool mouse_backend_open = false;
	bool mouse_mode_active = false;
	struct Notification { std::string text; int kind; };
	std::vector<Notification> notifications;
	struct MouseArea {
		bool valid = false;
		int x = 0, y = 0, width = 0, height = 0, desktop_width = 0, desktop_height = 0;
		std::chrono::steady_clock::time_point time{};
	} mouse_area;
	struct ActualPointer {
		bool valid = false;
		int x = 0, y = 0;
		std::chrono::steady_clock::time_point time{};
	} actual_pointer;
	// Windows with a menu open, and when each one said so last. A window must keep saying it: an entry which is not
	// renewed (the window was closed or recreated meanwhile) expires, so the area can't stay off by mistake.
	std::map<const void*, std::chrono::steady_clock::time_point> mouse_unbounded_windows; // Protected by mouse_mtx
	std::atomic<bool> mouse_unbounded_flag{false};  // True while mouse_unbounded_windows is not empty
	std::atomic<bool> motion_user_off{false};
	std::atomic<bool> mouse_mode_flag{false};
	std::atomic<int64_t> mouse_stick_active_ms{-100000}; // steady clock (ms) of the last time the stick moved the cursor
	std::atomic<uint32_t> mouse_position_events{0};
	double mouse_gui_total_us = 0.0, mouse_gui_max_us = 0.0;
	uint32_t mouse_gui_queries = 0;
	void update_special_buttons(RawState &raw, const Config &cfg);
	void notify(const std::string &text, int kind);

	// Which controller is the one in use (config.all_controllers = false)
	struct ActiveController {
		// source 0 is the SDL controller, source 1 + i is SFML joystick i
		int source = -1;                        // -1: none used yet
		std::chrono::steady_clock::time_point sdl_activity{};
		std::array<std::chrono::steady_clock::time_point, 16> sfml_activity{};
		JoystickSnapshot::Device previous[16];
		bool previous_valid[16] = {};
		std::array<bool, SLOT_COUNT> previous_sdl_buttons{};
		float previous_sdl_axes[4] = {};
		bool previous_sdl_valid = false;
	};
	ActiveController active_controller;
	// Fills what is read from the joysticks for the frame: all of them merged, or only the one in use
	JoystickSnapshot select_joystick_snapshot(const JoystickSnapshot &snapshot, const MotionSnapshot &motion, const Config &cfg, bool &sdl_selected);
	Status status = Status::DISABLED;
	Status last_reported_status = Status::DISABLED;
	std::atomic<bool> touch_redirect_active{false};
};

}

#endif
