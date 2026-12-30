#include "InputRedirection.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace ir {

static const char* const slot_names[SLOT_COUNT] = {
	"a", "b", "x", "y",
	"down", "up", "left", "right",
	"l", "r", "select", "start",
	"zl", "zr",
	"home", "power", "power_long",
	"touch1", "touch2",
	"l3", "r3"
};

const char* slot_name(Slot slot) {
	if((slot < 0) || (slot >= SLOT_COUNT))
		return "";
	return slot_names[slot];
}

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------

static PhysicalInput button_input(uint8_t index) {
	PhysicalInput p;
	p.kind = PhysicalInput::BUTTON;
	p.index = index;
	return p;
}

static PhysicalInput axis_input(bool positive, uint8_t index) {
	PhysicalInput p;
	p.kind = positive ? PhysicalInput::AXIS_POS : PhysicalInput::AXIS_NEG;
	p.index = index;
	return p;
}

Config::Config() {
	this->set_defaults();
}

void Config::set_defaults() {
	// Same defaults as the source project (A->A, B->B, ... Home/Power/Touch unbound),
	// expressed using the layout SFML reports for an Xbox-style pad on Linux.
	// Other controllers/OSes may differ; they can be rebound in the config file.
	this->bindings.fill(PhysicalInput());
	this->bindings[SLOT_A] = button_input(0);
	this->bindings[SLOT_B] = button_input(1);
	this->bindings[SLOT_X] = button_input(2);
	this->bindings[SLOT_Y] = button_input(3);
	this->bindings[SLOT_L] = button_input(4);
	this->bindings[SLOT_R] = button_input(5);
	this->bindings[SLOT_SELECT] = button_input(6);
	this->bindings[SLOT_START] = button_input(7);
	this->bindings[SLOT_RIGHT] = axis_input(true, 6);  // PovX
	this->bindings[SLOT_LEFT] = axis_input(false, 6);
	this->bindings[SLOT_UP] = axis_input(true, 7);     // PovY
	this->bindings[SLOT_DOWN] = axis_input(false, 7);
	this->bindings[SLOT_ZL] = axis_input(true, 2);     // Z (left trigger)
	this->bindings[SLOT_ZR] = axis_input(true, 3);     // R (right trigger)
	this->bindings[SLOT_HOME] = button_input(8);     // guide
	this->bindings[SLOT_L3] = button_input(12);  // Left stick click (not used by the 3DS): right click of the virtual mouse, motion data switch
	this->bindings[SLOT_R3] = button_input(13); // Right stick click: left click of the virtual mouse, switch of the virtual mouse
	this->invert_y = false;
	this->invert_ab = true;
	this->invert_xy = true;
	this->touch1_x = this->touch1_y = this->touch2_x = this->touch2_y = 0;
	this->deadzone = 0.15f;
	this->touch_offset_x = this->touch_offset_y = 0;
	this->left_x_axis = 0;
	this->left_y_axis = 1;
	this->right_x_axis = 4;
	this->right_y_axis = 5;
	// SDL gyro is (pitch, yaw, roll) and the 3DS wants (roll, pitch, yaw). SDL accel is x right, y up, z towards
	// the user, and the 3DS lying flat reads +z up and +y away from the user. Signs are unverified, see the README.
	// Checked on a 3DS with Mario 3D Land: SDL's yaw (y) is already the horizontal aim, the game's vertical aim is
	// the first value (SDL's pitch, x, with the sign flipped) and SDL's roll (z) isn't used by the game.
	parse_axis_map("y,x,z", this->gyro_map);

	parse_axis_map("y,x,z", this->accel_map);
	this->gyro_counts_per_dps = 14.375f;
	this->accel_counts_per_g = 512.0f;
	this->gyro_deadzone_dps = 0.5f;
	// enabled, ip and touch_enabled are deliberately left alone: they are not "mappings".
}

std::string describe_input(const PhysicalInput &input) {
	switch(input.kind) {
		case PhysicalInput::BUTTON:
			return "button:" + std::to_string((int)input.index);
		case PhysicalInput::AXIS_POS:
			return "axis+:" + std::to_string((int)input.index);
		case PhysicalInput::AXIS_NEG:
			return "axis-:" + std::to_string((int)input.index);
		default:
			return "none";
	}
}

static bool parse_input(const std::string &value, PhysicalInput &out) {
	if(value == "none") {
		out = PhysicalInput();
		return true;
	}
	size_t colon = value.find(':');
	if(colon == std::string::npos)
		return false;
	std::string kind = value.substr(0, colon);
	int index = 0;
	try {
		index = std::stoi(value.substr(colon + 1));
	}
	catch(...) {
		return false;
	}
	if((index < 0) || (index > 255))
		return false;
	if(kind == "button" && index < MAX_JOY_BUTTONS)
		out = button_input((uint8_t)index);
	else if(kind == "axis+" && index < NUM_JOY_AXES)
		out = axis_input(true, (uint8_t)index);
	else if(kind == "axis-" && index < NUM_JOY_AXES)
		out = axis_input(false, (uint8_t)index);
	else
		return false;
	return true;
}

static bool parse_int(const std::string &value, int &out, int min_v, int max_v) {
	try {
		int v = std::stoi(value);
		out = std::min(std::max(v, min_v), max_v);
		return true;
	}
	catch(...) {
		return false;
	}
}

static bool parse_float(const std::string &value, float &out, float min_v, float max_v) {
	try {
		float v = std::stof(value);
		if(std::isnan(v))
			return false;
		out = std::min(std::max(v, min_v), max_v);
		return true;
	}
	catch(...) {
		return false;
	}
}

bool AxisMap::operator==(const AxisMap &o) const {
	for(int i = 0; i < 3; i++)
		if((this->src[i] != o.src[i]) || (this->sign[i] != o.sign[i]))
			return false;
	return true;
}

bool parse_axis_map(const std::string &text, AxisMap &out) {
	AxisMap result;
	size_t pos = 0;
	for(int i = 0; i < 3; i++) {
		size_t end = text.find(',', pos);
		if(((i < 2) && (end == std::string::npos)) || ((i == 2) && (end != std::string::npos)))
			return false;
		std::string token = text.substr(pos, (end == std::string::npos) ? std::string::npos : (end - pos));
		token.erase(std::remove(token.begin(), token.end(), ' '), token.end());
		int sign = 1;
		if(!token.empty() && ((token[0] == '-') || (token[0] == '+'))) {
			sign = (token[0] == '-') ? -1 : 1;
			token.erase(0, 1);
		}
		if(token.size() != 1)
			return false;
		const char c = (char)std::tolower((unsigned char)token[0]);
		if((c < 'x') || (c > 'z'))
			return false;
		result.src[i] = c - 'x';
		result.sign[i] = sign;
		pos = (end == std::string::npos) ? text.size() : (end + 1);
	}
	out = result;
	return true;
}

std::string format_axis_map(const AxisMap &map) {
	std::string text;
	for(int i = 0; i < 3; i++) {
		if(i > 0)
			text += ",";
		if(map.sign[i] < 0)
			text += "-";
		text += (char)('x' + std::min(std::max(map.src[i], 0), 2));
	}
	return text;
}

bool parse_ipv4(const std::string &text, int octets[4]) {
	int parsed[4];
	size_t pos = 0;
	for(int part = 0; part < 4; part++) {
		size_t digits = 0;
		int value = 0;
		while((pos < text.size()) && (text[pos] >= '0') && (text[pos] <= '9')) {
			value = (value * 10) + (text[pos] - '0');
			pos++;
			digits++;
			if(digits > 3)
				return false;
		}
		if((digits == 0) || (value > 255))
			return false;
		parsed[part] = value;
		if(part < 3) {
			if((pos >= text.size()) || (text[pos] != '.'))
				return false;
			pos++;
		}
	}
	if(pos != text.size())
		return false;
	for(int i = 0; i < 4; i++)
		octets[i] = parsed[i];
	return true;
}

std::string format_ipv4(const int octets[4]) {
	std::string out;
	for(int i = 0; i < 4; i++) {
		if(i > 0)
			out += ".";
		out += std::to_string(std::min(std::max(octets[i], 0), 255));
	}
	return out;
}

int step_octet(int value, int delta) {
	int result = (value + delta) % 256;
	if(result < 0)
		result += 256;
	return result;
}

std::string adjust_ipv4_octet(const std::string &ip, int octet, int delta) {
	if((octet < 0) || (octet > 3))
		return ip;
	int octets[4] = {0, 0, 0, 0};
	parse_ipv4(ip, octets); // Leaves the zeros if it isn't a plain number address
	octets[octet] = step_octet(octets[octet], delta);
	return format_ipv4(octets);
}

int save_config(const std::string &path, const Config &config) {
	std::ofstream file(path);
	if(!file.good())
		return 1;
	file << "enabled=" << config.enabled << std::endl;
	file << "serial_enabled=" << config.serial_enabled << std::endl;
	file << "serial_port=" << config.serial_port << std::endl;
	file << "serial_home=" << config.serial_home << std::endl;
	file << "serial_ds_mode=" << config.serial_ds_mode << std::endl;
	file << "serial_ds_dpad=" << config.serial_ds_dpad << std::endl;
	file << "whoosh_path=" << config.whoosh_path << std::endl;
	file << "ip=" << config.ip << std::endl;
	file << "touch_enabled=" << config.touch_enabled << std::endl;
	file << "invert_y=" << config.invert_y << std::endl;
	file << "invert_ab=" << config.invert_ab << std::endl;
	file << "invert_xy=" << config.invert_xy << std::endl;
	file << "deadzone=" << config.deadzone << std::endl;
	file << "touch_offset_x=" << config.touch_offset_x << std::endl;
	file << "touch_offset_y=" << config.touch_offset_y << std::endl;
	file << "touch1_x=" << config.touch1_x << std::endl;
	file << "touch1_y=" << config.touch1_y << std::endl;
	file << "touch2_x=" << config.touch2_x << std::endl;
	file << "touch2_y=" << config.touch2_y << std::endl;
	file << "left_x_axis=" << config.left_x_axis << std::endl;
	file << "left_y_axis=" << config.left_y_axis << std::endl;
	file << "right_x_axis=" << config.right_x_axis << std::endl;
	file << "right_y_axis=" << config.right_y_axis << std::endl;
	file << "send_rate_hz=" << config.send_rate_hz << std::endl;
	file << "mirror_ip=" << config.mirror_ip << std::endl;
	file << "mirror_auto_ip=" << config.mirror_auto_ip << std::endl;
	file << "mic_output_device=" << config.mic_output_device << std::endl;
	file << "mic_gain_db=" << config.mic_gain_db << std::endl;
	file << "remap=" << format_remap(config.remap) << std::endl;
	file << "mirror_interval_ms=" << config.mirror_interval_ms << std::endl;
	file << "motion_enabled=" << config.motion_enabled << std::endl;
	file << "sdl_buttons=" << config.sdl_buttons << std::endl;
	file << "send_gyro=" << config.send_gyro << std::endl;
	file << "send_accel=" << config.send_accel << std::endl;
	file << "controller_mode=" << (config.all_controllers ? "all" : "active") << std::endl;
	file << "joycon_pair=" << format_joycon_pair(config.joycon_pair) << std::endl;
	file << "virtual_mouse=" << config.virtual_mouse << std::endl;
	file << "virtual_mouse_right_click=" << config.virtual_mouse_right_click << std::endl;
	file << "mouse_toggle_seconds=" << config.mouse_toggle_seconds << std::endl;
	file << "virtual_mouse_speed=" << config.virtual_mouse_speed << std::endl;
	file << "virtual_mouse_update_hz=" << config.virtual_mouse_update_hz << std::endl;
	file << "gyro_counts_per_dps=" << config.gyro_counts_per_dps << std::endl;
	file << "accel_counts_per_g=" << config.accel_counts_per_g << std::endl;
	file << "gyro_deadzone_dps=" << config.gyro_deadzone_dps << std::endl;
	file << "motion_gyro_map=" << format_axis_map(config.gyro_map) << std::endl;
	file << "motion_accel_map=" << format_axis_map(config.accel_map) << std::endl;
	for(int i = 0; i < SLOT_COUNT; i++)
		file << "bind_" << slot_names[i] << "=" << describe_input(config.bindings[i]) << std::endl;
	return file.good() ? 0 : 1;
}

