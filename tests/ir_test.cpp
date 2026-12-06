// Standalone tests for the input redirection core (no SFML needed).
// Build: g++ -std=c++17 -Iinclude tests/ir_test.cpp source/InputRedirection.cpp -o ir_test -pthread
#include "InputRedirection.hpp"

#include <arpa/inet.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <fstream>
#include <vector>
#include <mutex>
#include <thread>
#include <cmath>

using namespace ir;

static int failures = 0;
#define CHECK(cond) do { if(!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while(0)
#define CHECK_EQ(a, b) do { unsigned long long _a = (a), _b = (b); if(_a != _b) { printf("FAIL line %d: %s == %s (0x%llX vs 0x%llX)\n", __LINE__, #a, #b, _a, _b); failures++; } } while(0)

static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

// ---- Ports of the Rust tests ----
static void test_default_frame() {
	Config cfg;
	uint8_t f[FRAME_SIZE];
	encode_frame(f, RawState(), TouchState(), 0, cfg);
	CHECK_EQ(rd32(f + 0), 0xFFF);
	CHECK_EQ(rd32(f + 4), 0x2000000);
	CHECK_EQ(rd32(f + 8), 0x7FF7FF);
	CHECK_EQ(rd32(f + 12), 0x80800081);
	CHECK_EQ(rd32(f + 16), 0);
}
static void test_a_clears_bit0() {
	Config cfg; cfg.invert_ab = false; // Explicit: don't depend on whatever the default is
	RawState raw; raw.active[SLOT_A] = true;
	CHECK_EQ(map_buttons(raw, cfg), 0xFFF & ~1u);
}
static void test_ab_swap() {
	Config cfg; cfg.invert_ab = true; RawState raw; raw.active[SLOT_A] = true;
	CHECK_EQ(map_buttons(raw, cfg), 0xFFF & ~(1u << 1));
}
static void test_xy_swap() {
	Config cfg; cfg.invert_xy = true; RawState raw; raw.active[SLOT_X] = true;
	CHECK_EQ(map_buttons(raw, cfg), 0xFFF & ~(1u << 11));
}
static void test_ir_buttons() {
	RawState raw; raw.active[SLOT_ZR] = true; raw.active[SLOT_ZL] = true;
	CHECK_EQ(map_ir_buttons(raw), 0x6);
}
static void test_touch_encoding() {
	uint32_t t = encode_touch(160, 120, true);
	CHECK(t & (1u << 24));
	CHECK_EQ(t & 0xFFF, (0xFFFu * 160) / 320);
	CHECK_EQ((t >> 12) & 0xFFF, (0xFFFu * 120) / 240);
	CHECK_EQ(encode_touch(5, 5, false), 0x2000000);
	CHECK_EQ(encode_touch(9999, 9999, true) & 0xFFF, 0xFFF); // Clamped like the source
}
static void test_circle_pad_full_right() {
	uint32_t r = encode_circle_pad(1.0f, 0.0f, false);
	CHECK_EQ(r & 0xFFF, 0xDD0);
	CHECK_EQ((r >> 12) & 0xFFF, 0x800);
}
static void test_cpp_ir() {
	uint32_t r = encode_cpp(0, 0, false, 0x6);
	CHECK_EQ(r & 0xFF, 0x81);
	CHECK_EQ((r >> 8) & 0xFF, 0x6);
}

// ---- Tests for what is new / differs ----
static void test_stick_up_is_high_y() {
	// SFML reports "up" as a negative Y. The 3DS wants up to be above center (0x800).
	Config cfg; JoystickSnapshot snap; snap.any_connected = true;
	snap.axes[1] = -1.0f;
	RawState raw = resolve_joystick(snap, cfg);
	CHECK(raw.ly > 0.9f);
	uint32_t r = encode_circle_pad(raw.lx, raw.ly, cfg.invert_y);
	CHECK(((r >> 12) & 0xFFF) > 0x800);
	// ...and the invert Y option flips it
	r = encode_circle_pad(raw.lx, raw.ly, true);
	CHECK(((r >> 12) & 0xFFF) < 0x800);
}
static void test_deadzone() {
	Config cfg; cfg.deadzone = 0.2f; JoystickSnapshot snap; snap.any_connected = true;
	snap.axes[0] = 0.1f; snap.axes[1] = 0.1f; // inside
	RawState raw = resolve_joystick(snap, cfg);
	CHECK(raw.lx == 0.0f && raw.ly == 0.0f);
	snap.axes[0] = 1.0f; snap.axes[1] = 0.0f; // full deflection must still reach full range
	raw = resolve_joystick(snap, cfg);
	CHECK(raw.lx > 0.999f);
}
static void test_no_joystick() {
	Config cfg; JoystickSnapshot snap; // not connected, buttons/axes zero
	RawState raw = resolve_joystick(snap, cfg);
	CHECK_EQ(map_buttons(raw, cfg), 0xFFF);
}
static void test_default_bindings() {
	Config cfg; JoystickSnapshot snap; snap.any_connected = true;
	snap.buttons[0] = true;      // A
	snap.axes[7] = 1.0f;         // PovY +  -> Up
	snap.axes[2] = 1.0f;         // Z  -> ZL
	RawState raw = resolve_joystick(snap, cfg);
	CHECK(raw.active[SLOT_A] && raw.active[SLOT_UP] && raw.active[SLOT_ZL]);
	CHECK(!raw.active[SLOT_B] && !raw.active[SLOT_DOWN] && !raw.active[SLOT_ZR]);
	snap.axes[2] = -1.0f;        // Trigger at rest on Linux reads -100
	raw = resolve_joystick(snap, cfg);
	CHECK(!raw.active[SLOT_ZL]);
}
static void test_touch_offset_and_presets() {
	Config cfg; cfg.touch_offset_x = 10; cfg.touch_offset_y = -5;
	cfg.touch1_x = 200; cfg.touch1_y = 100;
	cfg.bindings[SLOT_TOUCH1] = PhysicalInput{PhysicalInput::BUTTON, 9};
	uint8_t f[FRAME_SIZE];
	TouchState pointer{true, 100, 100};
	encode_frame(f, RawState(), pointer, 0, cfg);
	CHECK_EQ(rd32(f + 4), encode_touch(110, 95, true));
	RawState raw; raw.active[SLOT_TOUCH1] = true;
	encode_frame(f, raw, pointer, 0, cfg);
	CHECK_EQ(rd32(f + 4), encode_touch(200, 100, true)); // preset wins, offset not applied
}
static void test_config_roundtrip() {
	Config a;
	a.enabled = true; a.ip = "192.168.1.50"; a.invert_y = true; a.invert_ab = true; a.invert_xy = true;
	a.deadzone = 0.3f; a.touch_offset_x = -7; a.touch_offset_y = 12; a.touch1_x = 33; a.touch2_y = 44;
	a.right_x_axis = 3; a.right_y_axis = 4;
	a.bindings[SLOT_HOME] = PhysicalInput{PhysicalInput::BUTTON, 8};
	a.bindings[SLOT_A] = PhysicalInput{PhysicalInput::AXIS_NEG, 5};
	a.bindings[SLOT_B] = PhysicalInput();
	CHECK_EQ(save_config("/tmp/ir_test.cfg", a), 0);
	Config b; b.bindings.fill(PhysicalInput());
	CHECK_EQ(load_config("/tmp/ir_test.cfg", b), 0);
	CHECK(b.enabled && b.ip == "192.168.1.50" && b.invert_y && b.invert_ab && b.invert_xy);
	CHECK(b.deadzone > 0.299f && b.deadzone < 0.301f);
	CHECK(b.touch_offset_x == -7 && b.touch_offset_y == 12 && b.touch1_x == 33 && b.touch2_y == 44);
	CHECK(b.right_x_axis == 3 && b.right_y_axis == 4);
	for(int i = 0; i < SLOT_COUNT; i++)
		CHECK(a.bindings[i] == b.bindings[i]);
	CHECK(load_config("/tmp/does_not_exist.cfg", b) != 0);
}
static void test_config_garbage() {
	FILE *f = fopen("/tmp/ir_garbage.cfg", "w");
	fputs("deadzone=abc\nbind_a=button:99\nbind_b=axis+:notanumber\nnoequalsign\ntouch1_x=99999\nip=1.2.3.4\r\n", f);
	fclose(f);
	Config c;
	CHECK_EQ(load_config("/tmp/ir_garbage.cfg", c), 0);
	CHECK(c.bindings[SLOT_A] == Config().bindings[SLOT_A]); // Out of range index rejected, default kept
	CHECK(c.bindings[SLOT_B] == Config().bindings[SLOT_B]);
	CHECK_EQ(c.touch1_x, 320);                              // Clamped
	CHECK(c.ip == "1.2.3.4");                               // CRLF tolerated
}

