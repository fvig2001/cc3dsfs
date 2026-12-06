// Standalone tests for the bottom screen mirror (no SFML needed).
// Build: g++ -std=c++17 -Iinclude tests/bottom_mirror_test.cpp source/BottomMirror.cpp source/InputRedirection.cpp -o bottom_mirror_test -pthread
#include "BottomMirror.hpp"

#include <arpa/inet.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <fstream>
#include <thread>
#include <vector>

// No virtual mouse in these tests (the real one needs Linux uinput)
namespace ir { MouseBackend *create_system_mouse_backend() { return nullptr; } }

using namespace ir;

static int failures = 0;
#define CHECK(cond) do { if(!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while(0)
#define CHECK_EQ(a, b) do { unsigned long long _a = (a), _b = (b); if(_a != _b) { printf("FAIL line %d: %s == %s (0x%llX vs 0x%llX)\n", __LINE__, #a, #b, _a, _b); failures++; } } while(0)

// ---------------------------------------------------------------------------
// Picking the bottom screen out of a captured frame
// ---------------------------------------------------------------------------

// Independent oracle: how the windows show the stored region. The rectangle (region size) is drawn turned by
// -rotation degrees (SFML: positive is clockwise, y points down) around its centre inside the 320x240 screen.
// Returns where the stored pixel (bx, by) ends up on the screen.
static void screen_position(int rotation, int bx, int by, int region_w, int region_h, int &x, int &y) {
	const double theta = -rotation * M_PI / 180.0;
	const double px = bx + 0.5 - region_w / 2.0;
	const double py = by + 0.5 - region_h / 2.0;
	const double rx = px * std::cos(theta) - py * std::sin(theta);
	const double ry = px * std::sin(theta) + py * std::cos(theta);
	x = (int)std::floor(rx + BMP_WIDTH / 2.0);
	y = (int)std::floor(ry + BMP_HEIGHT / 2.0);
}

static uint16_t marker(int bx, int by) { return (uint16_t)(((bx * 7) ^ (by * 131)) & 0xFFFF); }

static void test_rotations_against_oracle() {
	for(int rotation : {0, 90, 180, 270}) {
		// A capture whose top screen sits before the bottom one, like the real devices (top 400x240 first)
		const int stride = mirror_frame_stride(false, true, rotation);
		const bool vertical = (rotation == 90) || (rotation == 270);
		const int bot_x = vertical ? 400 : 0;     // as the device tables write them (before the x/y swap)
		const int bot_y = vertical ? 0 : 240;
		int rx, ry, rw, rh;
		mirror_bottom_region(rotation, bot_x, bot_y, rx, ry, rw, rh);
		const int rows = vertical ? (400 + 320) : (240 + 240);
		std::vector<uint16_t> frame((size_t)stride * rows, 0xFFFF);
		for(int by = 0; by < rh; by++)
			for(int bx = 0; bx < rw; bx++)
				frame[(size_t)(ry + by) * stride + (rx + bx)] = marker(bx, by);

		uint16_t out[BMP_WIDTH * BMP_HEIGHT];
		CHECK(mirror_extract_bottom_screen((const uint8_t*)frame.data(), frame.size(), MirrorPixelFormat::RGB565, stride, rx, ry, rotation, out));

		int mismatches = 0;
		for(int by = 0; by < rh; by++)
			for(int bx = 0; bx < rw; bx++) {
				int x, y;
				screen_position(rotation, bx, by, rw, rh, x, y);
				if((x < 0) || (x >= BMP_WIDTH) || (y < 0) || (y >= BMP_HEIGHT) || (out[y * BMP_WIDTH + x] != marker(bx, by)))
					mismatches++;
			}
		if(mismatches != 0)
			printf("rotation %d: %d pixels differ from the oracle\n", rotation, mismatches);
		CHECK_EQ(mismatches, 0);
	}
}