SettingResult apply_config_setting(Config &config, const std::string &key, const std::string &value) {
	auto set_bool = [&](bool &field) {
		int v = 0;
		if(!parse_int(value, v, 0, 1))
			return SettingResult::BAD_VALUE;
		field = v;
		return SettingResult::APPLIED;
	};
	auto set_int = [&](int &field, int min_v, int max_v) {
		return parse_int(value, field, min_v, max_v) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	};

	if(key == "enabled") return set_bool(config.enabled);
	if(key == "serial_enabled") return set_bool(config.serial_enabled);
	if(key == "serial_home") return set_bool(config.serial_home);
	if(key == "serial_ds_mode") return set_bool(config.serial_ds_mode);
	if(key == "serial_ds_dpad") return set_bool(config.serial_ds_dpad);
	if(key == "whoosh_path") { config.whoosh_path = value; return SettingResult::APPLIED; }
	if(key == "serial_port") { config.serial_port = value; return SettingResult::APPLIED; }
	if(key == "ip") { config.ip = value; return SettingResult::APPLIED; }
	if(key == "touch_enabled") return set_bool(config.touch_enabled);
	if(key == "invert_y") return set_bool(config.invert_y);
	if(key == "invert_ab") return set_bool(config.invert_ab);
	if(key == "invert_xy") return set_bool(config.invert_xy);
	if(key == "deadzone") return parse_float(value, config.deadzone, 0.0f, 0.95f) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "touch_offset_x") return set_int(config.touch_offset_x, -TOUCH_SCREEN_WIDTH, TOUCH_SCREEN_WIDTH);
	if(key == "touch_offset_y") return set_int(config.touch_offset_y, -TOUCH_SCREEN_HEIGHT, TOUCH_SCREEN_HEIGHT);
	if(key == "touch1_x") return set_int(config.touch1_x, 0, TOUCH_SCREEN_WIDTH);
	if(key == "touch1_y") return set_int(config.touch1_y, 0, TOUCH_SCREEN_HEIGHT);
	if(key == "touch2_x") return set_int(config.touch2_x, 0, TOUCH_SCREEN_WIDTH);
	if(key == "touch2_y") return set_int(config.touch2_y, 0, TOUCH_SCREEN_HEIGHT);
	if(key == "left_x_axis") return set_int(config.left_x_axis, 0, NUM_JOY_AXES - 1);
	if(key == "left_y_axis") return set_int(config.left_y_axis, 0, NUM_JOY_AXES - 1);
	if(key == "right_x_axis") return set_int(config.right_x_axis, 0, NUM_JOY_AXES - 1);
	if(key == "right_y_axis") return set_int(config.right_y_axis, 0, NUM_JOY_AXES - 1);
	if(key == "send_rate_hz") return set_int(config.send_rate_hz, MIN_SEND_RATE_HZ, MAX_SEND_RATE_HZ);
	if(key == "mirror_enabled") return SettingResult::APPLIED; // Old setting: it is the slave 3DS that decides now. Ignored.
	if(key == "mirror_ip") { config.mirror_ip = value; return SettingResult::APPLIED; }
	if(key == "remap") return parse_remap(value, config.remap) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "mic_gain_db") return set_int(config.mic_gain_db, 0, 36);
	if(key == "mic_output_device") { config.mic_output_device = value; return SettingResult::APPLIED; }
	if(key == "mirror_auto_ip") return set_bool(config.mirror_auto_ip);
	if(key == "mirror_interval_ms") return set_int(config.mirror_interval_ms, MIN_MIRROR_INTERVAL_MS, MAX_MIRROR_INTERVAL_MS);
	if(key == "motion_enabled") return set_bool(config.motion_enabled);
	if(key == "sdl_buttons") return set_bool(config.sdl_buttons);
	if(key == "send_gyro") return set_bool(config.send_gyro);
	if(key == "send_accel") return set_bool(config.send_accel);
	if(key == "controller_mode") {
		if(value == "all") config.all_controllers = true;
		else if(value == "active") config.all_controllers = false;
		else return SettingResult::BAD_VALUE;
		return SettingResult::APPLIED;
	}
	if(key == "joycon_pair") return parse_joycon_pair(value, config.joycon_pair) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "virtual_mouse") return set_bool(config.virtual_mouse);
	if(key == "mouse_toggle_seconds") return parse_float(value, config.mouse_toggle_seconds, 0.5f, 30.0f) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "virtual_mouse_right_click") return set_bool(config.virtual_mouse_right_click);
	if(key == "virtual_mouse_update_hz") return set_int(config.virtual_mouse_update_hz, 10, 120);
	if(key == "virtual_mouse_speed") return parse_float(value, config.virtual_mouse_speed, 0.1f, 10.0f) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "gyro_counts_per_dps") return parse_float(value, config.gyro_counts_per_dps, 0.1f, 1000.0f) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "accel_counts_per_g") return parse_float(value, config.accel_counts_per_g, 1.0f, 30000.0f) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "gyro_deadzone_dps") return parse_float(value, config.gyro_deadzone_dps, 0.0f, 50.0f) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "motion_gyro_map") return parse_axis_map(value, config.gyro_map) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "motion_accel_map") return parse_axis_map(value, config.accel_map) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key.compare(0, 5, "bind_") == 0) {
		std::string name = key.substr(5);
		// Earlier versions called the stick clicks special1 and special2
		if(name == "special1") name = "l3";
		else if(name == "special2") name = "r3";
		for(int slot = 0; slot < SLOT_COUNT; slot++) {
			if(name == slot_names[slot]) {
				PhysicalInput input;
				if(!parse_input(value, input))
					return SettingResult::BAD_VALUE;
				config.bindings[slot] = input;
				return SettingResult::APPLIED;
			}
		}
	}
	return SettingResult::UNKNOWN_KEY;
}

bool is_valid_host(const std::string &host) {
	if(host.empty())
		return true; // Clears the address
	if(host.size() > 253)
		return false;
	if((host[0] == '.') || (host[0] == '-'))
		return false;
	bool only_digits_and_dots = true;
	for(char c : host) {
		const bool is_digit = (c >= '0') && (c <= '9');
		const bool is_letter = ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z'));
		if(!(is_digit || is_letter || (c == '.') || (c == '-') || (c == '_')))
			return false;
		if(!(is_digit || (c == '.')))
			only_digits_and_dots = false;
	}
	if(only_digits_and_dots) {
		// Looks like a number address, so it has to be a proper one ("192.168.1" or "999.1.1.1" are mistakes)
		int octets[4];
		return parse_ipv4(host, octets);
	}
	return true;
}

int load_config(const std::string &path, Config &config) {
	std::ifstream file(path);
	if(!file.good())
		return 1;
	std::string line;
	while(std::getline(file, line)) {
		if(!line.empty() && line.back() == '\r')
			line.pop_back();
		size_t eq = line.find('=');
		if(eq == std::string::npos)
			continue;
		// Bad values and unknown keys are skipped, as always
		apply_config_setting(config, line.substr(0, eq), line.substr(eq + 1));
	}
	return 0;
}

// ---------------------------------------------------------------------------
// Input resolution and protocol (direct port of domain/{input_mapper,protocol}.rs)
// ---------------------------------------------------------------------------

static bool input_active(const PhysicalInput &input, const JoystickSnapshot &snap) {
	switch(input.kind) {
		case PhysicalInput::BUTTON:
			return (input.index < MAX_JOY_BUTTONS) && snap.buttons[input.index];
		case PhysicalInput::AXIS_POS:
			return (input.index < NUM_JOY_AXES) && (snap.axes[input.index] > 0.5f);
		case PhysicalInput::AXIS_NEG:
			return (input.index < NUM_JOY_AXES) && (snap.axes[input.index] < -0.5f);
		default:
			return false;
	}
}

float apply_deadzone(float &x, float &y, float deadzone) {
	float mag = std::sqrt((x * x) + (y * y));
	if(mag <= deadzone || mag <= 0.0f) {
		x = 0.0f;
		y = 0.0f;
		return 0.0f;
	}
	float scaled = std::min((mag - deadzone) / (1.0f - deadzone), 1.0f);
	x = (x / mag) * scaled;
	y = (y / mag) * scaled;
	return scaled;
}

RawState resolve_joystick(const JoystickSnapshot &snapshot, const Config &config) {
	RawState raw;
	if(!snapshot.any_connected)
		return raw;
	for(int i = 0; i < SLOT_COUNT; i++)
		raw.active[i] = input_active(config.bindings[i], snapshot);
	// SFML: down/right are positive. The 3DS (and the source's protocol code) want up to be positive.
	raw.lx = snapshot.axes[std::min(std::max(config.left_x_axis, 0), NUM_JOY_AXES - 1)];
	raw.ly = -snapshot.axes[std::min(std::max(config.left_y_axis, 0), NUM_JOY_AXES - 1)];
	raw.rx = snapshot.axes[std::min(std::max(config.right_x_axis, 0), NUM_JOY_AXES - 1)];
	raw.ry = -snapshot.axes[std::min(std::max(config.right_y_axis, 0), NUM_JOY_AXES - 1)];
	apply_deadzone(raw.lx, raw.ly, config.deadzone);
	apply_deadzone(raw.rx, raw.ry, config.deadzone);
	return raw;
}

static std::atomic<uint32_t> sdl_owned_joystick{0}; // bit 31 = valid, then vendor (16 bits), product (16 bits)

void set_sdl_owned_joystick(bool owned, uint16_t vendor, uint16_t product) {
	sdl_owned_joystick = owned ? (0x80000000u | ((uint32_t)vendor << 16) | product) : 0;
}

bool is_sdl_owned_joystick(uint16_t vendor, uint16_t product) {
	return sdl_owned_joystick.load() == (0x80000000u | ((uint32_t)vendor << 16) | product);
}

// Adds what SDL reads from the controller: buttons are OR'd, and for each stick the larger deflection wins.
static void merge_sdl_pad(RawState &raw, const MotionSnapshot &motion, const Config &config) {
	for(int i = 0; i < SLOT_COUNT; i++)
		if(motion.pad_active[i])
			raw.active[i] = true;
	float lx = motion.pad_lx, ly = motion.pad_ly, rx = motion.pad_rx, ry = motion.pad_ry;
	apply_deadzone(lx, ly, config.deadzone);
	apply_deadzone(rx, ry, config.deadzone);
	if((lx * lx + ly * ly) > (raw.lx * raw.lx + raw.ly * raw.ly)) {
		raw.lx = lx;
		raw.ly = ly;
	}
	if((rx * rx + ry * ry) > (raw.rx * raw.rx + raw.ry * raw.ry)) {
		raw.rx = rx;
		raw.ry = ry;
	}
}

// Active-low: pressed = 0, released = 1.
// Bit layout: 0=A, 1=B, 2=Select, 3=Start, 4=Right, 5=Left, 6=Up, 7=Down, 8=R, 9=L, 10=X, 11=Y
uint32_t map_buttons(const RawState &raw, const Config &config) {
	uint32_t hid_pad = 0xFFF;
	const Slot a_src = config.invert_ab ? SLOT_B : SLOT_A;
	const Slot b_src = config.invert_ab ? SLOT_A : SLOT_B;
	const Slot x_src = config.invert_xy ? SLOT_Y : SLOT_X;
	const Slot y_src = config.invert_xy ? SLOT_X : SLOT_Y;
	const struct { Slot src; int bit; } table[] = {
		{a_src, 0}, {b_src, 1},
		{SLOT_SELECT, 2}, {SLOT_START, 3}, {SLOT_RIGHT, 4}, {SLOT_LEFT, 5},
		{SLOT_UP, 6}, {SLOT_DOWN, 7}, {SLOT_R, 8}, {SLOT_L, 9},
		{x_src, 10}, {y_src, 11}
	};
	for(const auto &entry : table)
		if(raw.active[entry.src])
			hid_pad &= ~(1u << entry.bit);
	return hid_pad;
}

uint16_t serial_mask_from_hid(uint32_t hid_pad) {
	// Index = HID bit: A B Select Start Right Left Up Down R L X Y
	static const uint16_t table[12] = {0x0010, 0x0040, 0x1000, 0x0400, 0x8000, 0x0002, 0x0001, 0x4000, 0x0200, 0x2000, 0x0008, 0x0020};
	uint16_t mask = 0;
	for(int i = 0; i < 12; i++)
		if(!(hid_pad & (1u << i)))
			mask |= table[i];
	return mask;
}

uint32_t map_ir_buttons(const RawState &raw) {
	uint32_t state = 0;
	if(raw.active[SLOT_ZR])
		state |= 1 << 1;
	if(raw.active[SLOT_ZL])
		state |= 1 << 2;
	return state;
}

uint32_t map_interface_buttons(const RawState &raw) {
	uint32_t state = 0;
	if(raw.active[SLOT_HOME])
		state |= 1;
	if(raw.active[SLOT_POWER])
		state |= 2;
	if(raw.active[SLOT_POWER_LONG])
		state |= 4;
	return state;
}

static uint32_t clamp_bits(double raw, double original, uint32_t limit) {
	// Matches Rust's saturating `as u32` (negatives and NaN become 0).
	uint32_t v = (std::isnan(raw) || raw < 0.0) ? 0 : (raw >= 4294967295.0 ? 0xFFFFFFFFu : (uint32_t)raw);
	if(v >= limit)
		return (original < 0.0) ? 0x000 : limit;
	return v;
}

// X in bits 0-11, Y in bits 12-23. Center = 0x800.
uint32_t encode_circle_pad(float x, float y, bool invert_y) {
	const double CPAD_BOUND = 0x5D0;
	double lx = x;
	double ly = invert_y ? -(double)y : (double)y;
	if((lx == 0.0) && (ly == 0.0))
		return 0x7FF7FF;
	uint32_t ux = clamp_bits((lx * CPAD_BOUND) + 0x800, lx, 0xFFF);
	uint32_t uy = clamp_bits((ly * CPAD_BOUND) + 0x800, ly, 0xFFF);
	return (uy << 12) | ux;
}