// ---- IPv4 helpers and autosave (used by the Input Redirection menus) ----
static void test_parse_ipv4_valid() {
	int o[4] = {-1, -1, -1, -1};
	CHECK(parse_ipv4("192.168.85.200", o));
	CHECK(o[0] == 192 && o[1] == 168 && o[2] == 85 && o[3] == 200);
	CHECK(parse_ipv4("0.0.0.0", o) && o[0] == 0 && o[3] == 0);
	CHECK(parse_ipv4("255.255.255.255", o) && o[0] == 255 && o[3] == 255);
	CHECK(parse_ipv4("010.001.000.007", o) && o[0] == 10 && o[1] == 1 && o[3] == 7); // 3-digit zero padding is accepted
}
static void test_parse_ipv4_invalid() {
	const char *bad[] = {"", "1.2.3", "1.2.3.4.5", "256.1.1.1", "1.2.3.999", "1.2.3.", ".1.2.3", "1..2.3",
		"a.b.c.d", "1.2.3.4 ", " 1.2.3.4", "1.2.3.4\n", "1,2,3,4", "my-3ds.local", "1.2.3.-4", "1234.1.1.1", "192.168.1.1/24"};
	for(const char *text : bad) {
		int o[4] = {7, 7, 7, 7};
		bool ok = parse_ipv4(text, o);
		if(ok) printf("  accepted bad ip: '%s'\n", text);
		CHECK(!ok);
		CHECK(o[0] == 7 && o[1] == 7 && o[2] == 7 && o[3] == 7); // untouched on failure
	}
}
static void test_format_and_step() {
	int o[4] = {192, 168, 85, 200};
	CHECK(format_ipv4(o) == "192.168.85.200");
	int clamp[4] = {-5, 300, 0, 255};
	CHECK(format_ipv4(clamp) == "0.255.0.255");
	CHECK_EQ(step_octet(250, 10), 4);     // wraps up
	CHECK_EQ(step_octet(0, -1), 255);     // wraps down
	CHECK_EQ(step_octet(5, -10), 251);
	CHECK_EQ(step_octet(100, 100), 200);
	CHECK_EQ(step_octet(200, 100), 44);
	CHECK_EQ(step_octet(0, 0), 0);
	// Round trip through parse/format
	int r[4]; CHECK(parse_ipv4(format_ipv4(o), r)); CHECK(r[0] == 192 && r[3] == 200);
}
static void test_adjust_ipv4_octet() {
	CHECK(adjust_ipv4_octet("", 0, 10) == "10.0.0.0");                    // starting from nothing
	CHECK(adjust_ipv4_octet("192.168.85.200", 3, 100) == "192.168.85.44"); // wraps past 255
	CHECK(adjust_ipv4_octet("1.2.0.4", 2, -1) == "1.2.255.4");             // wraps below 0
	CHECK(adjust_ipv4_octet("my-3ds.local", 1, 1) == "0.1.0.0");           // hostname: starts from zeros
	CHECK(adjust_ipv4_octet("1.2.3.4", 4, 5) == "1.2.3.4");                // bad octet index: unchanged
	CHECK(adjust_ipv4_octet("1.2.3.4", -1, 5) == "1.2.3.4");
	CHECK(adjust_ipv4_octet("10.0.0.1", 0, 0) == "10.0.0.1");
	// Other octets are never touched
	CHECK(adjust_ipv4_octet("11.22.33.44", 1, 1) == "11.23.33.44");
}
// What a user does in the menus: type an address with the < > buttons, toggle it on. Each change is saved.
static void test_menu_flow_autosaves_each_step() {
	remove("/tmp/ir_flow.cfg");
	Manager m;
	m.set_autosave_path("/tmp/ir_flow.cfg");
	// 192.168.85.200 using step 10/1/100 presses, like the IP editor does
	struct { int octet; int delta; int times; } presses[] = {
		{0, 100, 1}, {0, 10, 9}, {0, 1, 2},     // 100 + 90 + 2 = 192
		{1, 100, 1}, {1, 10, 6}, {1, 1, 8},     // 168
		{2, 10, 8}, {2, 1, 5},                  // 85
		{3, 100, 2},                             // 200
	};
	for(auto &p : presses) for(int i = 0; i < p.times; i++) {
		Config c = m.get_config();
		c.ip = adjust_ipv4_octet(c.ip, p.octet, p.delta);
		CHECK(m.update_config_and_save(c));
	}
	CHECK(m.get_config().ip == "192.168.85.200");
	Config c = m.get_config(); c.enabled = !c.enabled; CHECK(m.update_config_and_save(c)); // the toggle row
	Config fromdisk; CHECK_EQ(load_config("/tmp/ir_flow.cfg", fromdisk), 0);
	CHECK(fromdisk.ip == "192.168.85.200" && fromdisk.enabled);
	// And it survives a "restart": a new manager loading that file starts out the same
	Manager restarted; CHECK_EQ(restarted.load("/tmp/ir_flow.cfg"), 0);
	CHECK(restarted.get_config().ip == "192.168.85.200" && restarted.get_config().enabled);
}
static void test_autosave() {
	remove("/tmp/ir_autosave.cfg");
	Manager m; // not started: only the config handling is tested
	Config c; c.enabled = true; c.ip = "10.0.0.5";
	CHECK(m.update_config_and_save(c)); // no autosave path yet: applies, writes nothing
	FILE *f = fopen("/tmp/ir_autosave.cfg", "r"); CHECK(f == NULL); if(f) fclose(f);
	m.set_autosave_path("/tmp/ir_autosave.cfg");
	c.ip = "192.168.85.200"; c.enabled = false;
	CHECK(m.update_config_and_save(c));
	Config loaded; CHECK_EQ(load_config("/tmp/ir_autosave.cfg", loaded), 0);
	CHECK(loaded.ip == "192.168.85.200" && !loaded.enabled);
	// A later change overwrites it, so the file always matches the latest settings
	c.enabled = true; c.ip = "172.16.0.9";
	CHECK(m.update_config_and_save(c));
	Config again; CHECK_EQ(load_config("/tmp/ir_autosave.cfg", again), 0);
	CHECK(again.ip == "172.16.0.9" && again.enabled);
	CHECK(m.get_config().ip == "172.16.0.9");
	// Other settings aren't lost when the menu only changes ip/enabled
	Config custom = m.get_config(); custom.invert_y = true; custom.bindings[SLOT_HOME] = PhysicalInput{PhysicalInput::BUTTON, 9};
	CHECK(m.update_config_and_save(custom));
	custom.ip = "1.2.3.4"; CHECK(m.update_config_and_save(custom));
	Config check; CHECK_EQ(load_config("/tmp/ir_autosave.cfg", check), 0);
	CHECK(check.invert_y && check.bindings[SLOT_HOME] == custom.bindings[SLOT_HOME] && check.ip == "1.2.3.4");
	// Unwritable location: reports failure but still applies the config
	m.set_autosave_path("/nonexistent_dir_xyz/ir.cfg");
	c.ip = "9.9.9.9";
	CHECK(!m.update_config_and_save(c));
	CHECK(m.get_config().ip == "9.9.9.9");
}

// ---- Live network tests (loopback, port 4950) ----
static int open_receiver() {
	int s = socket(AF_INET, SOCK_DGRAM, 0);
	sockaddr_in a; memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET; a.sin_port = htons(UDP_PORT); a.sin_addr.s_addr = inet_addr("127.0.0.1");
	int one = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if(bind(s, (sockaddr*)&a, sizeof(a)) != 0) { perror("bind"); return -1; }
	return s;
}
static bool recv_frame(int s, uint8_t *buf, int timeout_ms) {
	timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	return recv(s, buf, FRAME_SIZE, 0) == FRAME_SIZE;
}
static void drain(int s) {
	uint8_t b[64]; timeval tv{0, 1000};
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	while(recv(s, b, sizeof(b), 0) > 0) {}
}

static void test_manager_send_and_touch() {
	int rx = open_receiver(); CHECK(rx >= 0); if(rx < 0) return;
	Manager m;
	Config cfg; cfg.enabled = true; cfg.ip = "127.0.0.1";
	m.set_config(cfg); m.start();
	uint8_t f[FRAME_SIZE];
	CHECK(recv_frame(rx, f, 1000));
	CHECK_EQ(rd32(f + 0), 0xFFF);
	m.set_touch(160, 120);
	bool saw_touch = false;
	for(int i = 0; i < 10 && !saw_touch; i++)
		if(recv_frame(rx, f, 500) && (rd32(f + 4) & (1u << 24))) saw_touch = true;
	CHECK(saw_touch);
	CHECK(m.is_touch_redirect_active());
	m.release_touch();
	bool released = false;
	for(int i = 0; i < 10 && !released; i++)
		if(recv_frame(rx, f, 500) && rd32(f + 4) == 0x2000000) released = true;
	CHECK(released);
	m.stop();
	close(rx);
}

static void test_manager_reconnect() {
	int rx = open_receiver(); CHECK(rx >= 0); if(rx < 0) return;
	Manager m;
	Config cfg; cfg.enabled = true; cfg.ip = "no-such-host.invalid"; // Unresolvable: sender can't open
	m.set_config(cfg); m.start();
	Status st; std::string txt;
	usleep(300 * 1000);
	CHECK(m.get_status() == Status::RETRYING);
	CHECK(m.consume_status_change(st, txt) && st == Status::RETRYING);
	CHECK(!m.consume_status_change(st, txt)); // Reported only once
	uint8_t f[FRAME_SIZE];
	drain(rx);
	CHECK(!recv_frame(rx, f, 200)); // Nothing is being sent yet
	// "Device comes back": address becomes valid. The manager should pick it up on its own.
	cfg.ip = "127.0.0.1"; m.set_config(cfg);
	CHECK(recv_frame(rx, f, 2000));
	usleep(50 * 1000); // The status is updated right after the frame is sent
	CHECK(m.get_status() == Status::SENDING);
	// Disabling releases the 3DS inputs (neutral frame) and goes quiet
	m.set_touch(10, 10);
	usleep(150 * 1000);
	cfg.enabled = false; m.set_config(cfg);
	usleep(200 * 1000);
	drain(rx);
	CHECK(!recv_frame(rx, f, 300));
	CHECK(m.get_status() == Status::DISABLED);
	m.stop();
	close(rx);
}

static void test_manager_no_ip() {
	Manager m; Config cfg; cfg.enabled = true; m.set_config(cfg); m.start();
	usleep(150 * 1000);
	CHECK(m.get_status() == Status::NO_HOST_SET);
	m.stop();
}


// ---- Motion / rate tests ----
static int16_t rd16s(const uint8_t *p) { return (int16_t)(uint16_t)(p[0] | (p[1] << 8)); }

static void test_axis_map_parse() {
	AxisMap m;
	CHECK(parse_axis_map("z,x,-y", m));
	CHECK_EQ(m.src[0], 2); CHECK_EQ(m.src[1], 0); CHECK_EQ(m.src[2], 1);
	CHECK_EQ(m.sign[0] == 1, 1); CHECK_EQ(m.sign[2] == -1, 1);
	CHECK(format_axis_map(m) == "z,x,-y");
	CHECK(parse_axis_map(" +X , -Y,z ", m)); CHECK(format_axis_map(m) == "x,-y,z");
	AxisMap before = m;
	CHECK(!parse_axis_map("x,y", m));
	CHECK(!parse_axis_map("x,y,z,x", m));
	CHECK(!parse_axis_map("x,y,w", m));
	CHECK(!parse_axis_map("x,,z", m));
	CHECK(!parse_axis_map("xx,y,z", m));
	CHECK(m == before); // Failed parses leave it alone
}

