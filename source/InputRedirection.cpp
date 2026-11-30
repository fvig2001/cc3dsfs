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
	"touch1", "touch2"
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
	file << "motion_enabled=" << config.motion_enabled << std::endl;
	file << "sdl_buttons=" << config.sdl_buttons << std::endl;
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
	if(key == "motion_enabled") return set_bool(config.motion_enabled);
	if(key == "sdl_buttons") return set_bool(config.sdl_buttons);
	if(key == "gyro_counts_per_dps") return parse_float(value, config.gyro_counts_per_dps, 0.1f, 1000.0f) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "accel_counts_per_g") return parse_float(value, config.accel_counts_per_g, 1.0f, 30000.0f) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "gyro_deadzone_dps") return parse_float(value, config.gyro_deadzone_dps, 0.0f, 50.0f) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "motion_gyro_map") return parse_axis_map(value, config.gyro_map) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key == "motion_accel_map") return parse_axis_map(value, config.accel_map) ? SettingResult::APPLIED : SettingResult::BAD_VALUE;
	if(key.compare(0, 5, "bind_") == 0) {
		std::string name = key.substr(5);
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
	if(motion.accel_valid) {
		for(int i = 0; i < 3; i++) {
			const float g = (config.accel_map.sign[i] * motion.accel[config.accel_map.src[i]]) / 9.80665f;
			accel[i] = to_counts(g * config.accel_counts_per_g);
		}
		flags |= MOTION_FLAG_ACCEL;
	}
	if(motion.gyro_valid) {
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

bool is_profile_setting_allowed(const std::string &key) {
	// The connection to the 3DS is not something that depends on the controller
	return (key != "enabled") && (key != "ip") && (key != "send_rate_hz") && (key != "touch_enabled");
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
	file << "# gyro_counts_per_dps=" << effective.gyro_counts_per_dps << std::endl;
	file << "# accel_counts_per_g=" << effective.accel_counts_per_g << std::endl;
	file << "# gyro_deadzone_dps=" << effective.gyro_deadzone_dps << std::endl;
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

void Manager::set_motion_source(std::function<MotionSnapshot()> poll_fn, std::function<void()> close_fn) {
	std::lock_guard<std::mutex> lock(this->mtx);
	this->motion_poll = poll_fn;
	this->motion_close = close_fn;
}

void Manager::set_profiles_path(const std::string &path) {
	std::lock_guard<std::mutex> lock(this->mtx);
	this->profiles_path = path;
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
	return this->touch_redirect_active;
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

int Manager::build_frame(uint8_t out[MOTION_FRAME_SIZE], bool neutral, const MotionSnapshot &motion, const Config &cfg) {
	// Caller holds mtx. cfg is the config with the profile of the controller in use applied.
	if(neutral) {
		encode_frame(out, RawState(), TouchState(), 0, cfg);
		return FRAME_SIZE;
	}
	RawState raw = resolve_joystick(this->joy, cfg);
	if(cfg.sdl_buttons && motion.pad_valid)
		merge_sdl_pad(raw, motion, cfg);
	encode_frame(out, raw, this->touch, this->ui_interface_bits, cfg);
	memcpy(this->last_frame, out, FRAME_SIZE);
	// Old Luma3DS builds only understand the 20 bytes frame, so the motion part is only added when there is motion
	this->last_motion_valid = cfg.motion_enabled && encode_motion(out + FRAME_SIZE, motion, cfg);
	if(this->last_motion_valid) {
		memcpy(this->last_motion, out + FRAME_SIZE, MOTION_EXT_SIZE);
		return MOTION_FRAME_SIZE;
	}
	return FRAME_SIZE;
}

void Manager::thread_main() {
	UdpSender sender;
	std::string opened_host;
	bool was_sending = false;
	int backoff_ms = RETRY_MIN_MS;
	auto next_retry = std::chrono::steady_clock::now();
	auto next_tick = std::chrono::steady_clock::now();
	auto last_loop = next_tick - MIN_SEND_GAP;

	std::unique_lock<std::mutex> lock(this->mtx);
	const std::function<MotionSnapshot()> poll_motion = this->motion_poll;
	const std::function<void()> close_motion = this->motion_close;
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
		if(poll_motion && cfg.enabled && (cfg.motion_enabled || cfg.sdl_buttons) && !cfg.ip.empty())
			motion = poll_motion();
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

		lock.lock();
		if(!new_profile_status.empty())
			this->profile_status = new_profile_status;
		uint8_t frame[MOTION_FRAME_SIZE];
		uint8_t neutral_frame[MOTION_FRAME_SIZE];
		const int frame_size = this->build_frame(frame, false, motion, effective);
		this->build_frame(neutral_frame, true, MotionSnapshot(), effective);
		this->input_dirty = false;
		lock.unlock();

		last_loop = std::chrono::steady_clock::now();

		Status new_status;
		if(!cfg.enabled)
			new_status = Status::DISABLED;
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
		const auto period = std::chrono::microseconds(1000000 / rate);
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
	set_sdl_owned_joystick(false, 0, 0);
	if(close_motion)
		close_motion();
}

}