// C-stick with 45 degree rotation ("thanks, Nintendo"), IR buttons and the 0x81 magic byte.
uint32_t encode_cpp(float x, float y, bool invert_y, uint32_t ir_buttons) {
	const double CPP_BOUND = 0x7F;
	const double SQRT1_2 = 0.70710678118654752440;
	double rx = x;
	double ry = invert_y ? -(double)y : (double)y;
	if((rx == 0.0) && (ry == 0.0) && (ir_buttons == 0))
		return 0x80800081;
	uint32_t ux = clamp_bits((SQRT1_2 * (rx + ry) * CPP_BOUND) + 0x80, rx, 0xFF);
	uint32_t uy = clamp_bits((SQRT1_2 * (ry - rx) * CPP_BOUND) + 0x80, ry, 0xFF);
	return (uy << 24) | (ux << 16) | (ir_buttons << 8) | 0x81;
}

// Bit 24 = pressed, bits 12-23 = Y (12-bit), bits 0-11 = X (12-bit).
uint32_t encode_touch(int x, int y, bool pressed) {
	if(!pressed)
		return 0x2000000;
	uint32_t cx = (uint32_t)std::min(std::max(x, 0), TOUCH_SCREEN_WIDTH);
	uint32_t cy = (uint32_t)std::min(std::max(y, 0), TOUCH_SCREEN_HEIGHT);
	uint32_t tx = (0xFFFu * cx) / TOUCH_SCREEN_WIDTH;
	uint32_t ty = (0xFFFu * cy) / TOUCH_SCREEN_HEIGHT;
	return (1u << 24) | (ty << 12) | tx;
}

static void put_le32(uint8_t *dst, uint32_t v) {
	dst[0] = (uint8_t)(v & 0xFF);
	dst[1] = (uint8_t)((v >> 8) & 0xFF);
	dst[2] = (uint8_t)((v >> 16) & 0xFF);
	dst[3] = (uint8_t)((v >> 24) & 0xFF);
}

void encode_frame(uint8_t out[FRAME_SIZE], const RawState &raw, const TouchState &pointer_touch, uint32_t ui_interface_bits, const Config &config) {
	TouchState touch = pointer_touch;
	touch.x += config.touch_offset_x;
	touch.y += config.touch_offset_y;
	// Gamepad-triggered presets win over the pointer, like in the source project.
	if(raw.active[SLOT_TOUCH1]) {
		touch = {true, config.touch1_x, config.touch1_y};
	}
	else if(raw.active[SLOT_TOUCH2]) {
		touch = {true, config.touch2_x, config.touch2_y};
	}
	uint32_t hid_pad = map_buttons(raw, config);
	uint32_t touch_screen = encode_touch(touch.x, touch.y, touch.pressed);
	uint32_t circle_pad = encode_circle_pad(raw.lx, raw.ly, config.invert_y);
	uint32_t cpp = encode_cpp(raw.rx, raw.ry, config.invert_y, map_ir_buttons(raw));
	uint32_t interface_buttons = map_interface_buttons(raw) | ui_interface_bits;
	put_le32(out + 0, hid_pad);
	put_le32(out + 4, touch_screen);
	put_le32(out + 8, circle_pad);
	put_le32(out + 12, cpp);
	put_le32(out + 16, interface_buttons);
}

static void put_le16(uint8_t *dst, int16_t v) {
	const uint16_t u = (uint16_t)v;
	dst[0] = (uint8_t)(u & 0xFF);
	dst[1] = (uint8_t)(u >> 8);
}

static int16_t to_counts(float value) {
	if(std::isnan(value))
		return 0;
	// -32768 is never sent: the 3DS hid code treats it as a special value
	return (int16_t)std::lround(std::min(std::max(value, -32767.0f), 32767.0f));
}

bool encode_motion(uint8_t out[MOTION_EXT_SIZE], const MotionSnapshot &motion, const Config &config) {
	uint32_t flags = 0;
	int16_t accel[3] = {0, 0, 0};
	int16_t gyro[3] = {0, 0, 0};
	if(motion.accel_valid && config.send_accel) {
		for(int i = 0; i < 3; i++) {
			const float g = (config.accel_map.sign[i] * motion.accel[config.accel_map.src[i]]) / 9.80665f;
			accel[i] = to_counts(g * config.accel_counts_per_g);
		}
		flags |= MOTION_FLAG_ACCEL;
	}
	if(motion.gyro_valid && config.send_gyro) {
		for(int i = 0; i < 3; i++) {
			float dps = (config.gyro_map.sign[i] * motion.gyro[config.gyro_map.src[i]]) * 57.2957795f;
			if(std::fabs(dps) < config.gyro_deadzone_dps)
				dps = 0.0f;
			gyro[i] = to_counts(dps * config.gyro_counts_per_dps);
		}
		flags |= MOTION_FLAG_GYRO;
	}
	if(flags == 0)
		return false;
	for(int i = 0; i < 3; i++) {
		put_le16(out + (2 * i), accel[i]);
		put_le16(out + 6 + (2 * i), gyro[i]);
	}
	put_le32(out + 12, flags);
	return true;
}

// ---------------------------------------------------------------------------
// Networking
// ---------------------------------------------------------------------------

#ifdef _WIN32
typedef SOCKET socket_t;
static const socket_t INVALID_SOCK = INVALID_SOCKET;
static void close_socket(socket_t s) { closesocket(s); }
static void ensure_winsock() {
	static bool done = false;
	if(!done) {
		WSADATA data;
		WSAStartup(MAKEWORD(2, 2), &data);
		done = true;
	}
}
#else
typedef int socket_t;
static const socket_t INVALID_SOCK = -1;
static void close_socket(socket_t s) { ::close(s); }
static void ensure_winsock() {}
#endif

struct UdpSender::Impl {
	socket_t sock = INVALID_SOCK;
	sockaddr_in addr;
};

UdpSender::UdpSender() : impl(new Impl) {
	memset(&this->impl->addr, 0, sizeof(this->impl->addr));
}

UdpSender::~UdpSender() {
	this->close();
	delete this->impl;
}

bool UdpSender::open(const std::string &host) {
	this->close();
	ensure_winsock();
	addrinfo hints;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET; // The 3DS only does IPv4
	hints.ai_socktype = SOCK_DGRAM;
	addrinfo *result = NULL;
	if((getaddrinfo(host.c_str(), NULL, &hints, &result) != 0) || (result == NULL))
		return false;
	memcpy(&this->impl->addr, result->ai_addr, sizeof(sockaddr_in));
	freeaddrinfo(result);
	this->impl->addr.sin_family = AF_INET;
	this->impl->addr.sin_port = htons(UDP_PORT);
	this->impl->sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	return this->impl->sock != INVALID_SOCK;
}

bool UdpSender::is_open() const {
	return this->impl->sock != INVALID_SOCK;
}

bool UdpSender::send_frame(const uint8_t *frame, int size) {
	if(!this->is_open())
		return false;
	int sent = (int)sendto(this->impl->sock, (const char*)frame, size, 0, (const sockaddr*)&this->impl->addr, sizeof(this->impl->addr));
	return sent == size;
}

void UdpSender::close() {
	if(this->impl->sock != INVALID_SOCK)
		close_socket(this->impl->sock);
	this->impl->sock = INVALID_SOCK;
}

// ---------------------------------------------------------------------------
// Controller profiles
// ---------------------------------------------------------------------------

std::string format_vid_pid(uint16_t vendor, uint16_t product) {
	char text[16];
	snprintf(text, sizeof(text), "%04X:%04X", (unsigned int)vendor, (unsigned int)product);
	return text;
}

bool parse_vid_pid(const std::string &text, uint16_t &vendor, uint16_t &product) {
	std::string clean;
	for(char c : text)
		if(c != ' ' && c != '\t')
			clean += c;
	const size_t colon = clean.find(':');
	if(colon == std::string::npos)
		return false;
	auto parse_hex = [](std::string part, uint16_t &out) {
		if(part.size() > 2 && part[0] == '0' && (part[1] == 'x' || part[1] == 'X'))
			part = part.substr(2);
		if(part.empty() || part.size() > 4)
			return false;
		unsigned int value = 0;
		for(char c : part) {
			value <<= 4;
			if(c >= '0' && c <= '9') value |= (unsigned int)(c - '0');
			else if(c >= 'a' && c <= 'f') value |= (unsigned int)(c - 'a' + 10);
			else if(c >= 'A' && c <= 'F') value |= (unsigned int)(c - 'A' + 10);
			else return false;
		}
		out = (uint16_t)value;
		return true;
	};
	uint16_t v = 0, p = 0;
	if(!parse_hex(clean.substr(0, colon), v) || !parse_hex(clean.substr(colon + 1), p))
		return false;
	vendor = v;
	product = p;
	return true;
}


static bool parse_joycon_selector(const std::string &text, JoyconSelector &out) {
	std::string clean;
	for(char c : text)
		if(c != ' ' && c != '\t')
			clean += c;
	JoyconSelector selector;
	if(!clean.empty() && (clean[0] == '#')) {
		// A joystick number, 0 to 15 (SFML has 8 joysticks, but better not to depend on it)
		const std::string digits = clean.substr(1);
		if(digits.empty() || digits.size() > 2)
			return false;
		int index = 0;
		for(char c : digits) {
			if(c < '0' || c > '9')
				return false;
			index = (index * 10) + (c - '0');
		}
		if(index > 15)
			return false;
		selector.by_index = true;
		selector.index = index;
	}
	else if(!parse_vid_pid(clean, selector.vendor, selector.product))
		return false;
	out = selector;
	return true;
}

static std::string format_joycon_selector(const JoyconSelector &selector) {
	return selector.by_index ? ("#" + std::to_string(selector.index)) : format_vid_pid(selector.vendor, selector.product);
}

bool parse_joycon_pair(const std::string &text, JoyconPair &out) {
	std::string clean;
	for(char c : text)
		if(c != ' ' && c != '\t')
			clean += (char)std::tolower((unsigned char)c);
	JoyconPair pair;
	if(clean == "none")
		pair.mode = JoyconPair::NONE;
	else if(clean == "auto")
		pair.mode = JoyconPair::AUTO;
	else {
		const size_t comma = clean.find(',');
		if(comma == std::string::npos)
			return false;
		if(!parse_joycon_selector(clean.substr(0, comma), pair.left) || !parse_joycon_selector(clean.substr(comma + 1), pair.right))
			return false;
		pair.mode = JoyconPair::MANUAL;
	}
	out = pair;
	return true;
}

std::string format_joycon_pair(const JoyconPair &pair) {
	switch(pair.mode) {
		case JoyconPair::NONE: return "none";
		case JoyconPair::AUTO: return "auto";
		default: return format_joycon_selector(pair.left) + "," + format_joycon_selector(pair.right);
	}
}

bool is_profile_setting_allowed(const std::string &key) {
	// The connection to the 3DS is not something that depends on the controller
	return (key.rfind("serial_", 0) != 0) && (key != "enabled") && (key != "ip") && (key != "send_rate_hz") && (key != "touch_enabled") &&
		(key != "mirror_enabled") && (key != "mirror_ip") && (key != "mirror_auto_ip") && (key != "mirror_interval_ms") && (key != "mic_output_device") && (key != "mic_gain_db") && (key != "whoosh_path") && (key != "remap");
}

static std::string trim_text(const std::string &text) {
	const size_t first = text.find_first_not_of(" \t\r\n");
	if(first == std::string::npos)
		return "";
	const size_t last = text.find_last_not_of(" \t\r\n");
	return text.substr(first, last - first + 1);
}

static bool get_file_stamp(const std::string &path, int64_t &mtime, int64_t &size) {
	struct stat st;
	if(stat(path.c_str(), &st) != 0)
		return false;
	mtime = (int64_t)st.st_mtime;
	size = (int64_t)st.st_size;
	return true;
}

void ControllerProfiles::set_path(const std::string &new_path) {
	this->path = new_path;
	this->profiles.clear();
	this->loaded_once = false;
	this->loaded_mtime = 0;
	this->loaded_size = -1;
}

void ControllerProfiles::parse_text(const std::string &text) {
	this->profiles.clear();
	std::istringstream stream(text);
	std::string line;
	ControllerProfile *current = NULL;
	while(std::getline(stream, line)) {
		line = trim_text(line);
		if(line.empty() || line[0] == '#' || line[0] == ';')
			continue;
		if(line[0] == '[') {
			current = NULL;
			const size_t close = line.find(']');
			uint16_t vendor, product;
			if((close == std::string::npos) || (!parse_vid_pid(line.substr(1, close - 1), vendor, product)))
				continue;
			ControllerProfile &profile = this->profiles[((uint32_t)vendor << 16) | product];
			profile.vendor = vendor;
			profile.product = product;
			profile.settings.clear();
			current = &profile;
			continue;
		}
		if(current == NULL)
			continue;
		const size_t eq = line.find('=');
		if(eq == std::string::npos)
			continue;
		const std::string key = trim_text(line.substr(0, eq));
		const std::string value = trim_text(line.substr(eq + 1));
		if(key == "name")
			current->name = value;
		else
			current->settings.push_back({key, value});
	}
}