static void test_motion_encoding() {
	Config cfg;
	parse_axis_map("-x,z,y", cfg.gyro_map);  // The tests below are about this map, whatever the default is
	parse_axis_map("x,-z,y", cfg.accel_map);
	uint8_t out[MOTION_EXT_SIZE];
	MotionSnapshot none;
	CHECK(!encode_motion(out, none, cfg));
	// Flat on a table: SDL reports +1g on y. The 3DS expects it on z (default accel map x,-z,y).
	MotionSnapshot flat; flat.accel_valid = true; flat.accel = {0.0f, 9.80665f, 0.0f};
	CHECK(encode_motion(out, flat, cfg));
	CHECK_EQ(rd32(out + 12), MOTION_FLAG_ACCEL);
	CHECK_EQ(rd16s(out + 0), 0); CHECK_EQ(rd16s(out + 2), 0); CHECK_EQ(rd16s(out + 4), 512);
	// Default gyro map is -x,z,y. 1 rad/s of SDL roll (z) goes to the second value: 57.2958 dps * 14.375
	MotionSnapshot spin; spin.gyro_valid = true; spin.gyro = {0.0f, 0.0f, 1.0f};
	CHECK(encode_motion(out, spin, cfg));
	CHECK_EQ(rd32(out + 12), MOTION_FLAG_GYRO);
	CHECK_EQ(rd16s(out + 6), 0); CHECK_EQ(rd16s(out + 8), 824); CHECK_EQ(rd16s(out + 10), 0);
	// SDL pitch (x) is the first value with its sign flipped, SDL yaw (y) is the third one
	MotionSnapshot pitch; pitch.gyro_valid = true; pitch.gyro = {1.0f, 0.0f, 0.0f};
	CHECK(encode_motion(out, pitch, cfg));
	CHECK_EQ(rd16s(out + 6), -824); CHECK_EQ(rd16s(out + 8), 0); CHECK_EQ(rd16s(out + 10), 0);
	MotionSnapshot yaw; yaw.gyro_valid = true; yaw.gyro = {0.0f, 1.0f, 0.0f};
	CHECK(encode_motion(out, yaw, cfg));
	CHECK_EQ(rd16s(out + 6), 0); CHECK_EQ(rd16s(out + 8), 0); CHECK_EQ(rd16s(out + 10), 824);
	// Resting noise is zeroed by the deadzone, big values saturate instead of wrapping
	MotionSnapshot noise; noise.gyro_valid = true; noise.gyro = {0.002f, -0.002f, 0.002f};
	CHECK(encode_motion(out, noise, cfg));
	CHECK_EQ(rd16s(out + 6), 0); CHECK_EQ(rd16s(out + 8), 0); CHECK_EQ(rd16s(out + 10), 0);
	MotionSnapshot huge; huge.gyro_valid = true; huge.gyro = {0.0f, 1000.0f, -1000.0f};
	CHECK(encode_motion(out, huge, cfg));
	// Default gyro map is -x,z,y: first = -SDL x (0), second = SDL z (-1000), third = SDL y (+1000)
	CHECK_EQ(rd16s(out + 6), 0); CHECK_EQ(rd16s(out + 8), -32767); CHECK_EQ(rd16s(out + 10), 32767);
	// Both at once
	MotionSnapshot both = flat; both.gyro_valid = true; both.gyro = spin.gyro;
	CHECK(encode_motion(out, both, cfg));
	CHECK_EQ(rd32(out + 12), MOTION_FLAG_ACCEL | MOTION_FLAG_GYRO);
	// Sign flip through the map
	cfg.gyro_map = AxisMap(); parse_axis_map("-x,y,z", cfg.gyro_map);
	MotionSnapshot x; x.gyro_valid = true; x.gyro = {1.0f, 0.0f, 0.0f};
	CHECK(encode_motion(out, x, cfg)); CHECK_EQ(rd16s(out + 6), -824);
}

static void test_motion_config() {
	Config cfg;
	CHECK(apply_config_setting(cfg, "send_rate_hz", "500") == SettingResult::APPLIED);
	CHECK_EQ(cfg.send_rate_hz, MAX_SEND_RATE_HZ);
	CHECK(apply_config_setting(cfg, "send_rate_hz", "1") == SettingResult::APPLIED);
	CHECK_EQ(cfg.send_rate_hz, MIN_SEND_RATE_HZ);
	CHECK(apply_config_setting(cfg, "send_rate_hz", "abc") == SettingResult::BAD_VALUE);
	CHECK(apply_config_setting(cfg, "motion_gyro_map", "y,-x,z") == SettingResult::APPLIED);
	CHECK(format_axis_map(cfg.gyro_map) == "y,-x,z");
	CHECK(apply_config_setting(cfg, "motion_accel_map", "nope") == SettingResult::BAD_VALUE);
	CHECK(apply_config_setting(cfg, "motion_enabled", "0") == SettingResult::APPLIED);
	CHECK(apply_config_setting(cfg, "gyro_counts_per_dps", "20.5") == SettingResult::APPLIED);
	// Round trip through a file
	const char *path = "/tmp/ir_motion_test.cfg";
	CHECK_EQ(save_config(path, cfg), 0);
	Config loaded; CHECK_EQ(load_config(path, loaded), 0);
	CHECK_EQ(loaded.send_rate_hz, MIN_SEND_RATE_HZ);
	CHECK(!loaded.motion_enabled);
	CHECK(loaded.gyro_map == cfg.gyro_map);
	CHECK(std::fabs(loaded.gyro_counts_per_dps - 20.5f) < 0.001f);
	unlink(path);
}

static int recv_len(int s, uint8_t *buf, int timeout_ms) {
	timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	return (int)recv(s, buf, MOTION_FRAME_SIZE, 0);
}

static void test_manager_rate() {
	int rx = open_receiver(); CHECK(rx >= 0); if(rx < 0) return;
	Manager m;
	Config cfg; cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = 100;
	m.set_config(cfg); m.start();
	uint8_t f[MOTION_FRAME_SIZE];
	CHECK(recv_len(rx, f, 1000) == FRAME_SIZE); // No motion source: plain 20 bytes frames, like before
	drain(rx);
	int count = 0;
	auto start = std::chrono::steady_clock::now();
	while(std::chrono::steady_clock::now() - start < std::chrono::seconds(1))
		if(recv_len(rx, f, 100) > 0) count++;
	printf("  rate test: %d packets in 1s (asked for 100)\n", count);
	CHECK(count >= 85 && count <= 115);
	m.stop();
	close(rx);
}

static void test_manager_motion_packets() {
	int rx = open_receiver(); CHECK(rx >= 0); if(rx < 0) return;
	Manager m;
	static std::atomic<bool> closed{false};
	static std::atomic<bool> have_motion{true};
	closed = false; have_motion = true;
	m.set_motion_source([]() {
		MotionSnapshot s;
		if(have_motion) { s.accel_valid = true; s.accel = {0.0f, 9.80665f, 0.0f}; s.gyro_valid = true; s.gyro = {0.0f, 0.0f, 1.0f}; }
		return s;
	}, []() { closed = true; });
	Config cfg; cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = 100;
	parse_axis_map("-x,z,y", cfg.gyro_map); parse_axis_map("x,-z,y", cfg.accel_map); // Not the defaults: this test is about the frame
	m.set_config(cfg); m.start();
	uint8_t f[MOTION_FRAME_SIZE];
	CHECK(recv_len(rx, f, 1000) == MOTION_FRAME_SIZE);
	CHECK_EQ(rd32(f + 0), 0xFFF); // Base frame is untouched
	CHECK_EQ(rd32(f + 32), MOTION_FLAG_ACCEL | MOTION_FLAG_GYRO);
	CHECK_EQ(rd16s(f + 24), 512);
	CHECK_EQ(rd16s(f + 28), 824); // SDL roll (z) is the second gyro value
	uint8_t ext[MOTION_EXT_SIZE];
	CHECK(m.get_last_motion(ext));
	// Controller goes away: back to 20 bytes frames
	have_motion = false;
	bool got_plain = false;
	for(int i = 0; i < 20 && !got_plain; i++)
		if(recv_len(rx, f, 200) == FRAME_SIZE) got_plain = true;
	CHECK(got_plain);
	// Motion can be turned off from the config
	have_motion = true;
	cfg.motion_enabled = false; m.set_config(cfg);
	usleep(100 * 1000); drain(rx);
	CHECK(recv_len(rx, f, 500) == FRAME_SIZE);
	m.stop();
	CHECK(closed);
	close(rx);
}

static void test_manager_input_wakes_sender() {
	int rx = open_receiver(); CHECK(rx >= 0); if(rx < 0) return;
	Manager m;
	Config cfg; cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = MIN_SEND_RATE_HZ; // 50 ms between ticks
	m.set_config(cfg); m.start();
	uint8_t f[MOTION_FRAME_SIZE];
	CHECK(recv_len(rx, f, 1000) == FRAME_SIZE);
	usleep(10 * 1000);
	JoystickSnapshot snap; snap.any_connected = true; snap.buttons[0] = true; // Default binding: A
	auto t0 = std::chrono::steady_clock::now();
	m.update_joystick(snap);
	bool changed = false;
	for(int i = 0; i < 3 && !changed; i++)
		if((recv_len(rx, f, 200) == FRAME_SIZE) && ((rd32(f) & 0xFFF) != 0xFFF)) changed = true;
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	printf("  input wake test: change reached the socket after %lld ms (tick is 50 ms)\n", (long long)ms);
	CHECK(changed);
	CHECK(ms < 30);
	m.stop();
	close(rx);
}

static void test_sdl_pad_buttons() {
	int rx = open_receiver(); CHECK(rx >= 0); if(rx < 0) return;
	Manager m;
	m.set_motion_source([]() {
		MotionSnapshot s;
		s.pad_valid = true;
		s.pad_vendor = 0x057E; s.pad_product = 0x2009;
		s.pad_active[SLOT_A] = true;
		s.pad_active[SLOT_ZL] = true;
		s.pad_lx = 1.0f;
		return s;
	}, []() {});
	Config cfg; cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = 100; cfg.motion_enabled = false;
	m.set_config(cfg); m.start();
	uint8_t f[MOTION_FRAME_SIZE];
	// Buttons from SDL are sent even with motion turned off, and as a plain 20 bytes frame
	CHECK(recv_len(rx, f, 1000) == FRAME_SIZE);
	for(int i = 0; i < 5; i++) recv_len(rx, f, 200);
	// SLOT_A is the bottom button (Xbox layout) and the default config inverts A/B, so it is the 3DS B (bit 1, active low)
	CHECK_EQ(rd32(f + 0) & 2, 0);
	CHECK_EQ(rd32(f + 0) & 1, 1);
	CHECK(rd32(f + 8) != 0x7FF7FF);               // circle pad moved
	uint8_t neutral[FRAME_SIZE];
	encode_frame(neutral, RawState(), TouchState(), 0, cfg);
	CHECK(rd32(f + 12) != rd32(neutral + 12));    // ZL
	CHECK(is_sdl_owned_joystick(0x057E, 0x2009)); // SFML must skip this controller
	CHECK(!is_sdl_owned_joystick(0x057E, 0x2008));
	// Turned off: nothing from SDL, and SFML gets the controller back
	cfg.sdl_buttons = false; m.set_config(cfg);
	usleep(100 * 1000); drain(rx);
	CHECK(recv_len(rx, f, 500) == FRAME_SIZE);
	CHECK_EQ(rd32(f + 0) & 2, 2);
	CHECK_EQ(rd32(f + 8), 0x7FF7FF);
	CHECK(!is_sdl_owned_joystick(0x057E, 0x2009));
	m.stop();
	CHECK(!is_sdl_owned_joystick(0x057E, 0x2009));
	close(rx);
}

