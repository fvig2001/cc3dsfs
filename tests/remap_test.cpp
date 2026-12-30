// Build: g++ -std=c++20 -Iinclude -pthread tests/remap_test.cpp source/InputRedirection.cpp source/InputRedirectionMouse.cpp -o remap_test
#include "InputRedirection.hpp"
#include "RemapUI.hpp"
#include <cstdio>
#include <cstdlib>
#include <set>
#include <thread>
using namespace ir;
#define CHECK(c) do { if(!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); std::exit(1); } } while(0)
static void wait_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

static void test_menu() {
	std::remove("remap_test.cfg");
	auto press = [](RemapUI &ui, const std::string &label) {
		for(auto &b : ui.buttons())
			if((b.label == label) && (b.id != RemapUI::UI_LABEL)) { ui.click_at(b.x + b.w / 2, b.y + b.h / 2); return; }
		CHECK(!"button not found");
	};
	for(int touch = 0; touch < 2; touch++) {
		RemapUI ui;
		TouchSet keys; keys.set[0] = true; keys.x[0] = 40; keys.y[0] = 50; keys.dir[0] = DIR_UP | DIR_LEFT;
		if(touch) ui.open_touch(keys, "remap_test.cfg");
		else { ui.open(RemapTable{}, "remap_test.cfg"); ui.click(RemapUI::UI_INC); }
		press(ui, "Save"); press(ui, "a"); press(ui, "Save");
		press(ui, "Reset"); CHECK(!ui.get_touch().set[0] || !touch); CHECK(ui.get_table() == RemapTable{});
		press(ui, "Load"); press(ui, "a");
		if(touch) CHECK(format_touch(ui.get_touch()) == format_touch(keys));
		else CHECK(ui.get_table()[0] == 1);
		press(ui, "Delete"); press(ui, "a"); press(ui, "Yes");
		CHECK(RemapProfiles("remap_test.cfg").load().empty());
	}
	std::remove("remap_test.cfg");
}

static void test_fit_and_arrows() {
	TouchSet t; t.dir[0] = DIR_LEFT; t.fit(0); CHECK((t.x[0] == 16) && (t.y[0] == 0));
	t.x[1] = 319; t.y[1] = 239; t.dir[1] = DIR_RIGHT | DIR_DOWN; t.fit(1); CHECK((t.x[1] == 303) && (t.y[1] == 223));
	for(int dir : {1, 2, 4, 8, 5, 6, 9, 10}) {
		Manager::TouchKeys k; k.mode = true; k.set[0] = true; k.x[0] = k.y[0] = 100; k.dir[0] = dir;
		std::set<std::pair<int, int>> yellow;
		k.paint([&](int x, int y, uint16_t c) { if(c == 0xFFE0) yellow.insert({x, y}); });
		CHECK(yellow.count({100 + 16 * dir_x(dir), 100 + 16 * dir_y(dir)}));
	}
}

// The menu put on the mirrored picture, at the DS size and the 3DS size
static void test_overlay() {
	for(int w : {256, 320}) {
		const int h = (w == 256) ? 192 : 240;
		std::vector<uint8_t> picture((size_t)w * h * 2, 0xFF); // White
		MenuOverlay o; o.width = w; o.height = h; o.rgba.assign((size_t)w * h * 4, 0);
		o.rgba[0] = 255; o.rgba[3] = 255; // One opaque red pixel
		const size_t last = o.rgba.size() - 4;
		o.rgba[last + 3] = 128;           // Half transparent black, bottom right
		o.blend(picture.data(), w, h, 0, 0);
		CHECK((picture[0] == 0x00) && (picture[1] == 0xF8));
		CHECK((picture[2] == 0xFF) && (picture[3] == 0xFF)); // Transparent: untouched
		const int end = picture[picture.size() - 2] | (picture.back() << 8);
		CHECK(((end >> 11) >= 14) && ((end >> 11) <= 16));
		o.blend(picture.data(), w, h, 10, -5); // Partly outside: must not write out of bounds
	}
}

// Through the Manager, as with an Android client connected
static void test_assign_and_play() {
	Manager m;
	Config c; c.virtual_mouse = true; c.mouse_toggle_seconds = 0.2f;
	m.set_config(c);
	m.set_slave_pause(true);
	m.start();
	auto hold = [&](bool l3, int dpad, int ms) { for(int t = 0; t < ms; t += 20) { m.set_remote_pad(l3, false, 0, 0, dpad); wait_ms(20); } };
	hold(true, 0, 400); hold(false, 0, 100);
	CHECK(m.get_touch_keys().mode);
	hold(false, DIR_LEFT | DIR_UP, 40); hold(true, DIR_LEFT | DIR_UP, 80); hold(true, DIR_UP, 40); hold(false, 0, 100);
	auto k = m.get_touch_keys();
	CHECK(k.set[0] && (k.dir[0] == (DIR_LEFT | DIR_UP)));
	hold(true, 0, 400); hold(false, 0, 100);
	CHECK(!m.get_touch_keys().mode);
	// One press, released at once: the slide still runs to its end, then lifts
	hold(true, 0, 20); m.set_remote_pad(false, false, 0, 0);
	std::set<std::pair<int, int>> seen;
	int last_x = 999, last_y = 999;
	for(int i = 0; i < 100; i++, wait_ms(5)) {
		const TouchState t = m.get_touch();
		if(!t.pressed) continue;
		CHECK((t.x <= last_x) && (t.y <= last_y));
		last_x = t.x; last_y = t.y;
		seen.insert({t.x, t.y});
	}
	CHECK(seen.size() > 4);
	CHECK((last_x == k.x[0] - 16) && (last_y == k.y[0] - 16));
	CHECK(!m.get_touch().pressed);
	m.stop();
}

// Menus on the mirrored screen: the pointer only shows while in use, and L3 / R3 click without a system mouse
static void test_mirror_pointer() {
	Manager m;
	Config c; c.virtual_mouse = true; c.mouse_toggle_seconds = 0.2f;
	m.set_config(c);
	m.set_slave_pause(true);
	m.set_mirror_host(true);
	m.start();
	auto pad = [&](bool l3, bool r3, int ms) { for(int t = 0; t < ms; t += 20) { m.set_remote_pad(l3, r3, 0, 0); wait_ms(20); } };
	pad(false, false, 100);
	CHECK(!m.get_touch_keys().pointer);
	pad(false, true, 400); pad(false, false, 100); // Hold R3: on
	CHECK(m.get_touch_keys().pointer);
	CHECK(m.take_mirror_clicks().empty()); // Switching on is not a click
	pad(true, false, 60); pad(false, false, 100);
	pad(false, true, 60); pad(false, false, 100);
	const auto clicks = m.take_mirror_clicks();
	CHECK((clicks.size() == 2) && clicks[0].right && (!clicks[1].right));
	pad(false, true, 400); pad(false, false, 100); // Off
	CHECK(!m.get_touch_keys().pointer);
	CHECK(m.take_mirror_clicks().empty());
	pad(true, false, 400); pad(false, false, 100); // Touch key mode on, and off again
	CHECK(m.get_touch_keys().pointer);
	pad(true, false, 400); pad(false, false, 100);
	CHECK(!m.get_touch_keys().pointer);
	m.stop();
}

int main() {
	test_menu();
	test_overlay();
	test_fit_and_arrows();
	test_assign_and_play();
	test_mirror_pointer();
	std::printf("ALL REMAP TESTS PASSED\n");
}