bool ControllerProfiles::reload_if_changed() {
	if(this->path.empty())
		return false;
	int64_t mtime = 0, size = -1;
	const bool exists = get_file_stamp(this->path, mtime, size);
	const int64_t known_size = exists ? size : -1;
	if(this->loaded_once && ((!exists) ? (this->loaded_size < 0) : ((mtime == this->loaded_mtime) && (size == this->loaded_size))))
		return false;
	const bool had_file = this->loaded_once && (this->loaded_size >= 0);
	this->loaded_once = true;
	this->loaded_mtime = exists ? mtime : 0;
	this->loaded_size = known_size;
	if(!exists) {
		this->profiles.clear();
		return had_file; // A file that was there is gone: that is a change. No file at all is not.
	}
	std::ifstream file(this->path);
	std::stringstream buffer;
	buffer << file.rdbuf();
	this->parse_text(buffer.str());
	return true;
}

const ControllerProfile *ControllerProfiles::find(uint16_t vendor, uint16_t product) const {
	auto it = this->profiles.find(((uint32_t)vendor << 16) | product);
	return (it == this->profiles.end()) ? NULL : &it->second;
}

bool ControllerProfiles::add_stub(uint16_t vendor, uint16_t product, const std::string &name, const Config &effective) {
	if(this->path.empty())
		return false;
	int64_t mtime, size;
	const bool existed = get_file_stamp(this->path, mtime, size) && (size > 0);
	std::ofstream file(this->path, std::ios::app);
	if(!file)
		return false;
	if(!existed) {
		file << "# Controller profiles for Input Redirection." << std::endl;
		file << "# A [VID:PID] section applies while that controller is the one read through SDL, on top of" << std::endl;
		file << "# input_redirection.cfg. Only write the settings that must be different for that controller." << std::endl;
		file << "# Any setting of input_redirection.cfg works, except enabled, ip, send_rate_hz and touch_enabled." << std::endl;
		file << "# This includes every bind_* entry, so each controller can use its own button/axis bindings." << std::endl;
		file << "# motion_enabled=0 disables sensor data for this controller (the 20-byte button frame is still sent)." << std::endl;
		file << "# Sections are added automatically the first time a controller is used. The file is read again" << std::endl;
		file << "# whenever it changes, so there is no need to restart." << std::endl;
	}
	file << std::endl;
	file << "[" << format_vid_pid(vendor, product) << "]" << std::endl;
	file << "name=" << (name.empty() ? std::string("Unknown controller") : name) << std::endl;
	file << "# Remove the # in front of a setting to use it for this controller only. Current values:" << std::endl;
	// Keep this list in sync with save_config()/apply_config_setting(). All mapping-related settings,
	// especially bind_*, belong in the controller profile so different pads can have different layouts.
	file << "# invert_y=" << effective.invert_y << std::endl;
	file << "# invert_ab=" << effective.invert_ab << std::endl;
	file << "# invert_xy=" << effective.invert_xy << std::endl;
	file << "# deadzone=" << effective.deadzone << std::endl;
	file << "# touch_offset_x=" << effective.touch_offset_x << std::endl;
	file << "# touch_offset_y=" << effective.touch_offset_y << std::endl;
	file << "# touch1_x=" << effective.touch1_x << std::endl;
	file << "# touch1_y=" << effective.touch1_y << std::endl;
	file << "# touch2_x=" << effective.touch2_x << std::endl;
	file << "# touch2_y=" << effective.touch2_y << std::endl;
	file << "# left_x_axis=" << effective.left_x_axis << std::endl;
	file << "# left_y_axis=" << effective.left_y_axis << std::endl;
	file << "# right_x_axis=" << effective.right_x_axis << std::endl;
	file << "# right_y_axis=" << effective.right_y_axis << std::endl;
	file << "# motion_enabled=" << effective.motion_enabled << std::endl;
	file << "# sdl_buttons=" << effective.sdl_buttons << std::endl;
	file << "# motion_gyro_map=" << format_axis_map(effective.gyro_map) << std::endl;
	file << "# motion_accel_map=" << format_axis_map(effective.accel_map) << std::endl;
	file << "# gyro_counts_per_dps=" << effective.gyro_counts_per_dps << std::endl;
	file << "# accel_counts_per_g=" << effective.accel_counts_per_g << std::endl;
	file << "# gyro_deadzone_dps=" << effective.gyro_deadzone_dps << std::endl;
	file << "# deadzone=" << effective.deadzone << std::endl;
	file << "# motion_gyro_map=" << format_axis_map(effective.gyro_map) << std::endl;
	file << "# motion_accel_map=" << format_axis_map(effective.accel_map) << std::endl;
	for(int i = 0; i < SLOT_COUNT; i++)
		file << "# bind_" << slot_names[i] << "=" << describe_input(effective.bindings[i]) << std::endl;
	file.flush();
	if(!file.good())
		return false;
	file.close();
	// Reading it back also records the new size/time, so this is not seen as an external change
	this->loaded_once = false;
	this->reload_if_changed();
	return true;
}

int ControllerProfiles::apply(const ControllerProfile &profile, Config &config, std::string &problems) {
	int applied = 0;
	problems.clear();
	for(const auto &setting : profile.settings) {
		if(!is_profile_setting_allowed(setting.first)) {
			problems += (problems.empty() ? "" : ", ") + std::string("'") + setting.first + "' can't be set per controller";
			continue;
		}
		const SettingResult result = apply_config_setting(config, setting.first, setting.second);
		if(result == SettingResult::APPLIED)
			applied++;
		else if(result == SettingResult::UNKNOWN_KEY)
			problems += (problems.empty() ? "" : ", ") + std::string("unknown setting '") + setting.first + "'";
		else
			problems += (problems.empty() ? "" : ", ") + std::string("bad value '") + setting.second + "' for '" + setting.first + "'";
	}
	return applied;
}

// ---------------------------------------------------------------------------
// Manager: owns the sender thread (configurable rate) and the reconnection logic
// ---------------------------------------------------------------------------

// The sender wakes up as soon as an input changes, but never sends faster than the maximum rate
static const std::chrono::microseconds MIN_SEND_GAP(1000000 / MAX_SEND_RATE_HZ);
static const int RETRY_MIN_MS = 500;
static const int RETRY_MAX_MS = 5000;

Manager::Manager() {
}

Manager::~Manager() {
	this->stop();
}

void Manager::start() {
	std::lock_guard<std::mutex> lock(this->mtx);
	if(this->running)
		return;
	this->running = true;
	this->worker = std::thread(&Manager::thread_main, this);
}

void Manager::stop() {
	{
		std::lock_guard<std::mutex> lock(this->mtx);
		if(!this->running)
			return;
		this->running = false;
	}
	this->cv.notify_all();
	if(this->worker.joinable())
		this->worker.join();
}

Config Manager::get_config() const {
	std::lock_guard<std::mutex> lock(this->mtx);
	return this->config;
}

void Manager::set_config(const Config &new_config) {
	std::lock_guard<std::mutex> lock(this->mtx);
	this->config = new_config;
	this->config_revision++;
	this->touch_redirect_active = new_config.enabled && new_config.touch_enabled;
	if(!this->touch_redirect_active)
		this->touch.pressed = false;
}

int Manager::load(const std::string &path) {
	Config loaded = this->get_config();
	int ret = load_config(path, loaded);
	if(ret == 0)
		this->set_config(loaded);
	return ret;
}

int Manager::save(const std::string &path) const {
	return save_config(path, this->get_config());
}

std::string Manager::get_autosave_path() const {
	std::lock_guard<std::mutex> lock(this->mtx);
	return this->autosave_path;
}

void Manager::set_autosave_path(const std::string &path) {
	std::lock_guard<std::mutex> lock(this->mtx);
	this->autosave_path = path;
}

bool Manager::update_config_and_save(const Config &new_config) {
	this->set_config(new_config);
	std::string path;
	{
		std::lock_guard<std::mutex> lock(this->mtx);
		path = this->autosave_path;
	}
	if(path.empty())
		return true;
	std::lock_guard<std::mutex> save_lock(this->save_mtx);
	return this->save(path) == 0;
}

void Manager::set_motion_source(std::function<MotionSnapshot()> poll_fn, std::function<void()> close_fn, std::function<void(bool, bool)> configure_fn) {
	std::lock_guard<std::mutex> lock(this->mtx);
	this->motion_poll = poll_fn;
	this->motion_close = close_fn;
	this->motion_configure = configure_fn;
}

void Manager::set_profiles_path(const std::string &path) {
	std::lock_guard<std::mutex> lock(this->mtx);
	this->profiles_path = path;
}

bool Manager::consume_motion_poll_stats(double &average_us, double &maximum_us) {
	std::lock_guard<std::mutex> lock(this->mtx);
	if(this->motion_poll_count == 0)
		return false;
	average_us = this->motion_poll_total_us / this->motion_poll_count;
	maximum_us = this->motion_poll_max_us;
	this->motion_poll_total_us = this->motion_poll_max_us = 0.0;
	this->motion_poll_count = 0;
	return true;
}

std::string Manager::get_profile_status() const {
	std::lock_guard<std::mutex> lock(this->mtx);
	return this->profile_status;
}

void Manager::update_joystick(const JoystickSnapshot &snapshot) {
	bool changed = false;
	{
		std::lock_guard<std::mutex> lock(this->mtx);
		changed = (snapshot.any_connected != this->joy.any_connected) || (snapshot.buttons != this->joy.buttons) || (snapshot.axes != this->joy.axes);
		this->joy = snapshot;
		if(changed)
			this->input_dirty = true;
	}
	if(changed)
		this->cv.notify_one(); // Don't wait for the next tick to tell the 3DS
}

bool Manager::get_last_motion(uint8_t out[MOTION_EXT_SIZE]) const {
	std::lock_guard<std::mutex> lock(this->mtx);
	memcpy(out, this->last_motion, MOTION_EXT_SIZE);
	return this->last_motion_valid;
}

void Manager::get_last_frame(uint8_t out[FRAME_SIZE]) const {
	std::lock_guard<std::mutex> lock(this->mtx);
	memcpy(out, this->last_frame, FRAME_SIZE);
}

JoystickSnapshot Manager::get_joystick_snapshot() const {
	std::lock_guard<std::mutex> lock(this->mtx);
	return this->joy;
}

void Manager::set_touch(int x, int y) {
	{
		std::lock_guard<std::mutex> lock(this->mtx);
		this->touch = {true, x, y};
		this->input_dirty = true;
	}
	this->cv.notify_one();
}

void Manager::release_touch() {
	{
		std::lock_guard<std::mutex> lock(this->mtx);
		this->touch.pressed = false;
		this->input_dirty = true;
	}
	this->cv.notify_one();
}

bool Manager::is_touch_redirect_active() const {
	// (Clicks on the window are only turned into touches on the 3DS if something is going to be sent)
	return this->touch_redirect_active && (!this->slave_pause.load() || this->slave_takes_touch.load());
}

void Manager::set_slave_pause(bool paused) {
	if(this->slave_pause.exchange(paused) == paused)
		return;
	if(!paused)
		this->slave_takes_touch = false;
	this->cv.notify_one(); // The sender notices at once
}

void Manager::set_remote_pad(bool l3, bool r3, float rx, float ry, int dpad) {
	{
		std::lock_guard<std::mutex> lock(this->mtx);
		this->remote_l3 = l3;
		this->remote_dpad = dpad & 15;
		this->remote_r3 = r3;
		this->remote_rx = rx;
		this->remote_ry = ry;
		this->remote_time = std::chrono::steady_clock::now();
		this->input_dirty = true;
	}
	this->slave_takes_touch = true;
	this->cv.notify_one();
}

TouchState Manager::get_touch() const {
	std::lock_guard<std::mutex> lock(this->mtx);
	return this->touch;
}

bool Manager::is_slave_pause() const {
	return this->slave_pause.load();
}

void Manager::set_interface_button(int bit, bool pressed) {
	if((bit < 0) || (bit > 2))
		return;
	{
		std::lock_guard<std::mutex> lock(this->mtx);
		if(pressed)
			this->ui_interface_bits |= (1u << bit);
		else
			this->ui_interface_bits &= ~(1u << bit);
		this->input_dirty = true;
	}
	this->cv.notify_one();
}

Status Manager::get_status() const {
	std::lock_guard<std::mutex> lock(this->mtx);
	return this->status;
}

std::string Manager::status_text(Status status, const std::string &ip) {
	switch(status) {
		case Status::DISABLED:
			return "Input redirection: off";
		case Status::NO_HOST_SET:
			return "Input redirection: no 3DS address set";
		case Status::PAUSED:
			return "Input redirection: paused while a slave 3DS is connected (resumes when it disconnects; settings kept, virtual mouse still works)";
		case Status::SENDING:
			return "Input redirection: sending to " + ip;
		case Status::RETRYING:
			return "Input redirection: can't reach " + ip + ", retrying...";
	}
	return "";
}

bool Manager::consume_status_change(Status &new_status, std::string &text) {
	std::lock_guard<std::mutex> lock(this->mtx);
	if(this->status == this->last_reported_status)
		return false;
	this->last_reported_status = this->status;
	new_status = this->status;
	text = status_text(this->status, this->config.ip);
	return true;
}