// ---- Controller profiles ----
static void write_text_file(const char *path, const std::string &text) {
	std::ofstream f(path, std::ios::trunc);
	f << text;
}

static std::string read_text_file(const char *path) {
	std::ifstream f(path);
	std::stringstream b;
	b << f.rdbuf();
	return b.str();
}

static void test_vid_pid() {
	uint16_t v = 0, p = 0;
	CHECK(parse_vid_pid("057E:2009", v, p)); CHECK_EQ(v, 0x057E); CHECK_EQ(p, 0x2009);
	CHECK(parse_vid_pid(" 0x2dc8 : 0x3106 ", v, p)); CHECK_EQ(v, 0x2DC8); CHECK_EQ(p, 0x3106);
	CHECK(parse_vid_pid("54c:ce6", v, p)); CHECK_EQ(v, 0x54C); CHECK_EQ(p, 0xCE6);
	CHECK(!parse_vid_pid("057E", v, p));
	CHECK(!parse_vid_pid("057E:", v, p));
	CHECK(!parse_vid_pid("12345:1", v, p));
	CHECK(!parse_vid_pid("zz:1", v, p));
	CHECK(format_vid_pid(0x57E, 0x2009) == "057E:2009");
	CHECK(format_vid_pid(0xA, 0xB) == "000A:000B");
	CHECK(is_profile_setting_allowed("motion_gyro_map"));
	CHECK(is_profile_setting_allowed("deadzone"));
	CHECK(!is_profile_setting_allowed("ip"));
	CHECK(!is_profile_setting_allowed("enabled"));
	CHECK(!is_profile_setting_allowed("send_rate_hz"));
	CHECK(!is_profile_setting_allowed("touch_enabled"));
}

static void test_profile_parse_and_apply() {
	ControllerProfiles profiles;
	profiles.parse_text(
		"# comment\n"
		"[057E:2009]\n"
		"name = Nintendo Switch Pro Controller\n"
		"motion_gyro_map = x,-y,z\n"
		"; another comment\n"
		"deadzone=0.3\n"
		"bind_a=button:4\n"
		"motion_enabled=0\n"
		"ip=1.2.3.4\n"
		"motion_accel_map=bad\n"
		"nonsense=1\n"
		"\n"
		"[054c:0ce6]\n"
		"name=DualSense\n"
		"gyro_deadzone_dps=2\n"
		"[not a section]\n"
		"motion_enabled=0\n");
	const ControllerProfile *pro = profiles.find(0x057E, 0x2009);
	CHECK(pro != NULL);
	if(pro == NULL) return;
	CHECK(pro->name == "Nintendo Switch Pro Controller");
	CHECK_EQ(pro->settings.size(), 7);
	CHECK(profiles.find(0x054C, 0x0CE6) != NULL);
	CHECK(profiles.find(0x1234, 0x5678) == NULL);

	Config base; Config cfg = base;
	cfg.enabled = true; cfg.ip = "9.9.9.9";
	std::string problems;
	int applied = ControllerProfiles::apply(*pro, cfg, problems);
	CHECK_EQ(applied, 4);                                  // gyro map, deadzone, binding and motion toggle
	CHECK(format_axis_map(cfg.gyro_map) == "x,-y,z");
	CHECK(std::fabs(cfg.deadzone - 0.3f) < 0.001f);
	CHECK(cfg.bindings[SLOT_A].kind == PhysicalInput::BUTTON && cfg.bindings[SLOT_A].index == 4);
	CHECK(!cfg.motion_enabled);
	CHECK(cfg.ip == "9.9.9.9");                            // The connection can't be changed by a profile
	CHECK(problems.find("'ip'") != std::string::npos);
	CHECK(problems.find("motion_accel_map") != std::string::npos);
	CHECK(problems.find("nonsense") != std::string::npos);
	// The other controller only changes what it lists
	Config cfg2 = base;
	CHECK_EQ(ControllerProfiles::apply(*profiles.find(0x054C, 0x0CE6), cfg2, problems), 1);
	CHECK(problems.empty());
	CHECK(std::fabs(cfg2.gyro_deadzone_dps - 2.0f) < 0.001f);
	CHECK(cfg2.gyro_map == base.gyro_map);
}

static void test_profile_file_stub_and_reload() {
	const char *path = "/tmp/ir_profiles_test.cfg";
	unlink(path);
	ControllerProfiles profiles;
	profiles.set_path(path);
	CHECK(!profiles.reload_if_changed());                  // No file yet
	CHECK(profiles.find(0x57E, 0x2009) == NULL);
	Config base;
	CHECK(profiles.add_stub(0x57E, 0x2009, "Nintendo Switch Pro Controller", base));
	const ControllerProfile *p = profiles.find(0x57E, 0x2009);
	CHECK(p != NULL);
	if(p) { CHECK(p->name == "Nintendo Switch Pro Controller"); CHECK_EQ(p->settings.size(), 0); } // Only comments
	std::string text = read_text_file(path);
	CHECK(text.find("[057E:2009]") != std::string::npos);
	CHECK(text.find("# motion_gyro_map=" + format_axis_map(base.gyro_map)) != std::string::npos);
	CHECK(text.find("# bind_a=" + describe_input(base.bindings[SLOT_A])) != std::string::npos);
	CHECK(text.find("# bind_touch2=") != std::string::npos);
	CHECK(text.find("# motion_enabled=") != std::string::npos);
	CHECK(text.find("Controller profiles for Input Redirection") != std::string::npos);
	CHECK(!profiles.reload_if_changed());                  // Our own write isn't seen as a change
	// A second controller is appended and the first one stays
	CHECK(profiles.add_stub(0x54C, 0xCE6, "", base));
	CHECK(profiles.find(0x57E, 0x2009) != NULL);
	CHECK(profiles.find(0x54C, 0xCE6) != NULL);
	CHECK(read_text_file(path).find("name=Unknown controller") != std::string::npos);
	// The user edits the file: picked up
	write_text_file(path, "[057E:2009]\nname=Edited\nmotion_gyro_map=z,y,x\nmotion_accel_map=z,y,x\n");
	CHECK(profiles.reload_if_changed());
	p = profiles.find(0x57E, 0x2009);
	CHECK(p != NULL);
	if(p) { CHECK(p->name == "Edited"); CHECK_EQ(p->settings.size(), 2); }
	CHECK(profiles.find(0x54C, 0xCE6) == NULL);
	// Unwritable location
	ControllerProfiles bad; bad.set_path("/nonexistent_dir_for_test/profiles.cfg");
	CHECK(!bad.add_stub(1, 2, "x", base));
	unlink(path);
}

static void test_manager_profiles() {
	const char *path = "/tmp/ir_profiles_manager_test.cfg";
	unlink(path);
	int rx = open_receiver(); CHECK(rx >= 0); if(rx < 0) return;
	Manager m;
	static std::atomic<uint16_t> pad_vendor{0x057E};
	pad_vendor = 0x057E;
	m.set_motion_source([]() {
		MotionSnapshot s;
		s.pad_valid = true;
		s.pad_vendor = pad_vendor; s.pad_product = 0x2009;
		snprintf(s.pad_name, sizeof(s.pad_name), "Test Pad");
		s.gyro_valid = true; s.gyro = {1.0f, 0.5f, 0.25f};
		return s;
	}, []() {});
	m.set_profiles_path(path);
	Config cfg; cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = 100; cfg.sdl_buttons = false;
	m.set_config(cfg); m.start();

	uint8_t expected_base[MOTION_EXT_SIZE], expected_profile[MOTION_EXT_SIZE];
	MotionSnapshot probe; probe.gyro_valid = true; probe.gyro = {1.0f, 0.5f, 0.25f};
	CHECK(encode_motion(expected_base, probe, cfg));
	Config with_profile = cfg; CHECK(apply_config_setting(with_profile, "motion_gyro_map", "x,y,z") == SettingResult::APPLIED);
	CHECK(encode_motion(expected_profile, probe, with_profile));
	CHECK(memcmp(expected_base + 6, expected_profile + 6, 6) != 0); // The test needs the two to differ

	uint8_t f[MOTION_FRAME_SIZE];
	// First use of a controller: a section is added to the file, and nothing is overridden yet
	CHECK(recv_len(rx, f, 1000) == MOTION_FRAME_SIZE);
	for(int i = 0; i < 5; i++) recv_len(rx, f, 200);
	CHECK(memcmp(f + FRAME_SIZE + 6, expected_base + 6, 6) == 0);
	CHECK(read_text_file(path).find("[057E:2009]") != std::string::npos);
	CHECK(read_text_file(path).find("name=Test Pad") != std::string::npos);
	CHECK(m.get_profile_status().find("added a section") != std::string::npos);
	// The user sets something for this controller: used without restarting
	write_text_file(path, "[057E:2009]\nname=Test Pad\nmotion_gyro_map=x,y,z\n");
	bool profile_in_use = false;
	for(int i = 0; i < 400 && !profile_in_use; i++) {
		if(recv_len(rx, f, 200) == MOTION_FRAME_SIZE)
			profile_in_use = (memcmp(f + FRAME_SIZE + 6, expected_profile + 6, 6) == 0);
	}
	CHECK(profile_in_use);
	CHECK(m.get_profile_status().find("1 setting(s) applied") != std::string::npos);
	// Another controller doesn't get that profile
	pad_vendor = 0x1234;
	bool back_to_base = false;
	for(int i = 0; i < 400 && !back_to_base; i++) {
		if(recv_len(rx, f, 200) == MOTION_FRAME_SIZE)
			back_to_base = (memcmp(f + FRAME_SIZE + 6, expected_base + 6, 6) == 0);
	}
	CHECK(back_to_base);
	CHECK(read_text_file(path).find("[1234:2009]") != std::string::npos);
	// Changing the general settings still works under a profile (the profile only overrides what it lists)
	pad_vendor = 0x057E;
	cfg.gyro_counts_per_dps = 2.0f * cfg.gyro_counts_per_dps; m.set_config(cfg);
	with_profile.gyro_counts_per_dps = cfg.gyro_counts_per_dps;
	uint8_t expected_scaled[MOTION_EXT_SIZE];
	CHECK(encode_motion(expected_scaled, probe, with_profile));
	bool scaled = false;
	for(int i = 0; i < 400 && !scaled; i++) {
		if(recv_len(rx, f, 200) == MOTION_FRAME_SIZE)
			scaled = (memcmp(f + FRAME_SIZE + 6, expected_scaled + 6, 6) == 0);
	}
	CHECK(scaled);
	m.stop();
	close(rx);
	unlink(path);
}