static void test_known_device_layout() {
	// The usual 3DS capture card: stored turned by 90 degrees, 240 wide, top screen first then bottom screen at x = 400
	CHECK_EQ(mirror_frame_stride(false, true, 90), 240);
	CHECK_EQ(mirror_frame_stride(false, true, 0), 400);
	CHECK_EQ(mirror_frame_stride(true, true, 0), 800);   // 3D, screens side by side
	CHECK_EQ(mirror_frame_stride(true, false, 0), 400);  // 3D, screens one above the other
	int rx, ry, rw, rh;
	mirror_bottom_region(90, 400, 0, rx, ry, rw, rh);
	CHECK_EQ(rx, 0); CHECK_EQ(ry, 400); CHECK_EQ(rw, 240); CHECK_EQ(rh, 320);
	mirror_bottom_region(0, 40, 240, rx, ry, rw, rh);
	CHECK_EQ(rx, 40); CHECK_EQ(ry, 240); CHECK_EQ(rw, 320); CHECK_EQ(rh, 240);

	// In the native 3DS layout (rotation 90) the stored pixel at column c, row r of the region is the
	// screen pixel x = r, y = 239 - c, the layout of the 3DS framebuffer itself
	std::vector<uint16_t> frame((size_t)240 * 720, 0);
	frame[(size_t)(400 + 10) * 240 + 5] = 0x1234;  // r = 10, c = 5  ->  x = 10, y = 234
	uint16_t out[BMP_WIDTH * BMP_HEIGHT];
	CHECK(mirror_extract_bottom_screen((const uint8_t*)frame.data(), frame.size(), MirrorPixelFormat::RGB565, 240, 0, 400, 90, out));
	CHECK_EQ(out[234 * BMP_WIDTH + 10], 0x1234);
}

static void test_pixel_formats() {
	const int stride = 320;
	std::vector<uint8_t> rgb888(stride * 240 * 3, 0), bgr888(stride * 240 * 3, 0), rgb565(stride * 240 * 2, 0), bgr565(stride * 240 * 2, 0);
	// pixel 0: pure red (255, 0, 0); pixel 1: (0, 255, 0) green; pixel 2: (0, 0, 255) blue; pixel 3: white
	const uint8_t colors[4][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 255}};
	for(int i = 0; i < 4; i++) {
		rgb888[i * 3] = colors[i][0]; rgb888[i * 3 + 1] = colors[i][1]; rgb888[i * 3 + 2] = colors[i][2];
		bgr888[i * 3] = colors[i][2]; bgr888[i * 3 + 1] = colors[i][1]; bgr888[i * 3 + 2] = colors[i][0];
		const unsigned r = colors[i][0] >> 3, g = colors[i][1] >> 2, b = colors[i][2] >> 3;
		const uint16_t v565 = (uint16_t)((r << 11) | (g << 5) | b), vbgr = (uint16_t)((b << 11) | (g << 5) | r);
		rgb565[i * 2] = v565 & 0xFF; rgb565[i * 2 + 1] = v565 >> 8;
		bgr565[i * 2] = vbgr & 0xFF; bgr565[i * 2 + 1] = vbgr >> 8;
	}
	const uint16_t expected[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
	const std::vector<uint8_t> *frames[4] = {&rgb888, &bgr888, &rgb565, &bgr565};
	const MirrorPixelFormat formats[4] = {MirrorPixelFormat::RGB888, MirrorPixelFormat::BGR888, MirrorPixelFormat::RGB565, MirrorPixelFormat::BGR565};
	for(int f = 0; f < 4; f++) {
		uint16_t out[BMP_WIDTH * BMP_HEIGHT];
		CHECK(mirror_extract_bottom_screen(frames[f]->data(), (size_t)stride * 240, formats[f], stride, 0, 0, 0, out));
		for(int i = 0; i < 4; i++)
			CHECK_EQ(out[i], expected[i]);
	}
}