// ---------------------------------------------------------------------------
// Virtual mouse and motion data switch (R3 / L3)
// ---------------------------------------------------------------------------

void Manager::set_mouse_backend(MouseBackend *backend) {
	std::lock_guard<std::mutex> lock(this->mouse_mtx);
	this->mouse_backend.reset(backend);
	this->mouse_backend_open = false;
}

bool Manager::is_mouse_stick_active(int within_milliseconds) const {
	const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	return (now_ms - this->mouse_stick_active_ms.load()) <= within_milliseconds;
}

void Manager::report_mouse_gui_cost(double microseconds) {
	std::lock_guard<std::mutex> lock(this->mouse_mtx);
	this->mouse_gui_total_us += microseconds;
	this->mouse_gui_max_us = std::max(this->mouse_gui_max_us, microseconds);
	this->mouse_gui_queries++;
}

bool Manager::consume_mouse_stats(uint32_t &gui_queries, double &gui_average_us, double &gui_maximum_us, uint32_t &position_events) {
	std::lock_guard<std::mutex> lock(this->mouse_mtx);
	position_events = this->mouse_position_events.exchange(0);
	gui_queries = this->mouse_gui_queries;
	gui_average_us = (this->mouse_gui_queries > 0) ? (this->mouse_gui_total_us / this->mouse_gui_queries) : 0.0;
	gui_maximum_us = this->mouse_gui_max_us;
	const bool something = (gui_queries > 0) || (position_events > 0);
	this->mouse_gui_total_us = this->mouse_gui_max_us = 0.0;
	this->mouse_gui_queries = 0;
	return something;
}

// ---- when the window asks the system about the screen and the cursor ----
bool MouseQueryScheduler::due(std::chrono::steady_clock::time_point now, bool layout_changed, bool stick_active) {
	const bool stick_started = stick_active && (!this->stick_was_active);
	this->stick_was_active = stick_active;
	if((!this->valid) || layout_changed || stick_started)
		return true;
	const double seconds = std::chrono::duration<double>(now - this->last).count();
	return seconds >= (stick_active ? MOVING_SECONDS : IDLE_SECONDS);
}

void MouseQueryScheduler::queried(std::chrono::steady_clock::time_point now) {
	this->valid = true;
	this->last = now;
}

void MouseQueryScheduler::reset() {
	this->valid = false;
	this->stick_was_active = false;
}

bool Manager::is_motion_turned_off() const {
	return this->motion_user_off.load();
}

bool Manager::consume_notification(std::string &text, int &kind) {
	std::lock_guard<std::mutex> lock(this->mouse_mtx);
	if(this->notifications.empty())
		return false;
	text = this->notifications.front().text;
	kind = this->notifications.front().kind;
	this->notifications.erase(this->notifications.begin());
	return true;
}

void Manager::set_remote_serial(const SerialState &state, uint32_t seq, uint8_t extra, int8_t ry) {
	if(this->serial)
		this->serial->set_remote(state, seq);
	{
		std::lock_guard<std::mutex> lock(this->mtx);
		this->pad_remote_mask = state.mask;
		this->pad_remote_extra = extra;
		this->pad_remote_ry = ry;
		this->pad_remote_time = std::chrono::steady_clock::now();
		this->input_dirty = true;
	}
	this->cv.notify_all();
}

void Manager::clear_remote_serial() {
	if(this->serial)
		this->serial->clear_remote();
	std::lock_guard<std::mutex> lock(this->mtx);
	this->pad_remote_time = std::chrono::steady_clock::time_point();
}

// Caller holds mouse_mtx
void Manager::notify(const std::string &text, int kind) {
	if(this->notifications.size() >= 8)
		this->notifications.erase(this->notifications.begin());
	this->notifications.push_back({text, kind});
}

void Manager::set_mouse_area(int x, int y, int width, int height, int desktop_width, int desktop_height) {
	std::lock_guard<std::mutex> lock(this->mouse_mtx);
	this->mouse_area.valid = (width > 0) && (height > 0) && (desktop_width > 1) && (desktop_height > 1);
	this->mouse_area.x = x;
	this->mouse_area.y = y;
	this->mouse_area.width = width;
	this->mouse_area.height = height;
	this->mouse_area.desktop_width = desktop_width;
	this->mouse_area.desktop_height = desktop_height;
	this->mouse_area.time = std::chrono::steady_clock::now();
}

void Manager::set_mouse_menu_open(const void *window, bool open) {
	std::lock_guard<std::mutex> lock(this->mouse_mtx);
	if(open)
		this->mouse_unbounded_windows[window] = std::chrono::steady_clock::now();
	else
		this->mouse_unbounded_windows.erase(window);
	this->mouse_unbounded_flag = !this->mouse_unbounded_windows.empty();
}

void Manager::set_mouse_actual_position(int x, int y) {
	std::lock_guard<std::mutex> lock(this->mouse_mtx);
	this->actual_pointer.valid = true;
	this->actual_pointer.x = x;
	this->actual_pointer.y = y;
	this->actual_pointer.time = std::chrono::steady_clock::now();
}

static const double MOUSE_MAX_STEP_SECONDS = 0.05;
static const double MOUSE_TAP_SECONDS = 0.06;           // A click lasts this long at least: the 3DS is told 100+ times per second
static const float MOUSE_STICK_MOVING = 0.4f;           // Stick tilt that means "moving", not just the wobble of pressing it
static const double MOUSE_AREA_STALE_SECONDS = 6.0;     // The window stopped telling where the screen is (it only asks now and then)
static const double MOUSE_REST_BEFORE_CHECK = 0.3;      // The cursor must not have been moved by us for this long to compare it with where it is
static const double MOUSE_SAMPLE_DELAY = 0.1;           // ... and the position must have been read this long after the last move
static const double MOUSE_MISMATCH_SECONDS = 0.25;      // The cursor was somewhere else for this long: something else moved it
static const int MOUSE_POSITION_TOLERANCE = 3;          // Pixels
static const double MOUSE_MENU_LEASE_SECONDS = 0.5;         // A menu not renewed by its window for this long counts as closed
static const double MOUSE_UNBOUNDED_RESUME_TIMEOUT = 0.5; // After a menu closes: longest wait for a fresh cursor reading
static const double MOUSE_FALLBACK_WIDTH = 320.0;       // Speed reference when the screen size is unknown (3DS bottom screen)