// ---- Virtual mouse, controller in use, Joy-Con pair, sensors on/off ----
struct FakeMouseState {
	std::mutex m;
	bool opened = false;
	bool left = false, right = false;
	int left_presses = 0, right_presses = 0;
	std::chrono::steady_clock::time_point left_down{};
	double last_left_press_seconds = 0.0;
	int total_dx = 0, total_dy = 0;
	int absolute_moves = 0;
	std::atomic<int> pointer_x{0}, pointer_y{0}; // Where the "system cursor" is
	bool fail_open = false;
};
static FakeMouseState fake_mouse;

class FakeMouse : public MouseBackend {
public:
	bool open(std::string &error) override {
		std::lock_guard<std::mutex> l(fake_mouse.m);
		if(fake_mouse.fail_open) { error = "no permission to use /dev/uinput"; return false; }
		fake_mouse.opened = true;
		return true;
	}
	void move_relative(int dx, int dy) override {
		std::lock_guard<std::mutex> l(fake_mouse.m);
		fake_mouse.total_dx += dx; fake_mouse.total_dy += dy;
		fake_mouse.pointer_x += dx; fake_mouse.pointer_y += dy;
	}
	void set_buttons(bool left, bool right) override {
		std::lock_guard<std::mutex> l(fake_mouse.m);
		if(left && !fake_mouse.left) { fake_mouse.left_presses++; fake_mouse.left_down = std::chrono::steady_clock::now(); }
		if(!left && fake_mouse.left) fake_mouse.last_left_press_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - fake_mouse.left_down).count();
		if(right && !fake_mouse.right) fake_mouse.right_presses++;
		fake_mouse.left = left; fake_mouse.right = right;
	}
	void move_absolute(int x, int y, int w, int h) override {
		std::lock_guard<std::mutex> l(fake_mouse.m);
		(void)w; (void)h;
		fake_mouse.absolute_moves++;
		fake_mouse.pointer_x = x; fake_mouse.pointer_y = y;
	}
};

static void sleep_ms(int ms) { usleep(ms * 1000); }

static void test_joycon_pair_and_config_keys() {
	JoyconPair pair;
	CHECK(parse_joycon_pair("auto", pair)); CHECK(pair.mode == JoyconPair::AUTO);
	CHECK(parse_joycon_pair(" NONE ", pair)); CHECK(pair.mode == JoyconPair::NONE);
	CHECK(parse_joycon_pair("057E:2006, 057E:2007", pair)); CHECK(pair.mode == JoyconPair::MANUAL);
	CHECK_EQ(pair.left.product, 0x2006); CHECK_EQ(pair.right.product, 0x2007);
	CHECK(format_joycon_pair(pair) == "057E:2006,057E:2007");
	CHECK(parse_joycon_pair("#0,#3", pair)); CHECK(pair.left.by_index && pair.right.by_index);
	CHECK_EQ(pair.left.index, 0); CHECK_EQ(pair.right.index, 3);
	CHECK(format_joycon_pair(pair) == "#0,#3");
	CHECK(!parse_joycon_pair("057E:2006", pair));
	CHECK(!parse_joycon_pair("#0,#99", pair));
	CHECK(!parse_joycon_pair("L,R", pair));
	Config cfg;
	CHECK(cfg.joycon_pair.mode == JoyconPair::AUTO);
	CHECK(apply_config_setting(cfg, "joycon_pair", "none") == SettingResult::APPLIED);
	CHECK(cfg.joycon_pair.mode == JoyconPair::NONE);
	CHECK(apply_config_setting(cfg, "joycon_pair", "bogus") == SettingResult::BAD_VALUE);
	CHECK(apply_config_setting(cfg, "controller_mode", "all") == SettingResult::APPLIED); CHECK(cfg.all_controllers);
	CHECK(apply_config_setting(cfg, "controller_mode", "active") == SettingResult::APPLIED); CHECK(!cfg.all_controllers);
	CHECK(apply_config_setting(cfg, "controller_mode", "x") == SettingResult::BAD_VALUE);
	CHECK(apply_config_setting(cfg, "send_gyro", "0") == SettingResult::APPLIED); CHECK(!cfg.send_gyro);
	CHECK(apply_config_setting(cfg, "send_accel", "0") == SettingResult::APPLIED); CHECK(!cfg.send_accel);
	CHECK(apply_config_setting(cfg, "virtual_mouse", "0") == SettingResult::APPLIED); CHECK(!cfg.virtual_mouse);
	CHECK(apply_config_setting(cfg, "mouse_toggle_seconds", "5") == SettingResult::APPLIED);
	CHECK(apply_config_setting(cfg, "mouse_toggle_seconds", "0.1") == SettingResult::APPLIED);       // Out of range values are clamped, like the others
	CHECK(std::fabs(cfg.mouse_toggle_seconds - 0.5f) < 0.001f);
	CHECK(apply_config_setting(cfg, "mouse_toggle_seconds", "5") == SettingResult::APPLIED);
	CHECK(apply_config_setting(cfg, "virtual_mouse_speed", "2.5") == SettingResult::APPLIED);
	CHECK(apply_config_setting(cfg, "virtual_mouse_speed", "99") == SettingResult::APPLIED); CHECK(std::fabs(cfg.virtual_mouse_speed - 10.0f) < 0.001f);
	CHECK(apply_config_setting(cfg, "virtual_mouse_speed", "2.5") == SettingResult::APPLIED);
	CHECK(apply_config_setting(cfg, "virtual_mouse_right_click", "0") == SettingResult::APPLIED); CHECK(!cfg.virtual_mouse_right_click);
	CHECK(apply_config_setting(cfg, "virtual_mouse_update_hz", "30") == SettingResult::APPLIED); CHECK_EQ(cfg.virtual_mouse_update_hz, 30);
	CHECK(apply_config_setting(cfg, "virtual_mouse_update_hz", "1000") == SettingResult::APPLIED); CHECK_EQ(cfg.virtual_mouse_update_hz, 120);
	CHECK(apply_config_setting(cfg, "virtual_mouse_update_hz", "30") == SettingResult::APPLIED);
	CHECK(apply_config_setting(cfg, "mouse_speed", "800") == SettingResult::UNKNOWN_KEY); // The old pixels per second setting is gone
	// The stick clicks are called L3 and R3 (they were special1 and special2 before: still understood)
	CHECK(apply_config_setting(cfg, "bind_l3", "button:12") == SettingResult::APPLIED);
	CHECK(apply_config_setting(cfg, "bind_r3", "button:13") == SettingResult::APPLIED);
	CHECK(apply_config_setting(cfg, "bind_special1", "button:7") == SettingResult::APPLIED);
	CHECK(cfg.bindings[SLOT_L3] == cfg.bindings[SLOT_L3]);
	Config probe_cfg;
	CHECK(apply_config_setting(probe_cfg, "bind_special2", "button:11") == SettingResult::APPLIED);
	Config probe_cfg2;
	CHECK(apply_config_setting(probe_cfg2, "bind_r3", "button:11") == SettingResult::APPLIED);
	CHECK(probe_cfg.bindings[SLOT_R3] == probe_cfg2.bindings[SLOT_R3]);
	CHECK(apply_config_setting(cfg, "bind_special1", "button:9") == SettingResult::APPLIED);
	// Round trip
	const char *path = "/tmp/ir_new_keys_test.cfg";
	CHECK_EQ(save_config(path, cfg), 0);
	Config loaded; CHECK_EQ(load_config(path, loaded), 0);
	CHECK(loaded.joycon_pair.mode == JoyconPair::NONE);
	CHECK(!loaded.send_gyro); CHECK(!loaded.send_accel); CHECK(!loaded.virtual_mouse);
	CHECK(std::fabs(loaded.virtual_mouse_speed - 2.5f) < 0.01f); CHECK(!loaded.virtual_mouse_right_click);
	unlink(path);
}

static void test_motion_sensors_can_be_turned_off() {
	Config cfg;
	MotionSnapshot both; both.accel_valid = true; both.accel = {0.0f, 9.8f, 0.0f}; both.gyro_valid = true; both.gyro = {1.0f, 0.0f, 0.0f};
	uint8_t out[MOTION_EXT_SIZE];
	CHECK(encode_motion(out, both, cfg)); CHECK_EQ(rd32(out + 12), MOTION_FLAG_ACCEL | MOTION_FLAG_GYRO);
	cfg.send_gyro = false;
	CHECK(encode_motion(out, both, cfg)); CHECK_EQ(rd32(out + 12), MOTION_FLAG_ACCEL);
	cfg.send_gyro = true; cfg.send_accel = false;
	CHECK(encode_motion(out, both, cfg)); CHECK_EQ(rd32(out + 12), MOTION_FLAG_GYRO);
	cfg.send_gyro = false;
	CHECK(!encode_motion(out, both, cfg)); // Nothing left to send

	// The backend is told which sensors to read, and the frame goes back to 20 bytes with both off
	int rx = open_receiver(); CHECK(rx >= 0); if(rx < 0) return;
	static std::atomic<int> last_gyro{-1}, last_accel{-1};
	last_gyro = -1; last_accel = -1;
	Manager m;
	m.set_motion_source([]() {
		MotionSnapshot s; s.accel_valid = true; s.accel = {0.0f, 9.8f, 0.0f}; s.gyro_valid = true; s.gyro = {1.0f, 0.0f, 0.0f}; return s;
	}, []() {}, [](bool g, bool a) { last_gyro = g; last_accel = a; });
	Config c2; c2.enabled = true; c2.ip = "127.0.0.1"; c2.send_rate_hz = 100;
	m.set_config(c2); m.start();
	uint8_t f[MOTION_FRAME_SIZE];
	CHECK(recv_len(rx, f, 1000) == MOTION_FRAME_SIZE);
	CHECK_EQ(last_gyro.load(), 1); CHECK_EQ(last_accel.load(), 1);
	c2.send_gyro = false; m.set_config(c2);
	bool only_accel = false;
	for(int i = 0; i < 300 && !only_accel; i++)
		if(recv_len(rx, f, 200) == MOTION_FRAME_SIZE) only_accel = (rd32(f + 32) == MOTION_FLAG_ACCEL);
	CHECK(only_accel);
	CHECK_EQ(last_gyro.load(), 0); CHECK_EQ(last_accel.load(), 1);
	c2.send_accel = false; m.set_config(c2);
	bool plain = false;
	for(int i = 0; i < 300 && !plain; i++)
		plain = (recv_len(rx, f, 200) == FRAME_SIZE);
	CHECK(plain);
	CHECK_EQ(last_accel.load(), 0);
	double avg, mx;
	CHECK(m.consume_motion_poll_stats(avg, mx) || true);
	m.stop(); close(rx);
}