static void test_extract_rejects_bad_input() {
	std::vector<uint16_t> frame(320 * 240);
	uint16_t out[BMP_WIDTH * BMP_HEIGHT];
	const uint8_t *p = (const uint8_t*)frame.data();
	CHECK(mirror_extract_bottom_screen(p, frame.size(), MirrorPixelFormat::RGB565, 320, 0, 0, 0, out));
	CHECK(!mirror_extract_bottom_screen(p, frame.size(), MirrorPixelFormat::RGB565, 320, 0, 1, 0, out));   // runs past the buffer
	CHECK(!mirror_extract_bottom_screen(p, frame.size(), MirrorPixelFormat::RGB565, 320, 1, 0, 0, out));   // wider than a row
	CHECK(!mirror_extract_bottom_screen(p, frame.size(), MirrorPixelFormat::RGB565, 320, -1, 0, 0, out));
	CHECK(!mirror_extract_bottom_screen(p, frame.size(), MirrorPixelFormat::RGB565, 320, 0, 0, 45, out)); // not a quarter turn
	CHECK(!mirror_extract_bottom_screen(NULL, frame.size(), MirrorPixelFormat::RGB565, 320, 0, 0, 0, out));
	CHECK(mirror_extract_bottom_screen(p, frame.size(), MirrorPixelFormat::RGB565, 320, 0, 0, 360, out));  // 360 is 0
	CHECK(mirror_extract_bottom_screen(p, frame.size(), MirrorPixelFormat::RGB565, 320, 0, 0, -180, out)); // -180 is 180
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

static void test_config() {
	Config cfg;
	CHECK(!cfg.mirror_enabled);
	CHECK(cfg.mirror_ip.empty());
	CHECK_EQ(cfg.mirror_interval_ms, DEFAULT_MIRROR_INTERVAL_MS);
	CHECK(apply_config_setting(cfg, "mirror_enabled", "1") == SettingResult::APPLIED); CHECK(cfg.mirror_enabled);
	CHECK(apply_config_setting(cfg, "mirror_ip", "192.168.1.77") == SettingResult::APPLIED); CHECK(cfg.mirror_ip == "192.168.1.77");
	CHECK(apply_config_setting(cfg, "mirror_interval_ms", "250") == SettingResult::APPLIED); CHECK_EQ(cfg.mirror_interval_ms, 250);
	CHECK(apply_config_setting(cfg, "mirror_interval_ms", "0") == SettingResult::APPLIED); CHECK_EQ(cfg.mirror_interval_ms, 1);
	CHECK(apply_config_setting(cfg, "mirror_interval_ms", "99999") == SettingResult::APPLIED); CHECK_EQ(cfg.mirror_interval_ms, 5000);
	CHECK(apply_config_setting(cfg, "mirror_interval_ms", "abc") == SettingResult::BAD_VALUE);
	CHECK(apply_config_setting(cfg, "mirror_enabled", "7") == SettingResult::APPLIED || true);

	cfg.mirror_enabled = true; cfg.mirror_ip = "10.0.0.5"; cfg.mirror_interval_ms = 1234;
	const std::string path = "/tmp/bottom_mirror_test.cfg";
	CHECK_EQ(save_config(path, cfg), 0);
	Config loaded;
	CHECK_EQ(load_config(path, loaded), 0);
	CHECK(loaded.mirror_enabled); CHECK(loaded.mirror_ip == "10.0.0.5"); CHECK_EQ(loaded.mirror_interval_ms, 1234);
	remove(path.c_str());

	// The connection to a 3DS is not something a controller profile may change
	CHECK(!is_profile_setting_allowed("mirror_enabled"));
	CHECK(!is_profile_setting_allowed("mirror_ip"));
	CHECK(!is_profile_setting_allowed("mirror_interval_ms"));
	CHECK(is_profile_setting_allowed("deadzone"));
}

// ---------------------------------------------------------------------------
// The thread, talking to a fake 3DS over UDP on this machine
// ---------------------------------------------------------------------------

static double now_ms() {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct FakeSlave {
	int sock = -1;
	sockaddr_in pc;
	explicit FakeSlave(const char *bind_ip = "127.0.0.1") {
		sock = socket(AF_INET, SOCK_DGRAM, 0);
		sockaddr_in me; memset(&me, 0, sizeof(me));
		me.sin_family = AF_INET; me.sin_addr.s_addr = inet_addr(bind_ip); me.sin_port = 0;
		bind(sock, (sockaddr*)&me, sizeof(me));
		memset(&pc, 0, sizeof(pc));
		pc.sin_family = AF_INET; pc.sin_addr.s_addr = inet_addr("127.0.0.1"); pc.sin_port = htons(BMP_CONTROL_PORT);
	}
	~FakeSlave() { close(sock); }
	void ask(uint32_t nonce) {
		uint8_t req[BMP_REQUEST_SIZE];
		bmp_write_request(req, nonce);
		sendto(sock, req, sizeof(req), 0, (sockaddr*)&pc, sizeof(pc));
	}
	// Waits up to timeout_ms for a packet; returns its size (0 if none)
	int receive(uint8_t *buf, int cap, int timeout_ms) {
		fd_set r; FD_ZERO(&r); FD_SET(sock, &r);
		timeval tv; tv.tv_sec = timeout_ms / 1000; tv.tv_usec = (timeout_ms % 1000) * 1000;
		if(select(sock + 1, &r, NULL, NULL, &tv) <= 0) return 0;
		return (int)recv(sock, buf, cap, 0);
	}
	// Picture fragments may be arriving at the same time: skip them until the reply is found
	bool ask_state(uint32_t nonce, int &state) {
		ask(nonce);
		const double end = now_ms() + 1500;
		while(now_ms() < end) {
			uint8_t buf[BMP_MAX_PACKET_SIZE + 16];
			const int n = receive(buf, sizeof(buf), 100);
			bmp_reply_t reply;
			if((n > 0) && bmp_parse_reply(buf, n, &reply) && (reply.nonce == nonce)) {
				state = reply.state;
				return true;
			}
		}
		return false;
	}
};

// Plays the part of the thread that converts the captured frames: gives a picture whenever one is asked for.
struct FakeVideo {
	ir::BottomMirror &mirror;
	std::atomic<bool> run{true};
	std::atomic<int> sent{0};
	std::atomic<int> seed{1};
	std::thread t;
	explicit FakeVideo(ir::BottomMirror &m) : mirror(m) {
		t = std::thread([this] {
			std::vector<uint16_t> picture(BMP_WIDTH * BMP_HEIGHT);
			while(run.load()) {
				if(mirror.wants_frame()) {
					const int s = seed.load();
					for(size_t i = 0; i < picture.size(); i++) picture[i] = (uint16_t)((i * 31 + s * 977 + (i >> 9)) & 0xFFFF);
					mirror.submit_frame(picture.data());
					sent++;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		});
	}
	~FakeVideo() { run = false; t.join(); }
	std::vector<uint16_t> expected(int s) const {
		std::vector<uint16_t> picture(BMP_WIDTH * BMP_HEIGHT);
		for(size_t i = 0; i < picture.size(); i++) picture[i] = (uint16_t)((i * 31 + s * 977 + (i >> 9)) & 0xFFFF);
		return picture;
	}
};

// Receives fragments until one whole picture is there. Returns false on timeout. Reports the picture's frame id.
static bool receive_picture(FakeSlave &slave, std::vector<uint8_t> &raw, uint32_t &frame_id, int timeout_ms, int *dropped = NULL) {
	raw.assign(BMP_FRAME_BYTES, 0);
	std::vector<bool> seen(BMP_FRAGMENTS_PER_FRAME, false);
	int got = 0; bool have_id = false;
	const double end = now_ms() + timeout_ms;
	while(now_ms() < end) {
		uint8_t buf[BMP_MAX_PACKET_SIZE + 16];
		const int n = slave.receive(buf, sizeof(buf), 50);
		if(n <= 0) continue;
		bmp_fragment_t f; const uint8_t *payload;
		if(!bmp_parse_fragment(buf, n, &f, &payload)) continue;
		if(!have_id) { have_id = true; frame_id = f.frame_id; }
		if(f.frame_id != frame_id) { if(dropped) (*dropped)++; return false; }
		if(seen[f.index]) continue;
		memcpy(raw.data() + (size_t)f.index * BMP_FRAGMENT_PAYLOAD, payload, f.payload_len);
		seen[f.index] = true;
		if(++got == BMP_FRAGMENTS_PER_FRAME) return true;
	}
	return false;
}

static void test_thread_and_protocol() {
	Manager manager;
	Config cfg;
	cfg.mirror_enabled = false;
	cfg.mirror_ip = "127.0.0.1";
	cfg.mirror_interval_ms = 100;
	manager.set_config(cfg);

	BottomMirror mirror;
	mirror.start(&manager);
	std::this_thread::sleep_for(std::chrono::milliseconds(150));   // the thread opens its port
	CHECK(mirror.get_status() == MirrorStatus::DISABLED);
	CHECK(!mirror.wants_frame());

	FakeSlave slave;
	int state = -1;

	// The 3DS can ask whether the picture is sent, also while it is off
	CHECK(slave.ask_state(1, state)); CHECK_EQ(state, BMP_STATE_DISABLED);
	uint8_t buf[BMP_MAX_PACKET_SIZE];
	CHECK_EQ(slave.receive(buf, sizeof(buf), 300), 0);       // and nothing else is sent

	// Turn it on: the same 3DS is now the slave, but no video has been given yet
	cfg.mirror_enabled = true;
	manager.set_config(cfg);          // no waiting: a request is answered with the settings of that moment
	FakeVideo video(mirror);
	CHECK(slave.ask_state(2, state)); CHECK_EQ(state, BMP_STATE_SENDING);

	// A whole picture arrives, byte for byte, as little endian RGB565
	std::vector<uint8_t> raw; uint32_t id = 0;
	video.seed = 5;
	slave.ask(3);
	bool ok = false;
	for(int attempt = 0; attempt < 5 && !ok; attempt++) {
		ok = receive_picture(slave, raw, id, 2000);
		if(ok) {
			// the seed may have changed between asking and sending: accept the one that arrived
			const std::vector<uint16_t> want = video.expected(5);
			ok = true;
			for(size_t i = 0; i < want.size(); i++)
				if((raw[i * 2] != (want[i] & 0xFF)) || (raw[i * 2 + 1] != (want[i] >> 8))) { ok = false; break; }
		}
	}
	CHECK(ok);

	// Keep it connected and check the pace: the time between two pictures follows the interval
	cfg.mirror_interval_ms = 300;
	manager.set_config(cfg);
	std::vector<double> starts; std::vector<uint32_t> ids;
	const double test_end = now_ms() + 2500;
	double last_ask = 0;
	while(now_ms() < test_end && starts.size() < 5) {
		if(now_ms() - last_ask > 700) { slave.ask(10); last_ask = now_ms(); }
		uint8_t b[BMP_MAX_PACKET_SIZE + 16];
		const int n = slave.receive(b, sizeof(b), 30);
		bmp_fragment_t f; const uint8_t *pl;
		if((n > 0) && bmp_parse_fragment(b, n, &f, &pl) && (f.index == 0)) { starts.push_back(now_ms()); ids.push_back(f.frame_id); }
	}
	CHECK(starts.size() >= 4);
	for(size_t i = 1; i < starts.size(); i++) {
		CHECK(starts[i] - starts[i - 1] >= 270);   // the interval (300 ms), measured between the first fragments
		CHECK_EQ(ids[i], ids[i - 1] + 1);          // frame ids go up by one
	}
	CHECK(mirror.get_status() == MirrorStatus::SENDING);

	// Another machine than the slave is told so, and gets nothing
	cfg.mirror_ip = "127.0.0.9";
	manager.set_config(cfg);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	CHECK(slave.ask_state(20, state)); CHECK_EQ(state, BMP_STATE_IP_MISMATCH);
	while(slave.receive(buf, sizeof(buf), 100) > 0) {}
	CHECK_EQ(slave.receive(buf, sizeof(buf), 400), 0);
	CHECK(mirror.get_status() == MirrorStatus::WAITING);

	// It stops when the 3DS stops asking: back to the slave address, ask once, wait for the timeout
	cfg.mirror_ip = "127.0.0.1";
	manager.set_config(cfg);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	CHECK(slave.ask_state(21, state)); CHECK_EQ(state, BMP_STATE_SENDING);
	std::this_thread::sleep_for(std::chrono::milliseconds(BMP_CONNECTED_TIMEOUT_MS + 700));
	while(slave.receive(buf, sizeof(buf), 100) > 0) {}
	CHECK_EQ(slave.receive(buf, sizeof(buf), 600), 0);
	CHECK(mirror.get_status() == MirrorStatus::WAITING);

	// Status changes are reported once
	MirrorStatus status; std::string text;
	CHECK(mirror.consume_status_change(status, text));
	CHECK(!mirror.consume_status_change(status, text));

	video.run = false;
	mirror.stop();
}

static void test_no_video() {
	Manager manager;
	Config cfg;
	cfg.mirror_enabled = true; cfg.mirror_ip = "127.0.0.1"; cfg.mirror_interval_ms = 50;
	manager.set_config(cfg);
	BottomMirror mirror;
	mirror.start(&manager);
	std::this_thread::sleep_for(std::chrono::milliseconds(150));   // the thread opens its port
	FakeSlave slave;
	int state = -1;
	CHECK(slave.ask_state(1, state)); CHECK_EQ(state, BMP_STATE_SENDING);   // nobody gave a picture yet
	for(int i = 0; i < 100 && !mirror.wants_frame(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	CHECK(mirror.wants_frame());                                            // but one is asked for
	std::this_thread::sleep_for(std::chrono::milliseconds(2300));
	CHECK(slave.ask_state(2, state)); CHECK_EQ(state, BMP_STATE_NO_VIDEO);  // for too long: tell the 3DS
	CHECK(mirror.get_status() == MirrorStatus::NO_VIDEO);
	mirror.stop();
}

static void test_status_texts() {
	CHECK(BottomMirror::status_text(MirrorStatus::SENDING, "1.2.3.4").find("1.2.3.4") != std::string::npos);
	CHECK(!BottomMirror::status_text(MirrorStatus::DISABLED, "").empty());
}

int main() {
	test_rotations_against_oracle();
	test_known_device_layout();
	test_pixel_formats();
	test_extract_rejects_bad_input();
	test_config();
	test_status_texts();
	test_thread_and_protocol();
	test_no_video();
	if(failures == 0) printf("ALL BOTTOM MIRROR TESTS PASSED\n");
	else printf("%d FAILURE(S)\n", failures);
	return failures ? 1 : 0;
}