void Manager::update_special_buttons(RawState &raw, const Config &cfg) {
	MouseState &st = this->mouse_state;
	std::lock_guard<std::mutex> lock(this->mouse_mtx);
	const auto now = std::chrono::steady_clock::now();
	double dt = (st.last_update == std::chrono::steady_clock::time_point{}) ? 0.0 : std::chrono::duration<double>(now - st.last_update).count();
	st.last_update = now;
	dt = std::min(dt, MOUSE_MAX_STEP_SECONDS);

	// Menus whose window stopped saying they are open (it was closed or recreated) are closed
	for(auto it = this->mouse_unbounded_windows.begin(); it != this->mouse_unbounded_windows.end();) {
		if(std::chrono::duration<double>(now - it->second).count() > MOUSE_MENU_LEASE_SECONDS)
			it = this->mouse_unbounded_windows.erase(it);
		else
			++it;
	}
	this->mouse_unbounded_flag = !this->mouse_unbounded_windows.empty();

	const bool l3 = raw.active[SLOT_L3];
	const bool r3 = raw.active[SLOT_R3];
	const bool down[2] = {l3, r3};
	const float stick_length = std::sqrt((raw.rx * raw.rx) + (raw.ry * raw.ry));
	const bool stick_moving = stick_length > MOUSE_STICK_MOVING;

	auto release_buttons = [&]() {
		if((st.left_sent || st.right_sent) && this->mouse_backend && this->mouse_backend_open)
			this->mouse_backend->set_buttons(false, false);
		st.left_sent = st.right_sent = false;
		st.left = MouseState::Click();
		st.right = MouseState::Click();
	};
	// Where the cursor goes for a position in the bottom screen
	auto area_is_current = [&]() {
		return this->mouse_area.valid && (std::chrono::duration<double>(now - this->mouse_area.time).count() < MOUSE_AREA_STALE_SECONDS);
	};
	auto command_position = [&](bool force) {
		const MouseArea &a = this->mouse_area;
		const int x = a.x + (int)std::lround(st.u * (a.width - 1));
		const int y = a.y + (int)std::lround(st.v * (a.height - 1));
		const bool same_area = st.command_valid && (st.command_area[0] == a.x) && (st.command_area[1] == a.y) &&
			(st.command_area[2] == a.width) && (st.command_area[3] == a.height);
		if(same_area && (x == st.command_x) && (y == st.command_y)) {
			st.command_dirty = false; // Already there: nothing to tell the system
			return;
		}
		const bool waited = std::chrono::duration<double>(now - st.last_command_time).count() >= (1.0 / std::max(cfg.virtual_mouse_update_hz, 1));
		if((!force) && same_area && (!waited)) {
			st.command_dirty = true; // Sent a little later: no more position events per second than virtual_mouse_update_hz
			return;
		}
		st.command_x = x;
		st.command_y = y;
		st.command_area[0] = a.x; st.command_area[1] = a.y; st.command_area[2] = a.width; st.command_area[3] = a.height;
		st.command_valid = true;
		st.command_dirty = false;
		st.last_command_time = now;
		st.mismatch_seconds = 0.0;
		this->mouse_position_events++;
		this->mouse_backend->move_absolute(x, y, a.desktop_width, a.desktop_height);
	};

	// ---- Hold R3: virtual mouse on/off. Hold L3: touch key mode on/off. ----
	// The timer only runs while the right stick is not moved when the mouse is on (R3 is its click, moving it is a drag).
	auto hold = [&](bool pressed, double &seconds, bool &need_release, bool counts) {
		if(!pressed) {
			seconds = 0.0;
			need_release = false;
			return false;
		}
		if(need_release)
			return false;
		if(counts)
			seconds += dt;
		else
			seconds = 0.0;
		if(seconds >= cfg.mouse_toggle_seconds) {
			seconds = 0.0;
			need_release = true; // Held until it is released: that doesn't switch again
			return true;
		}
		return false;
	};

	if(!cfg.virtual_mouse) {
		if(st.active) {
			release_buttons();
			st.active = false;
			this->mouse_mode_active = false;
			this->mouse_mode_flag = false;
			this->notify("Virtual mouse off (disabled in the settings)", 0);
		}
		st.r3_hold_seconds = 0.0;
		st.r3_need_release = false;
	}
	else if((!st.keys.mode) && hold(r3, st.r3_hold_seconds, st.r3_need_release, (!st.active) || (!stick_moving))) {
		if(st.active) {
			release_buttons();
			st.active = false;
			this->mouse_mode_active = false;
			this->mouse_mode_flag = false;
			this->notify("Virtual mouse off", 0);
		}
		else {
			std::string error;
			const bool host = this->mirror_host.load(); // Needs no system mouse
			if(!host) {
				if(!this->mouse_backend)
					this->mouse_backend.reset(create_system_mouse_backend());
				if(!this->mouse_backend)
					error = "this system has no virtual mouse support (Linux only)";
				else if(!this->mouse_backend_open)
					this->mouse_backend_open = this->mouse_backend->open(error);
			}
			if(host || this->mouse_backend_open) {
				st.toggle_used[1] = true;
				st.active = true;
				this->mouse_mode_active = true;
				this->mouse_mode_flag = true;
				st.u = st.v = host ? 0.5 : 0.0; // Top left corner of the bottom screen; the drawn pointer starts in the middle
				st.remainder_x = st.remainder_y = 0.0;
				st.command_valid = false;
				st.feedback_ok = false;
				st.mismatch_seconds = 0.0;
				st.left = MouseState::Click();
				st.right = MouseState::Click();
				this->notify(std::string("Virtual mouse on: right stick = cursor, R3 = left click") + (cfg.virtual_mouse_right_click ? ", L3 = right click" : ""), 1);
			}
			else
				this->notify("Virtual mouse unavailable: " + error, 2);
		}
	}

	// Both held in touch key mode: forget both assignments
	if(l3 && r3) st.chord = true;
	st.clear_seconds = (st.keys.mode && l3 && r3) ? st.clear_seconds + dt : 0.0;
	if(st.clear_seconds >= 1.0 && !st.l3_need_release) {
		st.keys.set[0] = st.keys.set[1] = false;
		st.l3_need_release = st.r3_need_release = true;
		this->notify("L3 and R3 assignments removed", 0);
	}

	if(cfg.virtual_mouse && hold(l3, st.l3_hold_seconds, st.l3_need_release, (!r3) && ((!st.active) || (!stick_moving)))) {
		release_buttons();
		st.toggle_used[0] = true;
		if(st.keys.mode) {
			st.keys.mode = st.active = false;
			this->notify("Touch key mode off", 0);
		}
		else { // Has its own pointer, so it needs neither the system one nor a bottom screen on the window
			if(!st.active)
				st.u = st.v = 0.5;
			st.keys.mode = st.active = true;
			this->notify("Touch key mode: right stick = pointer, L3 / R3 = assign, both = clear", 1);
		}
		this->mouse_mode_active = st.active;
		this->mouse_mode_flag = st.active;
	}
	if(!st.active)
		st.keys.mode = false;

	// The direction for a slide: the D-pad while the button is down. The one with most keys is kept, so a
	// diagonal survives its two keys being let go one after the other.
	static const Slot DPAD[4] = {SLOT_RIGHT, SLOT_LEFT, SLOT_UP, SLOT_DOWN}; // Order of the DIR_ bits
	int dpad = this->remote_dpad_now;
	for(int b = 0; b < 4; b++)
		if(raw.active[DPAD[b]])
			dpad |= 1 << b;
	auto keys_in = [](int d) { return (dir_x(d) != 0) + (dir_y(d) != 0); };
	const bool pressed_now[2] = {l3 && !st.was[0], r3 && !st.was[1]};
	for(int i = 0; i < 2; i++) {
		if(pressed_now[i])
			st.held_dir[i] = 0;
		if(down[i] && (keys_in(dpad) > 0) && (keys_in(dpad) >= keys_in(st.held_dir[i])))
			st.held_dir[i] = dpad;
	}

	bool clicked[2] = {false, false}; // Released after a press which did nothing else
	for(int i = 0; i < 2; i++) {
		clicked[i] = st.was[i] && (!down[i]) && (!st.chord) && (!st.toggle_used[i]);
		if(!down[i])
			st.toggle_used[i] = false;
	}

	// Short press in touch key mode: assign (on release, so that holding doesn't)
	for(int i = 0; i < 2; i++) {
		const bool need_release = i ? st.r3_need_release : st.l3_need_release;
		if(st.keys.mode && st.was[i] && (!down[i]) && (!st.chord) && (!need_release)) {
			st.keys.set[i] = true;
			st.keys.x[i] = st.crop[0] + (int)std::lround(st.u * (st.crop[2] - 1));
			st.keys.y[i] = st.crop[1] + (int)std::lround(st.v * (st.crop[3] - 1));
			st.keys.dir[i] = st.held_dir[i];
			st.keys.fit(i);
			this->notify(std::string(i ? "R3" : "L3") + " assigned" + (st.keys.dir[i] ? ": slide " + dir_name(st.keys.dir[i]) : std::string()), 1);
		}
		st.was[i] = down[i];
	}
	if((!l3) && (!r3))
		st.chord = false;

	st.keys.pointer = st.active && (st.keys.mode || this->mirror_host.load() || area_is_current());
	auto place_pointer = [&]() {
		st.keys.px = st.crop[0] + (int)std::lround(st.u * (st.crop[2] - 1));
		st.keys.py = st.crop[1] + (int)std::lround(st.v * (st.crop[3] - 1));
	};
	place_pointer();

	// Normal mode: a tap spot is touched for as long as the button is held. A slide is played once per press:
	// touch, slide, lift (the sender holds mtx here)
	static const double SLIDE_HOLD = 0.05, SLIDE_MOVE = 0.15; // Seconds still at each end, and moving
	if(st.touching >= 0) {
		const int i = st.touching;
		const double t = std::chrono::duration<double>(now - st.slide_start).count();
		bool done = st.active || (!st.keys.set[i]);
		if(st.keys.dir[i] == 0)
			done = done || (!down[i]);
		else
			done = done || (t >= SLIDE_HOLD * 2 + SLIDE_MOVE);
		if(done) {
			this->touch.pressed = false;
			st.touching = -1;
		}
		else if(st.keys.dir[i] != 0) {
			const double part = std::min(std::max((t - SLIDE_HOLD) / SLIDE_MOVE, 0.0), 1.0) * SLIDE_PIXELS;
			this->touch = {true, st.keys.x[i] + (int)std::lround(dir_x(st.keys.dir[i]) * part), st.keys.y[i] + (int)std::lround(dir_y(st.keys.dir[i]) * part)};
		}
	}
	for(int i = 0; i < 2; i++) {
		const bool trigger = st.keys.dir[i] ? pressed_now[i] : down[i];
		if((!st.active) && (st.touching < 0) && trigger && st.keys.set[i] && !(i ? st.r3_need_release : st.l3_need_release)) {
			this->touch = {true, st.keys.x[i], st.keys.y[i]};
			st.touching = i;
			st.slide_start = now;
		}
	}
	this->sliding = (st.touching >= 0) && (st.keys.dir[st.touching] != 0);

	if(!st.active) {
		st.was_unbounded = false;
		return;
	}

	if(st.keys.mode) {
		if(stick_moving) {
			const double length = std::min(stick_length, 1.0f);
			const double step = length * length * cfg.virtual_mouse_speed * dt / stick_length;
			st.u = std::min(std::max(st.u + raw.rx * step, 0.0), 1.0);
			st.v = std::min(std::max(st.v - raw.ry * step * st.crop[2] / st.crop[3], 0.0), 1.0);
			place_pointer();
		}
		raw.rx = raw.ry = 0.0f; // Not the C stick while it moves the pointer
		for(Slot slot : DPAD) // The D-pad chooses slide directions here, the game doesn't get it
			raw.active[slot] = false;
		return;
	}

	// ---- Virtual mouse on the mirrored screen: moves the drawn pointer, clicks go to the menu ----
	if(this->mirror_host.load()) {
		release_buttons();
		st.command_valid = false;
		st.was_unbounded = false;
		if(stick_moving) {
			const double length = std::min(stick_length, 1.0f);
			const double step = length * length * cfg.virtual_mouse_speed * dt / stick_length;
			st.u = std::min(std::max(st.u + raw.rx * step, 0.0), 1.0);
			st.v = std::min(std::max(st.v - raw.ry * step * st.crop[2] / st.crop[3], 0.0), 1.0);
			place_pointer();
			this->mouse_stick_active_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
		}
		raw.rx = raw.ry = 0.0f;
		if(clicked[1])
			this->mirror_clicks.push_back({false, st.u, st.v});
		if(clicked[0] && cfg.virtual_mouse_right_click)
			this->mirror_clicks.push_back({true, st.u, st.v});
		return;
	}
	if(!this->mouse_backend_open) { // Switched on while the pointer was the mirrored one
		std::string error;
		if(!this->mouse_backend)
			this->mouse_backend.reset(create_system_mouse_backend());
		if(this->mouse_backend)
			this->mouse_backend_open = this->mouse_backend->open(error);
		if(!this->mouse_backend_open)
			return;
	}

	// ---- Virtual mouse is on ----
	// The right stick is the mouse, not the C stick of the 3DS
	const float rx = raw.rx, ry = raw.ry;
	raw.rx = 0.0f;
	raw.ry = 0.0f;

	// A menu is open in a window: the cursor must be able to go anywhere to reach all of it
	const bool unbounded = !this->mouse_unbounded_windows.empty();
	const bool area_ok = area_is_current();
	const MouseArea &area = this->mouse_area;
	const float magnitude = std::min(stick_length, 1.0f);
	// Movement: the further the stick is tilted, the faster (squared, so small tilts are precise). The speed is in
	// widths of the bottom screen per second, so it doesn't depend on how big that screen is shown.
	double move_x = 0.0, move_y = 0.0; // In widths of the screen
	if(stick_length > 0.0f) {
		const double widths_per_second = (double)(magnitude * magnitude) * cfg.virtual_mouse_speed;
		move_x = (double)(rx / stick_length) * widths_per_second * dt;
		move_y = (double)(-ry / stick_length) * widths_per_second * dt; // Stick up is positive, screen down is
	}

	if(stick_length > 0.0f)
		this->mouse_stick_active_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();

	bool resume_waiting = false;
	if(unbounded) {
		st.was_unbounded = true;
		st.unbounded_last_time = now;
	}
	else if(st.was_unbounded && area_ok) {
		// The menu was just closed: the cursor continues from where it is now (put in the area), not from where it was
		// before the menu was opened. The reading must be newer than the last unbounded move.
		const bool fresh = this->actual_pointer.valid && (this->actual_pointer.time >= st.unbounded_last_time);
		const bool timed_out = std::chrono::duration<double>(now - st.unbounded_last_time).count() >= MOUSE_UNBOUNDED_RESUME_TIMEOUT;
		if(fresh) {
			const int px = std::min(std::max(this->actual_pointer.x - area.x, 0), std::max(area.width - 1, 0));
			const int py = std::min(std::max(this->actual_pointer.y - area.y, 0), std::max(area.height - 1, 0));
			st.u = (area.width > 1) ? ((double)px / (area.width - 1)) : 0.0;
			st.v = (area.height > 1) ? ((double)py / (area.height - 1)) : 0.0;
			st.command_valid = false; // The cursor is put in the area right away
			st.feedback_ok = false;
			st.was_unbounded = false;
		}
		else if(timed_out)
			st.was_unbounded = false; // No reading: back to the last known position in the area
		else
			resume_waiting = true; // The window is asked for the cursor position, it comes in a moment
	}
	else if(st.was_unbounded)
		st.was_unbounded = false;

	if(area_ok && (!unbounded) && resume_waiting) {
		// Nothing moves for a moment (a few milliseconds) until the cursor is read
	}
	else if(area_ok && (!unbounded)) {
		// The cursor can't leave the area: its position is kept in the area and the system cursor is put there
		const bool area_changed = (!st.command_valid) || (st.command_area[0] != area.x) || (st.command_area[1] != area.y) ||
			(st.command_area[2] != area.width) || (st.command_area[3] != area.height);
		// Something else moved the cursor (a real mouse): follow it if it is in the area, else go back to the corner.
		// The window only reads the cursor position now and then, so that reading is only compared with where the
		// cursor was put when it could have arrived there: we have not moved it for a moment, and the position was
		// read after that. While the stick is moving the cursor, the reading is always behind and means nothing.
		if((!area_changed) && this->actual_pointer.valid && st.command_valid && (!st.command_dirty)) {
			const double since_command = std::chrono::duration<double>(now - st.last_command_time).count();
			const double sample_after_command = std::chrono::duration<double>(this->actual_pointer.time - st.last_command_time).count();
			if((since_command >= MOUSE_REST_BEFORE_CHECK) && (sample_after_command >= MOUSE_SAMPLE_DELAY) && (this->actual_pointer.time != st.last_sample_checked)) {
				st.last_sample_checked = this->actual_pointer.time; // Each reading is looked at once
				const int dx = this->actual_pointer.x - st.command_x, dy = this->actual_pointer.y - st.command_y;
				if((std::abs(dx) <= MOUSE_POSITION_TOLERANCE) && (std::abs(dy) <= MOUSE_POSITION_TOLERANCE))
					st.feedback_ok = true;
				else if(st.feedback_ok) {
					const int px = this->actual_pointer.x - area.x, py = this->actual_pointer.y - area.y;
					if((px >= 0) && (py >= 0) && (px < area.width) && (py < area.height)) {
						st.u = (area.width > 1) ? ((double)px / (area.width - 1)) : 0.0;
						st.v = (area.height > 1) ? ((double)py / (area.height - 1)) : 0.0;
					}
					else
						st.u = st.v = 0.0;
					command_position(true);
				}
			}
		}
		// The width in pixels is what a width of the screen is worth, the same on both axes
		const double old_u = st.u, old_v = st.v;
		st.u = std::min(std::max(st.u + move_x, 0.0), 1.0);
		st.v = std::min(std::max(st.v + move_y * ((double)area.width / (double)area.height), 0.0), 1.0);
		if(area_changed || (st.u != old_u) || (st.v != old_v) || st.command_dirty)
			command_position(area_changed);
	}
	else {
		// No window showing the bottom screen (or it doesn't say where it is), or a menu is open: relative moves, not
		// kept in an area. With a menu open the speed is the same as in the area (a width of the bottom screen).
		st.command_valid = false;
		st.feedback_ok = false;
		const double speed_width = (unbounded && area.valid && (area.width > 0)) ? (double)area.width : MOUSE_FALLBACK_WIDTH;
		st.remainder_x += move_x * speed_width;
		st.remainder_y += move_y * speed_width;
		const int dx = (int)st.remainder_x, dy = (int)st.remainder_y;
		st.remainder_x -= dx;
		st.remainder_y -= dy;
		if((dx != 0) || (dy != 0))
			this->mouse_backend->move_relative(dx, dy);
	}

	// ---- Clicks: R3 is the left one, L3 the right one ----
	auto update_click = [&](MouseState::Click &c, bool pressed, bool blocked, bool &sent_state, bool &other_state, bool is_left) {
		bool want_sent = sent_state;
		if(blocked) {
			// Just switched (the button is still held), or not available: nothing, and nothing stays pressed
			if(c.state == MouseState::Click::DOWN || c.state == MouseState::Click::TAP)
				want_sent = false;
			c = MouseState::Click();
		}
		else {
			switch(c.state) {
				case MouseState::Click::IDLE:
					if(pressed)
						c.state = MouseState::Click::PENDING;
					break;
				case MouseState::Click::PENDING:
					if(!pressed) {
						want_sent = true; // A short press: the click happens now, and lasts a little
						c.state = MouseState::Click::TAP;
						c.tap_remaining = MOUSE_TAP_SECONDS;
					}
					else if(stick_moving) {
						want_sent = true; // Dragging
						c.state = MouseState::Click::DOWN;
					}
					break;
				case MouseState::Click::DOWN:
					if(!pressed) {
						want_sent = false;
						c.state = MouseState::Click::IDLE;
					}
					break;
				case MouseState::Click::TAP:
					c.tap_remaining -= dt;
					if(c.tap_remaining <= 0.0) {
						want_sent = false;
						c.state = MouseState::Click::IDLE;
					}
					break;
			}
		}
		(void)other_state; (void)is_left;
		sent_state = want_sent;
	};
	bool left_sent = st.left_sent, right_sent = st.right_sent;
	update_click(st.left, r3, st.r3_need_release || st.keys.mode, left_sent, right_sent, true);
	update_click(st.right, l3, st.l3_need_release || st.keys.mode || (!cfg.virtual_mouse_right_click), right_sent, left_sent, false);
	if((left_sent != st.left_sent) || (right_sent != st.right_sent)) {
		this->mouse_backend->set_buttons(left_sent, right_sent);
		st.left_sent = left_sent;
		st.right_sent = right_sent;
	}
}