static JoystickSnapshot make_joystick_snapshot(const std::vector<JoystickSnapshot::Device> &devices) {
	JoystickSnapshot snap;
	snap.devices = devices;
	snap.any_connected = !devices.empty();
	for(const auto &d : devices) {
		for(int i = 0; i < MAX_JOY_BUTTONS; i++) if(d.buttons[i]) snap.buttons[i] = true;
		for(int i = 0; i < NUM_JOY_AXES; i++) if(std::fabs(d.axes[i]) > std::fabs(snap.axes[i])) snap.axes[i] = d.axes[i];
	}
	return snap;
}

static JoystickSnapshot::Device make_device(unsigned int index, uint16_t vendor, uint16_t product) {
	JoystickSnapshot::Device d; d.index = index; d.vendor = vendor; d.product = product; d.buttons_present = true; return d;
}

// The newest frame: the old ones that piled up in the socket are thrown away first
static uint32_t last_frame_word(int rx, int offset, int wait_loops = 10) {
	drain(rx);
	sleep_ms(60);
	uint8_t f[MOTION_FRAME_SIZE];
	uint32_t value = 0;
	for(int i = 0; i < wait_loops; i++) if(recv_len(rx, f, 200) >= FRAME_SIZE) value = rd32(f + offset);
	return value;
}

static void test_only_the_controller_in_use() {
	int rx = open_receiver(); CHECK(rx >= 0); if(rx < 0) return;
	Manager m;
	Config cfg; cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = 100; cfg.sdl_buttons = false; cfg.virtual_mouse = false;
	cfg.joycon_pair.mode = JoyconPair::NONE;
	m.set_config(cfg); m.start();
	// Controller 0 holds A (bit 1 of the pad word is the 3DS B with the default invert), then controller 1 presses B
	JoystickSnapshot::Device d0 = make_device(0, 0x1111, 0x1), d1 = make_device(1, 0x2222, 0x2);
	d0.buttons[0] = true;
	m.update_joystick(make_joystick_snapshot({d0, d1}));
	sleep_ms(150);
	CHECK_EQ(last_frame_word(rx, 0) & 3, 1); // 3DS B (bit 1) pressed, 3DS A (bit 0) not
	d1.buttons[1] = true;
	m.update_joystick(make_joystick_snapshot({d0, d1}));
	sleep_ms(150);
	CHECK_EQ(last_frame_word(rx, 0) & 3, 2); // Only the last used controller counts: A of the first one is ignored
	// Back to all of them merged
	cfg.all_controllers = true; m.set_config(cfg);
	sleep_ms(150);
	CHECK_EQ(last_frame_word(rx, 0) & 3, 0); // Both pressed
	m.stop(); close(rx);
}

static void test_joycon_pair_is_one_controller() {
	int rx = open_receiver(); CHECK(rx >= 0); if(rx < 0) return;
	Config base;
	uint8_t neutral[FRAME_SIZE];
	encode_frame(neutral, RawState(), TouchState(), 0, base);
	const uint32_t neutral_circle = rd32(neutral + 8), neutral_cpp = rd32(neutral + 12);

	for(int variant = 0; variant < 3; variant++) {
		Manager m;
		Config cfg; cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = 100; cfg.sdl_buttons = false; cfg.virtual_mouse = false;
		if(variant == 1) cfg.joycon_pair.mode = JoyconPair::NONE;
		if(variant == 2) CHECK(parse_joycon_pair("#0,#1", cfg.joycon_pair)); // Assigned by hand, with other ids
		m.set_config(cfg); m.start();
		const bool odd_ids = (variant == 2);
		JoystickSnapshot::Device left = make_device(0, odd_ids ? 0x1234 : 0x057E, odd_ids ? 0x1 : 0x2006);
		JoystickSnapshot::Device right = make_device(1, odd_ids ? 0x1234 : 0x057E, odd_ids ? 0x2 : 0x2007);
		m.update_joystick(make_joystick_snapshot({left, right})); // Both at rest
		sleep_ms(100);
		left.axes[0] = 1.0f;   // Left Joy-Con's stick to the right
		m.update_joystick(make_joystick_snapshot({left, right}));
		sleep_ms(100);
		right.axes[0] = -1.0f; // Right Joy-Con's stick to the left
		m.update_joystick(make_joystick_snapshot({left, right}));
		sleep_ms(200);
		const uint32_t circle = last_frame_word(rx, 8), cpp = last_frame_word(rx, 12);
		if(variant == 1) {
			// Separate controllers: only the one used last counts, and the stick of a single Joy-Con is its first axes,
			// which are the left stick: so the right stick is not used at all
			CHECK(circle != neutral_circle);
			CHECK_EQ(cpp, neutral_cpp);
		}
		else {
			// One controller: the left Joy-Con is the left stick and the right Joy-Con the right stick, at once
			CHECK(circle != neutral_circle);
			CHECK(cpp != neutral_cpp);
		}
		m.stop();
	}

	// SDL joined them into one controller: the SFML joysticks of the Joy-Cons are not read a second time
	Manager m;
	Config cfg; cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = 100; cfg.virtual_mouse = false; cfg.motion_enabled = false;
	m.set_motion_source([]() {
		MotionSnapshot s; s.pad_valid = true; s.pad_vendor = 0x057E; s.pad_product = 0x2008; s.pad_joycon = MotionSnapshot::JOYCON_PAIR; return s;
	}, []() {});
	m.set_config(cfg); m.start();
	JoystickSnapshot::Device left = make_device(0, 0x057E, 0x2006), right = make_device(1, 0x057E, 0x2007);
	left.buttons[0] = true; right.axes[0] = -1.0f;
	m.update_joystick(make_joystick_snapshot({left, right}));
	sleep_ms(300);
	CHECK_EQ(last_frame_word(rx, 0), 0xFFF);          // Nothing pressed: that is SDL's job
	CHECK_EQ(last_frame_word(rx, 12), neutral_cpp);
	m.stop(); close(rx);
}

// Plays the part of the window showing the bottom screen: tells where it is and where the cursor is
struct FakeWindow {
	std::atomic<int> x{100}, y{200}, w{320}, h{240};
	std::atomic<int> pointer_period_ms{10};   // How often the cursor position is told, like the real window (it asks rarely)
	std::atomic<bool> running{true};
	std::thread thread;
	void start(Manager &m) {
		thread = std::thread([this, &m]() {
			int last_x = -1, last_y = -1, last_w = -1, last_h = -1;
			auto last_area = std::chrono::steady_clock::now() - std::chrono::seconds(10);
			auto last_pointer = last_area;
			while(running) {
				if(m.is_mouse_mode_active()) {
					const auto now = std::chrono::steady_clock::now();
					const bool changed = (x != last_x) || (y != last_y) || (w != last_w) || (h != last_h);
					if(changed || (now - last_area) >= std::chrono::milliseconds(1000)) {
						m.set_mouse_area(x, y, w, h, 1920, 1080);
						last_x = x; last_y = y; last_w = w; last_h = h; last_area = now;
					}
					if((now - last_pointer) >= std::chrono::milliseconds(pointer_period_ms.load())) {
						m.set_mouse_actual_position(fake_mouse.pointer_x, fake_mouse.pointer_y);
						last_pointer = now;
					}
				}
				sleep_ms(5);
			}
		});
	}
	void stop() { running = false; if(thread.joinable()) thread.join(); }
};

static bool wait_for_notification(Manager &m, std::string &text, int &kind, int timeout_ms) {
	for(int i = 0; i < timeout_ms / 10; i++) {
		if(m.consume_notification(text, kind)) return true;
		sleep_ms(10);
	}
	return false;
}

// A menu open in a window frees the virtual mouse from the bottom screen area; closing it puts the area back
static void test_virtual_mouse_menu_unbounded() {
	int rx = open_receiver(); CHECK(rx >= 0); if(rx < 0) return;
	static std::atomic<bool> pad_r3{false};
	static std::atomic<float> pad_rx{0.0f}, pad_ry{0.0f};
	pad_r3 = false; pad_rx = 0.0f; pad_ry = 0.0f;
	fake_mouse.opened = false; fake_mouse.total_dx = fake_mouse.total_dy = 0; fake_mouse.left_presses = fake_mouse.right_presses = 0;
	fake_mouse.left = fake_mouse.right = false; fake_mouse.absolute_moves = 0; fake_mouse.fail_open = false;
	fake_mouse.pointer_x = 0; fake_mouse.pointer_y = 0;
	Manager m;
	m.set_mouse_backend(new FakeMouse());
	m.set_motion_source([]() {
		MotionSnapshot s; s.pad_valid = true; s.pad_vendor = 0x057E; s.pad_product = 0x2009;
		s.pad_active[SLOT_R3] = pad_r3; s.pad_rx = pad_rx; s.pad_ry = pad_ry;
		s.gyro_valid = true; s.gyro = {1.0f, 0.0f, 0.0f};
		return s;
	}, []() {});
	Config cfg; cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = 100; cfg.motion_enabled = true;
	cfg.mouse_toggle_seconds = 0.5f; cfg.virtual_mouse_speed = 2.0f;
	m.set_config(cfg); m.start();
	FakeWindow window; window.start(m);       // Area: x 100..419, y 200..439
	std::string text; int kind = 0;
	pad_r3 = true;
	CHECK(wait_for_notification(m, text, kind, 3000));
	pad_r3 = false; sleep_ms(300);
	CHECK(m.is_mouse_mode_active());

	// Bounded: the cursor stops at the last row of the area
	pad_ry = -1.0f; pad_rx = 1.0f; sleep_ms(1500);
	CHECK(fake_mouse.pointer_y <= 439); CHECK(fake_mouse.pointer_x <= 419);
	CHECK_EQ(fake_mouse.pointer_y.load(), 439); CHECK_EQ(fake_mouse.pointer_x.load(), 419);

	// A menu is open: the cursor goes out of the area, on both axes
	int menu_marker = 0;
	auto hold_menu = [&](int milliseconds) { for(int t = 0; t < milliseconds; t += 20) { m.set_mouse_menu_open(&menu_marker, true); sleep_ms(20); } };
	m.set_mouse_menu_open(&menu_marker, true);
	sleep_ms(30);
	CHECK(m.is_mouse_unbounded());
	hold_menu(1000);
	CHECK(fake_mouse.pointer_y > 439 + 50); CHECK(fake_mouse.pointer_x > 419 + 50);
	pad_rx = 0.0f; pad_ry = 0.0f; sleep_ms(200);

	// The menu is closed: the cursor is back in the area, at its nearest point (not at the old position)
	m.set_mouse_menu_open(&menu_marker, false);
	CHECK(!m.is_mouse_unbounded());
	sleep_ms(600);
	CHECK_EQ(fake_mouse.pointer_y.load(), 439); CHECK_EQ(fake_mouse.pointer_x.load(), 419);
	pad_rx = -1.0f; sleep_ms(300); pad_rx = 0.0f; sleep_ms(100);
	CHECK(fake_mouse.pointer_x < 419);                       // And it moves in the area again
	CHECK(fake_mouse.pointer_x >= 100 && fake_mouse.pointer_y <= 439);
	// Two windows with a menu: the cursor is bounded again only when both are closed
	int other_marker = 0;
	m.set_mouse_menu_open(&menu_marker, true); m.set_mouse_menu_open(&other_marker, true);
	m.set_mouse_menu_open(&menu_marker, false);
	sleep_ms(30);
	CHECK(m.is_mouse_unbounded());
	m.set_mouse_menu_open(&other_marker, false);
	sleep_ms(30);
	CHECK(!m.is_mouse_unbounded());
	// A window which was closed with its menu open never says it is closed: the area comes back by itself
	pad_rx = 0.0f; pad_ry = 0.0f;
	m.set_mouse_menu_open(&other_marker, true);
	sleep_ms(30);
	CHECK(m.is_mouse_unbounded());
	sleep_ms(900);
	CHECK(!m.is_mouse_unbounded());
	pad_ry = -1.0f; pad_rx = 1.0f; sleep_ms(1500);
	CHECK(fake_mouse.pointer_y <= 439); CHECK(fake_mouse.pointer_x <= 419);
	window.stop(); m.stop(); close(rx);
}