// ---------------------------------------------------------------------------
// Controller in use
// ---------------------------------------------------------------------------

// Whether the state of a controller changed in a way that means somebody is using it (a button pressed, or a
// stick/trigger moved noticeably), as opposed to a stick that just drifts a bit
static bool device_in_use(const JoystickSnapshot::Device &now, const JoystickSnapshot::Device *before) {
	for(int i = 0; i < MAX_JOY_BUTTONS; i++)
		if(now.buttons[i] && ((before == NULL) || (!before->buttons[i])))
			return true;
	if(before == NULL)
		return false;
	for(int i = 0; i < NUM_JOY_AXES; i++) {
		const float delta = std::fabs(now.axes[i] - before->axes[i]);
		if((delta >= 0.1f) && ((std::fabs(now.axes[i]) >= 0.3f) || (std::fabs(before->axes[i]) >= 0.3f)))
			return true;
	}
	return false;
}

// The merge of every joystick: buttons OR'd, the axis moved the most wins
static void rebuild_merged_joystick(JoystickSnapshot &snapshot) {
	snapshot.any_connected = !snapshot.devices.empty();
	snapshot.buttons.fill(false);
	snapshot.axes.fill(0.0f);
	for(const JoystickSnapshot::Device &device : snapshot.devices) {
		for(int i = 0; i < MAX_JOY_BUTTONS; i++)
			if(device.buttons[i])
				snapshot.buttons[i] = true;
		for(int i = 0; i < NUM_JOY_AXES; i++)
			if(std::fabs(device.axes[i]) > std::fabs(snapshot.axes[i]))
				snapshot.axes[i] = device.axes[i];
	}
}

static bool joycon_selector_matches(const JoyconSelector &selector, const JoystickSnapshot::Device &device) {
	if(selector.by_index)
		return (int)device.index == selector.index;
	return (device.vendor == selector.vendor) && (device.product == selector.product);
}

// A Joy-Con pair is one controller: when SDL reads it (as one controller or as its halves), the SFML joysticks of
// the Joy-Cons are skipped; otherwise the two SFML joysticks become one: the left Joy-Con's stick is the left stick,
// the right Joy-Con's stick the right one, and the buttons of both are added.
static void apply_joycon_pair(JoystickSnapshot &snapshot, const MotionSnapshot &motion, const Config &cfg) {
	if(cfg.joycon_pair.mode == JoyconPair::NONE)
		return;
	JoyconSelector left_selector = cfg.joycon_pair.left, right_selector = cfg.joycon_pair.right;
	if(cfg.joycon_pair.mode == JoyconPair::AUTO) {
		left_selector = JoyconSelector();
		left_selector.vendor = 0x057E; left_selector.product = 0x2006;  // Joy-Con (L)
		right_selector = JoyconSelector();
		right_selector.vendor = 0x057E; right_selector.product = 0x2007; // Joy-Con (R)
	}
	int left = -1, right = -1;
	for(size_t i = 0; i < snapshot.devices.size(); i++) {
		if((left < 0) && joycon_selector_matches(left_selector, snapshot.devices[i]))
			left = (int)i;
		else if((right < 0) && joycon_selector_matches(right_selector, snapshot.devices[i]))
			right = (int)i;
	}
	const bool sdl_present = cfg.sdl_buttons && motion.pad_valid;
	if(sdl_present && (motion.pad_joycon != MotionSnapshot::JOYCON_NONE)) {
		// What SDL reads is not read a second time through SFML
		std::vector<JoystickSnapshot::Device> kept;
		for(size_t i = 0; i < snapshot.devices.size(); i++) {
			const bool is_left = ((int)i == left), is_right = ((int)i == right);
			const bool covered = (motion.pad_joycon == MotionSnapshot::JOYCON_PAIR) ? (is_left || is_right) :
				((motion.pad_joycon == MotionSnapshot::JOYCON_LEFT) ? is_left : is_right);
			if(!covered)
				kept.push_back(snapshot.devices[i]);
		}
		snapshot.devices = kept;
		rebuild_merged_joystick(snapshot);
		return;
	}
	if((left < 0) || (right < 0))
		return;
	JoystickSnapshot::Device pair = snapshot.devices[left];
	const JoystickSnapshot::Device &r = snapshot.devices[right];
	const JoystickSnapshot::Device l = snapshot.devices[left];
	pair.buttons_present = l.buttons_present || r.buttons_present;
	for(int i = 0; i < MAX_JOY_BUTTONS; i++)
		pair.buttons[i] = l.buttons[i] || r.buttons[i];
	for(int i = 0; i < NUM_JOY_AXES; i++)
		pair.axes[i] = (std::fabs(l.axes[i]) >= std::fabs(r.axes[i])) ? l.axes[i] : r.axes[i];
	const int lx = std::min(std::max(cfg.left_x_axis, 0), NUM_JOY_AXES - 1), ly = std::min(std::max(cfg.left_y_axis, 0), NUM_JOY_AXES - 1);
	const int rx = std::min(std::max(cfg.right_x_axis, 0), NUM_JOY_AXES - 1), ry = std::min(std::max(cfg.right_y_axis, 0), NUM_JOY_AXES - 1);
	// Each Joy-Con has a single stick, as the first two axes
	pair.axes[lx] = l.axes[0];
	pair.axes[ly] = l.axes[1];
	pair.axes[rx] = r.axes[0];
	pair.axes[ry] = r.axes[1];
	std::vector<JoystickSnapshot::Device> merged;
	for(size_t i = 0; i < snapshot.devices.size(); i++) {
		if((int)i == left)
			merged.push_back(pair);
		else if((int)i != right)
			merged.push_back(snapshot.devices[i]);
	}
	snapshot.devices = merged;
	rebuild_merged_joystick(snapshot);
}

JoystickSnapshot Manager::select_joystick_snapshot(const JoystickSnapshot &input_snapshot, const MotionSnapshot &motion, const Config &cfg, bool &sdl_selected) {
	JoystickSnapshot snapshot = input_snapshot;
	apply_joycon_pair(snapshot, motion, cfg);
	ActiveController &ac = this->active_controller;
	const bool sdl_present = cfg.sdl_buttons && motion.pad_valid;
	sdl_selected = sdl_present;
	if(cfg.all_controllers)
		return snapshot;
	const auto now = std::chrono::steady_clock::now();

	// The SDL controller
	if(sdl_present) {
		bool used = false;
		if(ac.previous_sdl_valid) {
			for(int i = 0; i < SLOT_COUNT; i++)
				if(motion.pad_active[i] && (!ac.previous_sdl_buttons[i]))
					used = true;
			const float axes[4] = {motion.pad_lx, motion.pad_ly, motion.pad_rx, motion.pad_ry};
			for(int i = 0; i < 4; i++) {
				const float delta = std::fabs(axes[i] - ac.previous_sdl_axes[i]);
				if((delta >= 0.1f) && ((std::fabs(axes[i]) >= 0.3f) || (std::fabs(ac.previous_sdl_axes[i]) >= 0.3f)))
					used = true;
			}
		}
		if(used) {
			ac.sdl_activity = now;
			ac.source = 0;
		}
		ac.previous_sdl_buttons = motion.pad_active;
		ac.previous_sdl_axes[0] = motion.pad_lx; ac.previous_sdl_axes[1] = motion.pad_ly;
		ac.previous_sdl_axes[2] = motion.pad_rx; ac.previous_sdl_axes[3] = motion.pad_ry;
		ac.previous_sdl_valid = true;
	}
	else {
		ac.previous_sdl_valid = false;
		if(ac.source == 0)
			ac.source = -1;
	}

	// The SFML joysticks
	bool seen[16] = {};
	for(const JoystickSnapshot::Device &device : snapshot.devices) {
		if(device.index >= 16)
			continue;
		seen[device.index] = true;
		const JoystickSnapshot::Device *before = ac.previous_valid[device.index] ? &ac.previous[device.index] : NULL;
		// A controller that SDL also reports (a Joy-Con pair is one controller for SDL and two for SFML) must not take
		// over just because it moved at the same time: the SDL one wins when it was used at about the same time.
		if(device_in_use(device, before)) {
			const bool sdl_recent = sdl_present && ((now - ac.sdl_activity) < std::chrono::milliseconds(300)) && (ac.sdl_activity != std::chrono::steady_clock::time_point{});
			if(!sdl_recent) {
				ac.sfml_activity[device.index] = now;
				ac.source = 1 + (int)device.index;
			}
		}
		ac.previous[device.index] = device;
		ac.previous_valid[device.index] = true;
	}
	for(int i = 0; i < 16; i++) {
		if((!seen[i]) && ac.previous_valid[i]) {
			ac.previous_valid[i] = false;
			if(ac.source == 1 + i)
				ac.source = -1;
		}
	}

	if(ac.source < 0)
		return snapshot; // Nothing used yet: everything is idle, so merging is the same as picking one
	if(ac.source == 0) {
		sdl_selected = true;
		return JoystickSnapshot(); // The SDL controller: the SFML joysticks are ignored
	}
	// One SFML joystick
	sdl_selected = false;
	JoystickSnapshot only;
	for(const JoystickSnapshot::Device &device : snapshot.devices) {
		if((int)device.index == (ac.source - 1)) {
			only.any_connected = true;
			only.buttons = device.buttons;
			only.axes = device.axes;
			only.devices.push_back(device);
		}
	}
	return only;
}