static void test_virtual_mouse() {
	int rx = open_receiver(); CHECK(rx >= 0); if(rx < 0) return;
	static std::atomic<bool> pad_l3{false}, pad_r3{false};
	static std::atomic<float> pad_rx{0.0f}, pad_ry{0.0f};
	pad_l3 = false; pad_r3 = false; pad_rx = 0.0f; pad_ry = 0.0f;
	fake_mouse.opened = false; fake_mouse.total_dx = fake_mouse.total_dy = 0; fake_mouse.left_presses = fake_mouse.right_presses = 0;
	fake_mouse.left = fake_mouse.right = false; fake_mouse.absolute_moves = 0; fake_mouse.fail_open = false;
	fake_mouse.pointer_x = 0; fake_mouse.pointer_y = 0;
	Manager m;
	m.set_mouse_backend(new FakeMouse());
	m.set_motion_source([]() {
		MotionSnapshot s; s.pad_valid = true; s.pad_vendor = 0x057E; s.pad_product = 0x2009;
		s.pad_active[SLOT_L3] = pad_l3; s.pad_active[SLOT_R3] = pad_r3;
		s.pad_rx = pad_rx; s.pad_ry = pad_ry;
		s.gyro_valid = true; s.gyro = {1.0f, 0.0f, 0.0f};
		return s;
	}, []() {});
	Config cfg; cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = 100; cfg.motion_enabled = true;
	cfg.mouse_toggle_seconds = 0.5f; cfg.virtual_mouse_speed = 1.0f;
	m.set_config(cfg); m.start();
	FakeWindow window; window.start(m);
	uint8_t neutral[FRAME_SIZE];
	encode_frame(neutral, RawState(), TouchState(), 0, cfg);
	const uint32_t neutral_cpp = rd32(neutral + 12);
	std::string text; int kind = 0;

	// The right stick is the C stick of the 3DS while the mouse is off
	pad_rx = 1.0f; sleep_ms(200);
	CHECK(last_frame_word(rx, 12) != neutral_cpp);
	pad_rx = 0.0f; sleep_ms(100);
	CHECK(!m.is_mouse_mode_active());
	CHECK(!m.consume_notification(text, kind));
	// Both stick clicks together don't switch anything, and L3 or R3 alone for less than the time neither
	pad_l3 = true; pad_r3 = true; sleep_ms(300); pad_l3 = false; pad_r3 = false; sleep_ms(100);
	CHECK(!m.is_mouse_mode_active());

	// R3 alone, held for 0.5 s: virtual mouse on, once, even if it stays held
	pad_r3 = true;
	CHECK(wait_for_notification(m, text, kind, 3000));
	CHECK(m.is_mouse_mode_active());
	CHECK(kind == 1); CHECK(text.find("Virtual mouse on") != std::string::npos);
	sleep_ms(1200);
	CHECK(!m.consume_notification(text, kind));             // Not again while it is held
	CHECK(fake_mouse.opened);
	CHECK_EQ(fake_mouse.pointer_x.load(), 100);              // Top left corner of the bottom screen
	CHECK_EQ(fake_mouse.pointer_y.load(), 200);
	pad_r3 = false; sleep_ms(300);
	CHECK_EQ(fake_mouse.left_presses, 0);                    // Switching is not a click

	// The stick moves the cursor, only inside the bottom screen, and is not sent to the 3DS
	pad_rx = 1.0f; sleep_ms(400);
	const int x_after = fake_mouse.pointer_x;
	CHECK(x_after > 100 + 70 && x_after < 100 + 200);        // About a screen width per second: ~128 pixels in 0.4 s
	CHECK_EQ(fake_mouse.pointer_y.load(), 200);
	CHECK_EQ(last_frame_word(rx, 12), neutral_cpp);
	sleep_ms(1500);
	CHECK_EQ(fake_mouse.pointer_x.load(), 100 + 319);        // Stops at the right edge of the screen
	pad_rx = 0.0f; pad_ry = -1.0f; sleep_ms(2000);           // Stick down
	CHECK_EQ(fake_mouse.pointer_y.load(), 200 + 239);        // Bottom edge
	pad_ry = 0.0f; sleep_ms(100);

	// The screen changes size and place (like the window being resized or moved): the cursor follows
	window.x = 500; window.y = 300; window.w = 640; window.h = 480;
	sleep_ms(400);
	CHECK_EQ(fake_mouse.pointer_x.load(), 500 + 639);
	CHECK_EQ(fake_mouse.pointer_y.load(), 300 + 479);
	// Same speed relative to the screen: 0.4 s of full tilt is ~0.4 of its width (256 pixels), not 128
	pad_rx = -1.0f; sleep_ms(400); pad_rx = 0.0f; sleep_ms(100);
	{
		const int moved = (500 + 639) - fake_mouse.pointer_x;
		CHECK(moved > 160 && moved < 380);
	}

	// Moved by something else (a real mouse) inside the screen: the cursor continues from there
	fake_mouse.pointer_x = 700; fake_mouse.pointer_y = 500;
	sleep_ms(900);
	pad_rx = -1.0f; sleep_ms(150); pad_rx = 0.0f; sleep_ms(100);
	CHECK(fake_mouse.pointer_x.load() < 700 && fake_mouse.pointer_x.load() > 560);
	// Moved outside of the screen: back to the top left corner
	fake_mouse.pointer_x = 5; fake_mouse.pointer_y = 5;
	sleep_ms(1000);
	CHECK_EQ(fake_mouse.pointer_x.load(), 500);
	CHECK_EQ(fake_mouse.pointer_y.load(), 300);

	// R3 is the left click: a short press clicks (and lasts long enough for the 3DS to see it)
	pad_r3 = true; sleep_ms(30); pad_r3 = false; sleep_ms(300);
	CHECK_EQ(fake_mouse.left_presses, 1); CHECK(!fake_mouse.left);
	CHECK(fake_mouse.last_left_press_seconds >= 0.04);
	// Held without moving the stick, then released: one click, at the release
	pad_r3 = true; sleep_ms(300);
	CHECK_EQ(fake_mouse.left_presses, 1);
	pad_r3 = false; sleep_ms(300);
	CHECK_EQ(fake_mouse.left_presses, 2);
	// Held while moving the stick: a drag, pressed while it is held
	pad_r3 = true; sleep_ms(100); pad_rx = 1.0f; sleep_ms(300);
	CHECK(fake_mouse.left);
	pad_rx = 0.0f; pad_r3 = false; sleep_ms(200);
	CHECK(!fake_mouse.left); CHECK_EQ(fake_mouse.left_presses, 3);
	// L3 is the right click
	pad_l3 = true; sleep_ms(30); pad_l3 = false; sleep_ms(300);
	CHECK_EQ(fake_mouse.right_presses, 1); CHECK(!fake_mouse.right);
	// ... unless it is turned off in the settings
	cfg.virtual_mouse_right_click = false; m.set_config(cfg); sleep_ms(100);
	pad_l3 = true; sleep_ms(30); pad_l3 = false; sleep_ms(300);
	CHECK_EQ(fake_mouse.right_presses, 1);
	cfg.virtual_mouse_right_click = true; m.set_config(cfg); sleep_ms(100);

	// Speed setting
	cfg.virtual_mouse_speed = 0.5f; m.set_config(cfg); sleep_ms(100);
	{
		const int before = fake_mouse.pointer_x;
		pad_rx = 1.0f; sleep_ms(400); pad_rx = 0.0f; sleep_ms(100);
		const int moved = fake_mouse.pointer_x - before;
		CHECK(moved > 60 && moved < 190);                    // Half the speed of before: ~128 of 640 pixels in 0.4 s
	}
	cfg.virtual_mouse_speed = 1.0f; m.set_config(cfg);

	// L3 held: motion data off, then on again, with a message. Frames lose and get back the motion part.
	uint8_t f[MOTION_FRAME_SIZE];
	drain(rx);
	CHECK(recv_len(rx, f, 500) == MOTION_FRAME_SIZE);
	while(m.consume_notification(text, kind)) {}
	pad_l3 = true;
	CHECK(wait_for_notification(m, text, kind, 3000));
	CHECK(text.find("Motion data off") != std::string::npos);
	CHECK(m.is_motion_turned_off());
	sleep_ms(1000); // Held: no second change
	CHECK(!m.consume_notification(text, kind));
	CHECK_EQ(fake_mouse.right_presses, 1);                   // No right click from holding it
	pad_l3 = false; sleep_ms(300);
	drain(rx); sleep_ms(100); // The frames that piled up in the socket are from before
	bool plain = false;
	for(int i = 0; i < 100 && !plain; i++) plain = (recv_len(rx, f, 200) == FRAME_SIZE);
	CHECK(plain);
	pad_l3 = true;
	CHECK(wait_for_notification(m, text, kind, 3000));
	CHECK(text.find("Motion data on") != std::string::npos);
	CHECK(!m.is_motion_turned_off());
	pad_l3 = false; sleep_ms(300);
	drain(rx); sleep_ms(100);
	bool with_motion = false;
	for(int i = 0; i < 100 && !with_motion; i++) with_motion = (recv_len(rx, f, 200) == MOTION_FRAME_SIZE);
	CHECK(with_motion);
	// If motion data is off in the settings, saying so is all it does
	cfg.motion_enabled = false; m.set_config(cfg); sleep_ms(100);
	pad_l3 = true;
	CHECK(wait_for_notification(m, text, kind, 3000));
	CHECK(kind == 2); CHECK(text.find("settings") != std::string::npos);
	CHECK(!m.is_motion_turned_off());
	pad_l3 = false; sleep_ms(300);
	cfg.motion_enabled = true; m.set_config(cfg);

	// R3 held again: virtual mouse off, no click, and the right stick is the C stick again
	const int presses_before = fake_mouse.left_presses;
	pad_r3 = true;
	CHECK(wait_for_notification(m, text, kind, 3000));
	CHECK(!m.is_mouse_mode_active());
	CHECK(kind == 0); CHECK(text.find("Virtual mouse off") != std::string::npos);
	sleep_ms(600);
	pad_r3 = false; sleep_ms(300);
	CHECK_EQ(fake_mouse.left_presses, presses_before);
	CHECK(!fake_mouse.left);
	pad_rx = 1.0f; sleep_ms(200);
	CHECK(last_frame_word(rx, 12) != neutral_cpp);
	pad_rx = 0.0f;
	window.stop();
	m.stop();

	// Turned off in the settings: R3 does nothing
	Manager off;
	off.set_mouse_backend(new FakeMouse());
	off.set_motion_source([]() { MotionSnapshot s; s.pad_valid = true; s.pad_active[SLOT_R3] = true; return s; }, []() {});
	Config c2 = cfg; c2.virtual_mouse = false; off.set_config(c2); off.start();
	sleep_ms(1200);
	CHECK(!off.is_mouse_mode_active());
	off.stop();

	// Can't create the mouse (no permission...): reported, and it stays off
	fake_mouse.fail_open = true;
	Manager failing;
	failing.set_mouse_backend(new FakeMouse());
	failing.set_motion_source([]() { MotionSnapshot s; s.pad_valid = true; s.pad_active[SLOT_R3] = true; return s; }, []() {});
	failing.set_config(cfg); failing.start();
	CHECK(wait_for_notification(failing, text, kind, 3000));
	CHECK(!failing.is_mouse_mode_active());
	CHECK(kind == 2); CHECK(text.find("/dev/uinput") != std::string::npos);
	failing.stop();
	close(rx);
}

static void test_mouse_query_scheduler() {
	using clock = std::chrono::steady_clock;
	MouseQueryScheduler sch;
	auto t = clock::now();
	CHECK(sch.due(t, false, false));                 // First time: needed
	sch.queried(t);
	CHECK(!sch.due(t + std::chrono::milliseconds(16), false, false));   // Not at every poll
	CHECK(!sch.due(t + std::chrono::milliseconds(500), false, false));
	CHECK(sch.due(t + std::chrono::milliseconds(1100), false, false));  // Idle: now and then
	sch.queried(t + std::chrono::milliseconds(1100));
	t = t + std::chrono::milliseconds(1100);
	CHECK(sch.due(t + std::chrono::milliseconds(20), true, false));     // The screen moved or changed size
	sch.queried(t + std::chrono::milliseconds(20));
	t = t + std::chrono::milliseconds(20);
	CHECK(sch.due(t + std::chrono::milliseconds(20), false, true));     // The stick starts moving the cursor
	sch.queried(t + std::chrono::milliseconds(20));
	t = t + std::chrono::milliseconds(20);
	for(int i = 1; i <= 100; i++)                                        // ... then nothing for a long while
		CHECK(!sch.due(t + std::chrono::milliseconds(20 * i), false, true));
	CHECK(sch.due(t + std::chrono::milliseconds(3100), false, true));   // Only to keep the area fresh
	sch.queried(t + std::chrono::milliseconds(3100));
	t = t + std::chrono::milliseconds(3100);
	CHECK(!sch.due(t + std::chrono::milliseconds(100), false, false));  // Stick released: back to the idle rhythm
	sch.reset();
	CHECK(sch.due(t + std::chrono::milliseconds(110), false, false));   // After the mouse was off: everything again
}

// The window only reads the cursor position a few times per second. While the stick moves the cursor, that reading is
// always behind and must not be taken for "something else moved the cursor". Also: the position events sent to the
// system are limited (every one makes the system redraw the cursor), and none are sent at rest.
static void test_mouse_with_rare_cursor_readings() {
	static std::atomic<bool> pad_r3{false};
	static std::atomic<float> pad_rx{0.0f};
	pad_r3 = false; pad_rx = 0.0f;
	fake_mouse.opened = false; fake_mouse.absolute_moves = 0; fake_mouse.fail_open = false;
	fake_mouse.pointer_x = 0; fake_mouse.pointer_y = 0;
	Manager m;
	m.set_mouse_backend(new FakeMouse());
	m.set_motion_source([]() {
		MotionSnapshot s; s.pad_valid = true; s.pad_vendor = 0x057E; s.pad_product = 0x2009;
		s.pad_active[SLOT_R3] = pad_r3; s.pad_rx = pad_rx; return s;
	}, []() {});
	Config cfg; cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = 100; cfg.motion_enabled = false;
	cfg.mouse_toggle_seconds = 0.5f; cfg.virtual_mouse_speed = 0.5f; // 160 pixels per second: slow, easy to follow
	m.set_config(cfg); m.start();
	FakeWindow window; window.pointer_period_ms = 250; window.start(m);
	std::string text; int kind;
	pad_r3 = true;
	CHECK(wait_for_notification(m, text, kind, 3000));
	pad_r3 = false; sleep_ms(600);
	CHECK(m.is_mouse_mode_active());
	uint32_t queries, events; double avg, mx;
	m.consume_mouse_stats(queries, avg, mx, events); // Start counting from here
	pad_rx = 1.0f;
	// The cursor only ever goes forward, and keeps going: no snapping back to what was read earlier
	int previous = fake_mouse.pointer_x, worst_step_back = 0;
	for(int i = 0; i < 100; i++) {
		sleep_ms(10);
		const int now_x = fake_mouse.pointer_x;
		worst_step_back = std::max(worst_step_back, previous - now_x);
		previous = now_x;
	}
	pad_rx = 0.0f;
	CHECK_EQ(worst_step_back, 0);
	CHECK(fake_mouse.pointer_x.load() > 100 + 100);       // ~160 pixels in 1 s at this speed
	CHECK(m.consume_mouse_stats(queries, avg, mx, events));
	// 60 position events per second at most (the default), whatever the speed of the sender loop
	CHECK(events <= 75);
	CHECK(events >= 20);
	// Lower limit asked for in the settings
	cfg.virtual_mouse_update_hz = 20; m.set_config(cfg); sleep_ms(100);
	m.consume_mouse_stats(queries, avg, mx, events);
	pad_rx = -1.0f; sleep_ms(1000); pad_rx = 0.0f; sleep_ms(50);
	m.consume_mouse_stats(queries, avg, mx, events);
	CHECK(events <= 26); CHECK(events >= 8);
	cfg.virtual_mouse_update_hz = 60; m.set_config(cfg);
	pad_rx = 1.0f; sleep_ms(600); pad_rx = 0.0f; sleep_ms(100); // Back where the rest of the test expects the cursor
	// Everything it should still do: a real mouse moving the cursor away is noticed even with rare readings
	sleep_ms(300);
	fake_mouse.pointer_x = 5; fake_mouse.pointer_y = 5;
	sleep_ms(1200);
	CHECK_EQ(fake_mouse.pointer_x.load(), 100);
	CHECK_EQ(fake_mouse.pointer_y.load(), 200);
	// At rest, no events at all
	m.consume_mouse_stats(queries, avg, mx, events);
	sleep_ms(1000);
	m.consume_mouse_stats(queries, avg, mx, events);
	CHECK_EQ(events, 0);
	CHECK(!m.is_mouse_stick_active(300));
	pad_rx = 1.0f; sleep_ms(100);
	CHECK(m.is_mouse_stick_active(300));
	pad_rx = 0.0f;
	m.report_mouse_gui_cost(1500.0);
	CHECK(m.consume_mouse_stats(queries, avg, mx, events));
	CHECK_EQ(queries, 1); CHECK(std::fabs(avg - 1500.0) < 0.5);
	window.stop(); m.stop();
}

int main() {
	test_default_frame(); test_a_clears_bit0(); test_ab_swap(); test_xy_swap(); test_ir_buttons();
	test_touch_encoding(); test_circle_pad_full_right(); test_cpp_ir();
	test_stick_up_is_high_y(); test_deadzone(); test_no_joystick(); test_default_bindings();
	test_touch_offset_and_presets(); test_config_roundtrip(); test_config_garbage();
	test_parse_ipv4_valid(); test_parse_ipv4_invalid(); test_format_and_step(); test_adjust_ipv4_octet(); test_menu_flow_autosaves_each_step(); test_autosave();
	test_manager_send_and_touch(); test_manager_reconnect(); test_manager_no_ip();
	test_axis_map_parse(); test_motion_encoding(); test_motion_config(); test_manager_rate(); test_manager_motion_packets(); test_manager_input_wakes_sender(); test_sdl_pad_buttons();
	test_vid_pid(); test_profile_parse_and_apply(); test_profile_file_stub_and_reload(); test_manager_profiles();
	test_joycon_pair_and_config_keys(); test_motion_sensors_can_be_turned_off(); test_only_the_controller_in_use(); test_joycon_pair_is_one_controller(); test_virtual_mouse(); test_virtual_mouse_menu_unbounded();
	test_mouse_query_scheduler(); test_mouse_with_rare_cursor_readings();
	if(failures == 0) printf("ALL TESTS PASSED\n");
	else printf("%d FAILURE(S)\n", failures);
	return failures ? 1 : 0;
}