int Manager::build_frame(uint8_t out[MOTION_FRAME_SIZE], bool neutral, const MotionSnapshot &motion, const Config &cfg) {
	// Caller holds mtx. cfg is the config with the profile of the controller in use applied.
	if(neutral) {
		encode_frame(out, RawState(), TouchState(), 0, cfg);
		return FRAME_SIZE;
	}
	bool sdl_selected = false;
	const JoystickSnapshot used_joystick = this->select_joystick_snapshot(this->joy, motion, cfg, sdl_selected);
	RawState raw = resolve_joystick(used_joystick, cfg);
	if(cfg.sdl_buttons && motion.pad_valid && sdl_selected)
		merge_sdl_pad(raw, motion, cfg);
	this->remote_dpad_now = 0;
	if(this->slave_pause.load() && (std::chrono::steady_clock::now() - this->remote_time < std::chrono::milliseconds(700))) {
		this->remote_dpad_now = this->remote_dpad;
		raw.active[SLOT_L3] = raw.active[SLOT_L3] || this->remote_l3;
		raw.active[SLOT_R3] = raw.active[SLOT_R3] || this->remote_r3;
		if((this->remote_rx * this->remote_rx + this->remote_ry * this->remote_ry) > (raw.rx * raw.rx + raw.ry * raw.ry)) {
			raw.rx = this->remote_rx;
			raw.ry = this->remote_ry;
		}
	}
	this->update_special_buttons(raw, cfg); // Also takes the right stick away from the 3DS while the mouse mode is on
	encode_frame(out, raw, this->touch, this->ui_interface_bits, cfg);
	{
		const auto now = std::chrono::steady_clock::now();
		const bool fresh = now - this->pad_remote_time < std::chrono::milliseconds(500);
		uint16_t mask = fresh ? this->pad_remote_mask : 0;
		bool zl = fresh && (this->pad_remote_extra & 1), zr = fresh && (this->pad_remote_extra & 2);
		float ry = fresh ? this->pad_remote_ry / 100.0f : 0.0f;
		if(cfg.enabled) {
			mask |= serial_mask_from_hid((uint32_t)out[0] | ((uint32_t)out[1] << 8));
			zl = zl || raw.active[SLOT_ZL];
			zr = zr || raw.active[SLOT_ZR];
			if(std::fabs(raw.ry) > std::fabs(ry))
				ry = raw.ry;
		}
		const uint16_t combo = 0x1000 | 0x2000 | 0x0200; // Select, L, R
		const DsControls::Result r = this->ds_controls.update((mask & combo) == combo, zl, zr, ry, this->config.serial_ds_mode,
			std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
		if(r.toggle) {
			this->config.serial_ds_mode = !this->config.serial_ds_mode;
			this->config_revision++;
		}
		if(r.gain_step != 0) {
			this->config.mic_gain_db = std::min(std::max(this->config.mic_gain_db + r.gain_step, 0), 36);
			this->config_revision++;
		}
		this->ds_pending.toggle |= r.toggle;
		this->ds_pending.whoosh |= r.whoosh;
		this->ds_pending.gain_step += r.gain_step;
		if(this->config.serial_ds_mode) // ZL, ZR and the right stick are controls of this program now
			put_le32(out + 12, 0x80800081);
	}
	if(this->serial) {
		SerialState pad;
		const bool up = this->serial->connected();
		if(cfg.enabled && up) {
			pad.mask = serial_mask_from_hid((uint32_t)out[0] | ((uint32_t)out[1] << 8));
			if(cfg.serial_home && (out[16] & 1))
				pad.mask |= SERIAL_HOME;
			pad.x = (int8_t)std::lround(std::min(std::max(raw.lx, -1.0f), 1.0f) * 100.0f);
			pad.y = (int8_t)std::lround(std::min(std::max(cfg.invert_y ? -raw.ly : raw.ly, -1.0f), 1.0f) * 100.0f);
		}
		this->serial->set_local(pad);
		if(up) {
			// Those go over the wire now: neutral in the network frame, so nothing is pressed twice
			put_le32(out + 0, 0xFFF);
			put_le32(out + 8, 0x7FF7FF);
			if(cfg.serial_home)
				out[16] &= (uint8_t)~1u;
		}
	}
	memcpy(this->last_frame, out, FRAME_SIZE);
	// Old Luma3DS builds only understand the 20 bytes frame, so the motion part is only added when there is motion
	this->last_motion_valid = cfg.motion_enabled && encode_motion(out + FRAME_SIZE, motion, cfg);
	int size = FRAME_SIZE;
	if(this->last_motion_valid) {
		memcpy(this->last_motion, out + FRAME_SIZE, MOTION_EXT_SIZE);
		size = MOTION_FRAME_SIZE;
	}
	return size;
}

void Manager::thread_main() {
	UdpSender sender;
	std::string opened_host;
	bool was_sending = false;
	bool serial_was_up = false;
	int backoff_ms = RETRY_MIN_MS;
	auto next_retry = std::chrono::steady_clock::now();
	auto next_tick = std::chrono::steady_clock::now();
	auto last_loop = next_tick - MIN_SEND_GAP;

	std::unique_lock<std::mutex> lock(this->mtx);
	const std::function<MotionSnapshot()> poll_motion = this->motion_poll;
	const std::function<void()> close_motion = this->motion_close;
	const std::function<void(bool, bool)> configure_motion = this->motion_configure;
	int configured_gyro = -1, configured_accel = -1; // What the motion backend was last told to read
	ControllerProfiles profiles;
	profiles.set_path(this->profiles_path);
	// What the effective config was computed from, so it is only recomputed when one of these changes
	Config profile_cfg;
	uint32_t profile_cfg_key = 0;       // (vendor << 16) | product of the controller, 0 = none
	uint32_t profile_cfg_revision = 0;
	bool profile_cfg_valid = false;
	auto next_profile_check = std::chrono::steady_clock::now();
	while(this->running) {
		const Config cfg = this->config;
		const uint32_t cfg_revision = this->config_revision;
		lock.unlock();

		// Sensors are read here, on this thread, right before building the frame: no extra latency and no
		// dependency on how fast the window is being polled.
		MotionSnapshot motion;
		const bool motion_on = cfg.motion_enabled && (!this->motion_user_off.load()); // L3 held turns it off/on
		if(this->serial)
			this->serial->configure(cfg.serial_enabled, cfg.serial_port, cfg.serial_ds_mode && cfg.serial_ds_dpad);
		const bool serial_up = this->is_serial_connected();
		if(serial_up != serial_was_up) {
			std::lock_guard<std::mutex> mouse_lock(this->mouse_mtx);
			this->notify(serial_up ? "Serial pad connected" : "Serial pad disconnected", serial_up ? 1 : 0);
			serial_was_up = serial_up;
		}
		if(poll_motion && cfg.enabled && (motion_on || cfg.sdl_buttons) && (serial_up || cfg.serial_ds_mode || !cfg.ip.empty())) {
			// Only read the sensors that are sent: a sensor nobody uses is not worth the Bluetooth traffic
			const int want_gyro = (motion_on && cfg.send_gyro) ? 1 : 0;
			const int want_accel = (motion_on && cfg.send_accel) ? 1 : 0;
			if(configure_motion && ((want_gyro != configured_gyro) || (want_accel != configured_accel))) {
				configure_motion(want_gyro != 0, want_accel != 0);
				configured_gyro = want_gyro;
				configured_accel = want_accel;
			}
			const auto poll_start = std::chrono::steady_clock::now();
			motion = poll_motion();
			const double poll_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - poll_start).count();
			std::lock_guard<std::mutex> stats_lock(this->mtx);
			this->motion_poll_total_us += poll_us;
			this->motion_poll_max_us = std::max(this->motion_poll_max_us, poll_us);
			this->motion_poll_count++;
		}
		set_sdl_owned_joystick(cfg.sdl_buttons && motion.pad_valid, motion.pad_vendor, motion.pad_product);

		// Settings of the controller in use (by VID:PID) on top of the general ones
		Config effective = cfg;
		std::string new_profile_status;
		if(!profiles.get_path().empty()) {
			const uint32_t key = motion.pad_valid ? (((uint32_t)motion.pad_vendor << 16) | motion.pad_product) : 0;
			const auto now_check = std::chrono::steady_clock::now();
			bool file_changed = false;
			if(now_check >= next_profile_check) {
				// stat() on the file twice a second is nothing, and edits show up without restarting
				file_changed = profiles.reload_if_changed();
				next_profile_check = now_check + std::chrono::milliseconds(500);
			}
			if((!profile_cfg_valid) || (key != profile_cfg_key) || (cfg_revision != profile_cfg_revision) || file_changed) {
				profile_cfg = cfg;
				if(key == 0) {
					new_profile_status = "no controller read through SDL: using the general settings";
				}
				else {
					const std::string id = format_vid_pid(motion.pad_vendor, motion.pad_product);
					const ControllerProfile *profile = profiles.find(motion.pad_vendor, motion.pad_product);
					if(profile == NULL) {
						if(profiles.add_stub(motion.pad_vendor, motion.pad_product, motion.pad_name, cfg)) {
							new_profile_status = "added a section for '" + std::string(motion.pad_name) + "' (" + id + ") to " + profiles.get_path() + ": it uses the general settings until you change it";
							profile = profiles.find(motion.pad_vendor, motion.pad_product);
						}
						else
							new_profile_status = "could not write " + profiles.get_path() + " to add a section for " + id;
					}
					if(profile != NULL) {
						std::string problems;
						const int applied = ControllerProfiles::apply(*profile, profile_cfg, problems);
						if(new_profile_status.empty() || (applied > 0)) {
							new_profile_status = "controller '" + std::string(motion.pad_name) + "' (" + id + "): profile with " + std::to_string(applied) + " setting(s) applied";
							if(applied == 0)
								new_profile_status += " (nothing to override: the general settings are used)";
						}
						if(!problems.empty())
							new_profile_status += "; ignored: " + problems;
					}
				}
				profile_cfg_key = key;
				profile_cfg_revision = cfg_revision;
				profile_cfg_valid = true;
			}
			effective = profile_cfg;
		}
		if(this->motion_user_off.load())
			effective.motion_enabled = false;

		lock.lock();
		if(!new_profile_status.empty())
			this->profile_status = new_profile_status;
		uint8_t frame[MOTION_FRAME_SIZE];
		uint8_t neutral_frame[MOTION_FRAME_SIZE];
		const int frame_size = this->build_frame(frame, false, motion, effective);
		this->build_frame(neutral_frame, true, MotionSnapshot(), effective);
		this->input_dirty = false;
		const DsControls::Result ds = this->ds_pending;
		this->ds_pending = DsControls::Result();
		const Config latest = this->config;
		const std::string settings_path = this->autosave_path;
		lock.unlock();

		if(ds.toggle || (ds.gain_step != 0)) {
			const std::string text = ds.toggle ? std::string(latest.serial_ds_mode ? "DS mode on" : "DS mode off")
				: ("Mic gain: " + std::to_string(latest.mic_gain_db) + " dB");
			printf("%s\n", text.c_str());
			fflush(stdout);
			{
				std::lock_guard<std::mutex> mouse_lock(this->mouse_mtx);
				this->notify(text, 1);
			}
			if(!settings_path.empty()) {
				std::lock_guard<std::mutex> save_lock(this->save_mtx);
				this->save(settings_path);
			}
		}
		if(ds.whoosh && this->whoosh_player) {
			std::string path = latest.whoosh_path;
			if(path.empty())
				path = settings_path.substr(0, settings_path.find_last_of("/\\") + 1) + "whoosh.wav";
			if(!this->whoosh_player(latest.mic_output_device, path)) {
				std::lock_guard<std::mutex> mouse_lock(this->mouse_mtx);
				this->notify("whoosh.wav not found or not 16 bit PCM", 2);
			}
		}

		last_loop = std::chrono::steady_clock::now();

		// While a slave 3DS is connected it is the one that sends inputs to the 3DS. Two senders would overwrite each
		// other (each packet is the whole state), so this program stops sending, but everything else keeps running: the
		// controller is still read, so the virtual mouse works, and no setting changes. When the slave goes away, sending
		// resumes by itself.
		Status new_status;
		if(!cfg.enabled)
			new_status = Status::DISABLED;
		else if(this->slave_pause.load())
			new_status = Status::PAUSED;
		else if(cfg.ip.empty())
			new_status = Status::NO_HOST_SET;
		else
			new_status = Status::SENDING;

		if(new_status == Status::SENDING) {
			if(sender.is_open() && (opened_host != cfg.ip)) {
				// Address changed in the settings: start over with the new one
				sender.close();
				backoff_ms = RETRY_MIN_MS;
				next_retry = std::chrono::steady_clock::now();
			}
			if(!sender.is_open()) {
				if(std::chrono::steady_clock::now() >= next_retry) {
					// (Re)resolves the host every time, so a changed DHCP lease behind a hostname is picked up.
					if(sender.open(cfg.ip)) {
						opened_host = cfg.ip;
					}
					else {
						next_retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(backoff_ms);
						backoff_ms = std::min(backoff_ms * 2, RETRY_MAX_MS);
					}
				}
			}
			if(sender.is_open()) {
				if(sender.send_frame(frame, frame_size)) {
					was_sending = true;
					backoff_ms = RETRY_MIN_MS;
				}
				else {
					// Network went away, interface changed, etc. Drop the socket and rebuild it.
					sender.close();
					next_retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(backoff_ms);
					backoff_ms = std::min(backoff_ms * 2, RETRY_MAX_MS);
					new_status = Status::RETRYING;
				}
			}
			else
				new_status = Status::RETRYING;
		}
		else {
			if(was_sending && sender.is_open())
				sender.send_frame(neutral_frame, FRAME_SIZE); // Don't leave buttons held on the 3DS
			was_sending = false;
			sender.close();
			backoff_ms = RETRY_MIN_MS;
		}

		lock.lock();
		this->status = new_status;

		// Fixed-rate schedule (absolute deadlines, so the rate doesn't drift with the time spent sending),
		// cut short when an input changes.
		const int rate = std::min(std::max(cfg.send_rate_hz, MIN_SEND_RATE_HZ), MAX_SEND_RATE_HZ);
		auto period = std::chrono::microseconds(1000000 / rate);
		if(this->sliding.load()) // Enough frames for the game to see the movement
			period = std::min(period, std::chrono::microseconds(8000));
		next_tick += period;
		const auto now = std::chrono::steady_clock::now();
		if(next_tick < now)
			next_tick = now; // Fell behind (suspend, slow network call): don't send a burst to catch up
		const bool woken_by_input = this->cv.wait_until(lock, next_tick, [this]{ return (!this->running) || this->input_dirty; }) && this->running && this->input_dirty;
		if(woken_by_input) {
			const auto since = std::chrono::steady_clock::now() - last_loop;
			if(since < MIN_SEND_GAP) {
				lock.unlock();
				std::this_thread::sleep_for(MIN_SEND_GAP - since);
				lock.lock();
			}
			next_tick = std::chrono::steady_clock::now() + period;
		}
	}

	// Shutting down: release everything on the 3DS side
	if(was_sending && sender.is_open()) {
		uint8_t neutral_frame[MOTION_FRAME_SIZE];
		this->build_frame(neutral_frame, true, MotionSnapshot(), this->config);
		lock.unlock();
		sender.send_frame(neutral_frame, FRAME_SIZE);
		lock.lock();
	}
	this->status = Status::DISABLED;
	lock.unlock();
	{
		// Don't leave a mouse button held
		std::lock_guard<std::mutex> mouse_lock(this->mouse_mtx);
		if(this->mouse_backend && this->mouse_backend_open && (this->mouse_state.left_sent || this->mouse_state.right_sent))
			this->mouse_backend->set_buttons(false, false);
	}
	set_sdl_owned_joystick(false, 0, 0);
	if(close_motion)
		close_motion();
}

}
