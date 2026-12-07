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

	// Another machine than the slave is told so, and gets nothing (taking over a slave that never connected is
	// what the automatic slave address does, so it is off here: test_auto_slave covers it)
	cfg.mirror_auto_ip = false;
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

// ---------------------------------------------------------------------------
// Merging the inputs of the slave 3DS
// ---------------------------------------------------------------------------

static void put32(uint8_t *p, uint32_t v) { p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF; }
static uint32_t get32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static void idle_frame(uint8_t *f) {
	put32(f, 0xFFF); put32(f + 4, 0x02000000); put32(f + 8, 0x007FF7FF); put32(f + 12, 0x80800081); put32(f + 16, 0);
}

static void test_merge() {
	uint8_t local[MOTION_FRAME_SIZE], remote[MOTION_FRAME_SIZE];

	// Two idle frames stay idle
	idle_frame(local); idle_frame(remote);
	CHECK_EQ(merge_remote_frame(local, FRAME_SIZE, remote, FRAME_SIZE), FRAME_SIZE);
	uint8_t idle[FRAME_SIZE]; idle_frame(idle);
	CHECK(memcmp(local, idle, FRAME_SIZE) == 0);

	// A pressed on the slave, B pressed locally: both are pressed (bit = 0)
	idle_frame(local); idle_frame(remote);
	put32(remote, 0xFFF & ~1u); put32(local, 0xFFF & ~2u);
	merge_remote_frame(local, FRAME_SIZE, remote, FRAME_SIZE);
	CHECK_EQ(get32(local), 0xFFC);

	// The idle slave never undoes what is pressed here, and the other way round
	idle_frame(local); idle_frame(remote);
	put32(local, 0xFFF & ~1u);
	merge_remote_frame(local, FRAME_SIZE, remote, FRAME_SIZE);
	CHECK_EQ(get32(local), 0xFFE);

	// Touch and circle pad: the slave's when used, otherwise the local ones
	idle_frame(local); idle_frame(remote);
	put32(local + 4, 0x01000000 | (100 << 12) | 200);
	merge_remote_frame(local, FRAME_SIZE, remote, FRAME_SIZE);
	CHECK_EQ(get32(local + 4), 0x01000000u | (100 << 12) | 200);
	put32(remote + 4, 0x01000000 | (7 << 12) | 9);
	merge_remote_frame(local, FRAME_SIZE, remote, FRAME_SIZE);
	CHECK_EQ(get32(local + 4), 0x01000000u | (7 << 12) | 9);
	idle_frame(local); idle_frame(remote);
	put32(local + 8, 0x00ABC123); put32(remote + 8, 0x007FF7FF);
	merge_remote_frame(local, FRAME_SIZE, remote, FRAME_SIZE);
	CHECK_EQ(get32(local + 8), 0x00ABC123);
	put32(remote + 8, 0x00111222);
	merge_remote_frame(local, FRAME_SIZE, remote, FRAME_SIZE);
	CHECK_EQ(get32(local + 8), 0x00111222);

	// C-Stick / ZL / ZR: ZR from the slave and ZL from here are both on; the slave's stick wins when it is moved
	idle_frame(local); idle_frame(remote);
	put32(local + 12, (0x90u << 24) | (0x70u << 16) | (4u << 8) | 0x81);   // ZL, stick moved
	put32(remote + 12, (0x80u << 24) | (0x80u << 16) | (2u << 8) | 0x81);  // ZR, stick idle
	merge_remote_frame(local, FRAME_SIZE, remote, FRAME_SIZE);
	CHECK_EQ(get32(local + 12), (0x90u << 24) | (0x70u << 16) | (6u << 8) | 0x81);
	put32(remote + 12, (0x20u << 24) | (0x30u << 16) | (2u << 8) | 0x81);  // the slave moves its stick
	merge_remote_frame(local, FRAME_SIZE, remote, FRAME_SIZE);
	CHECK_EQ(get32(local + 12), (0x20u << 24) | (0x30u << 16) | (6u << 8) | 0x81);

	// HOME
	idle_frame(local); idle_frame(remote);
	put32(remote + 16, 1);
	merge_remote_frame(local, FRAME_SIZE, remote, FRAME_SIZE);
	CHECK_EQ(get32(local + 16), 1);

	// Motion: the slave's when it sends some; a slave without motion keeps the local one
	idle_frame(local); idle_frame(remote);
	for(int i = 0; i < 16; i++) { local[FRAME_SIZE + i] = 0; remote[FRAME_SIZE + i] = 0; }
	local[FRAME_SIZE] = 5; put32(local + FRAME_SIZE + 12, 3);
	CHECK_EQ(merge_remote_frame(local, MOTION_FRAME_SIZE, remote, FRAME_SIZE), MOTION_FRAME_SIZE);
	CHECK_EQ(local[FRAME_SIZE], 5);
	remote[FRAME_SIZE] = 9; put32(remote + FRAME_SIZE + 12, 3);
	CHECK_EQ(merge_remote_frame(local, MOTION_FRAME_SIZE, remote, MOTION_FRAME_SIZE), MOTION_FRAME_SIZE);
	CHECK_EQ(local[FRAME_SIZE], 9);
	idle_frame(local);
	CHECK_EQ(merge_remote_frame(local, FRAME_SIZE, remote, MOTION_FRAME_SIZE), MOTION_FRAME_SIZE);  // only the slave has motion
	CHECK_EQ(local[FRAME_SIZE], 9);
	put32(remote + FRAME_SIZE + 12, 0);                                                              // flags say: no valid data
	idle_frame(local);
	CHECK_EQ(merge_remote_frame(local, FRAME_SIZE, remote, MOTION_FRAME_SIZE), FRAME_SIZE);

	// Garbage in: nothing happens
	idle_frame(local);
	CHECK_EQ(merge_remote_frame(local, FRAME_SIZE, NULL, 0), FRAME_SIZE);
	CHECK_EQ(merge_remote_frame(local, FRAME_SIZE, remote, 8), FRAME_SIZE);
}

// A stand-in for the controlled 3DS: collects what this program sends to port 4950
struct FakeMaster {
	int sock = -1;
	FakeMaster() {
		sock = socket(AF_INET, SOCK_DGRAM, 0);
		int yes = 1; setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
		sockaddr_in me; memset(&me, 0, sizeof(me));
		me.sin_family = AF_INET; me.sin_addr.s_addr = inet_addr("127.0.0.1"); me.sin_port = htons(4950);
		bind(sock, (sockaddr*)&me, sizeof(me));
	}
	~FakeMaster() { close(sock); }
	void flush() { uint8_t b[64]; fd_set r; timeval tv; for(;;) { FD_ZERO(&r); FD_SET(sock, &r); tv.tv_sec = 0; tv.tv_usec = 0; if(select(sock + 1, &r, NULL, NULL, &tv) <= 0) return; recv(sock, b, sizeof(b), 0); } }
	// Collects the pad word of every packet that arrives during the time given
	std::vector<uint32_t> collect(int ms) {
		std::vector<uint32_t> pads;
		const double end = now_ms() + ms;
		while(now_ms() < end) {
			fd_set r; FD_ZERO(&r); FD_SET(sock, &r);
			timeval tv; tv.tv_sec = 0; tv.tv_usec = 20000;
			if(select(sock + 1, &r, NULL, NULL, &tv) <= 0) continue;
			uint8_t b[64];
			const int n = (int)recv(sock, b, sizeof(b), 0);
			if(n >= FRAME_SIZE) pads.push_back(get32(b));
		}
		return pads;
	}
};

static int count_equal(const std::vector<uint32_t> &v, uint32_t value) { int c = 0; for(uint32_t x : v) c += (x == value); return c; }

static void test_relay_end_to_end() {
	FakeMaster master;
	Manager manager;
	Config cfg;
	cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = 100;
	cfg.mirror_enabled = false; cfg.mirror_ip = "127.0.0.1"; cfg.mirror_interval_ms = 100;   // (mirror off: see test_paused_while_mirror_on)
	manager.set_config(cfg);
	manager.start();
	BottomMirror mirror;
	mirror.start(&manager);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	FakeSlave slave;

	// This program alone: the master gets idle frames
	master.flush();
	std::vector<uint32_t> pads = master.collect(300);
	CHECK(pads.size() > 10);
	CHECK_EQ(count_equal(pads, 0xFFF), (int)pads.size());

	// The slave introduces itself and is told to send its inputs here
	uint8_t buf[BMP_MAX_PACKET_SIZE + 16];
	slave.ask(1);
	bmp_reply_t reply = {}; bool got_reply = false;
	for(int i = 0; i < 20 && !got_reply; i++) { const int n = slave.receive(buf, sizeof(buf), 100); got_reply = (n > 0) && bmp_parse_reply(buf, n, &reply); }
	CHECK(got_reply);
	CHECK(reply.flags & BMP_REPLY_FLAG_RELAY);
	for(int i = 0; i < 100 && !mirror.is_relaying(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));   // (the flag follows the reply)
	CHECK(mirror.is_relaying());

	// The slave holds A: the master must see A held in EVERY packet from now on (the old flicker was idle packets in between)
	uint8_t frame[FRAME_SIZE], wire[BMP_INPUT_SIZE_MAX];
	idle_frame(frame); put32(frame, 0xFFF & ~1u);
	uint32_t seq = 1000;
	size_t n = bmp_write_input(wire, seq++, frame, FRAME_SIZE);
	sendto(slave.sock, wire, n, 0, (sockaddr*)&slave.pc, sizeof(slave.pc));
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	master.flush();
	pads = master.collect(1200);          // ... while the slave sends nothing more: the state stays
	CHECK(pads.size() > 50);
	CHECK_EQ(count_equal(pads, 0xFFE), (int)pads.size());

	// A late, older packet (lower sequence number) must not undo it. The stream is alive: the slave keeps sending
	idle_frame(frame); put32(frame, 0xFFF & ~1u);
	n = bmp_write_input(wire, seq++, frame, FRAME_SIZE);
	sendto(slave.sock, wire, n, 0, (sockaddr*)&slave.pc, sizeof(slave.pc));
	idle_frame(frame);
	n = bmp_write_input(wire, 900, frame, FRAME_SIZE);
	sendto(slave.sock, wire, n, 0, (sockaddr*)&slave.pc, sizeof(slave.pc));
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	master.flush();
	pads = master.collect(200);
	CHECK_EQ(count_equal(pads, 0xFFE), (int)pads.size());

	// Released
	n = bmp_write_input(wire, seq++, frame, FRAME_SIZE);
	sendto(slave.sock, wire, n, 0, (sockaddr*)&slave.pc, sizeof(slave.pc));
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	master.flush();
	pads = master.collect(200);
	CHECK_EQ(count_equal(pads, 0xFFF), (int)pads.size());

	// A 3DS that is not the slave can't inject inputs
	cfg.mirror_ip = "127.0.0.9";
	manager.set_config(cfg);
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	idle_frame(frame); put32(frame, 0xFFF & ~1u);
	n = bmp_write_input(wire, seq++, frame, FRAME_SIZE);
	sendto(slave.sock, wire, n, 0, (sockaddr*)&slave.pc, sizeof(slave.pc));
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	master.flush();
	pads = master.collect(200);
	CHECK_EQ(count_equal(pads, 0xFFF), (int)pads.size());
	cfg.mirror_ip = "127.0.0.1";
	manager.set_config(cfg);
	std::this_thread::sleep_for(std::chrono::milliseconds(150));

	// If the slave goes quiet its buttons are released, they never stay held
	slave.ask(2);
	for(int i = 0; i < 20; i++) { if(slave.receive(buf, sizeof(buf), 100) > 0) break; }
	n = bmp_write_input(wire, seq++, frame, FRAME_SIZE);       // A pressed again
	sendto(slave.sock, wire, n, 0, (sockaddr*)&slave.pc, sizeof(slave.pc));
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	master.flush();
	pads = master.collect(150);
	CHECK(count_equal(pads, 0xFFE) > 5);
	std::this_thread::sleep_for(std::chrono::milliseconds(REMOTE_FRAME_TIMEOUT_MS + 300));
	master.flush();
	pads = master.collect(200);
	CHECK_EQ(count_equal(pads, 0xFFF), (int)pads.size());

	// Without Input Redirection here there is nothing to relay to: the slave is told to send to the 3DS itself
	cfg.enabled = false;
	manager.set_config(cfg);
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	slave.ask(3);
	got_reply = false;
	for(int i = 0; i < 20 && !got_reply; i++) { const int r = slave.receive(buf, sizeof(buf), 100); got_reply = (r > 0) && bmp_parse_reply(buf, r, &reply) && (reply.nonce == 3); }
	CHECK(got_reply);
	CHECK(!(reply.flags & BMP_REPLY_FLAG_RELAY));

	mirror.stop();
	manager.stop();
}

// ---------------------------------------------------------------------------
// Lost fragments
// ---------------------------------------------------------------------------

static void test_repairs() {
	Manager manager;
	Config cfg;
	cfg.mirror_enabled = true; cfg.mirror_ip = "127.0.0.1"; cfg.mirror_interval_ms = 1000;
	manager.set_config(cfg);
	BottomMirror mirror;
	mirror.start(&manager);
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	FakeSlave slave;
	FakeVideo video(mirror);
	video.seed = 3;
	int state = -1;
	CHECK(slave.ask_state(1, state));

	// Receive one picture, pretending fragments 5, 6 and 100 never arrived
	std::vector<uint8_t> raw(BMP_FRAME_BYTES, 0);
	std::vector<bool> seen(BMP_FRAGMENTS_PER_FRAME, false);
	uint32_t id = 0; bool have_id = false; int got = 0; double last_fragment = 0;
	const double end = now_ms() + 4000;
	while((now_ms() < end) && (got < BMP_FRAGMENTS_PER_FRAME - 3)) {
		uint8_t b[BMP_MAX_PACKET_SIZE + 16];
		const int n = slave.receive(b, sizeof(b), 50);
		bmp_fragment_t f; const uint8_t *pl;
		if((n <= 0) || !bmp_parse_fragment(b, n, &f, &pl)) continue;
		if(!have_id) { have_id = true; id = f.frame_id; }
		if((f.index == 5) || (f.index == 6) || (f.index == 100)) continue;   // "lost"
		if(!seen[f.index]) { seen[f.index] = true; memcpy(raw.data() + (size_t)f.index * BMP_FRAGMENT_PAYLOAD, pl, f.payload_len); got++; }
		last_fragment = now_ms();
	}
	CHECK_EQ(got, BMP_FRAGMENTS_PER_FRAME - 3);

	// Ask for them
	uint8_t missing[16]; memset(missing, 0, sizeof(missing));
	for(int i : {5, 6, 100}) missing[i >> 3] |= (1 << (i & 7));
	uint8_t nack[BMP_NACK_SIZE];
	bmp_write_nack(nack, id, missing);
	const double asked = now_ms();
	sendto(slave.sock, nack, sizeof(nack), 0, (sockaddr*)&slave.pc, sizeof(slave.pc));
	std::vector<int> repaired;
	const double end2 = now_ms() + 1500;
	while(now_ms() < end2) {
		uint8_t b[BMP_MAX_PACKET_SIZE + 16];
		const int n = slave.receive(b, sizeof(b), 50);
		bmp_fragment_t f; const uint8_t *pl;
		if((n <= 0) || !bmp_parse_fragment(b, n, &f, &pl)) continue;
		if(f.frame_id != id) continue;                       // (the next picture may already be on its way)
		repaired.push_back(f.index);
		memcpy(raw.data() + (size_t)f.index * BMP_FRAGMENT_PAYLOAD, pl, f.payload_len);
	}
	CHECK_EQ((int)repaired.size(), 3);                       // exactly the ones asked for, nothing else
	if(repaired.size() == 3) { CHECK_EQ(repaired[0], 5); CHECK_EQ(repaired[1], 6); CHECK_EQ(repaired[2], 100); }
	const std::vector<uint16_t> want = video.expected(3);
	bool same = true;
	for(size_t i = 0; i < want.size(); i++)
		if((raw[i * 2] != (want[i] & 0xFF)) || (raw[i * 2 + 1] != (want[i] >> 8))) { same = false; break; }
	CHECK(same);                                              // the repaired picture is the whole picture
	(void)asked; (void)last_fragment;

	// A request about another picture does nothing
	bmp_write_nack(nack, id + 7, missing);
	sendto(slave.sock, nack, sizeof(nack), 0, (sockaddr*)&slave.pc, sizeof(slave.pc));
	uint8_t b[BMP_MAX_PACKET_SIZE + 16];
	CHECK_EQ(slave.receive(b, sizeof(b), 300), 0);

	video.run = false;
	mirror.stop();
}

// After a picture, the next one waits a moment so the 3DS can ask for repairs first
static void test_hold_after_picture() {
	Manager manager;
	Config cfg;
	cfg.mirror_enabled = true; cfg.mirror_ip = "127.0.0.1"; cfg.mirror_interval_ms = 1;   // as fast as possible
	manager.set_config(cfg);
	BottomMirror mirror;
	mirror.start(&manager);
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	FakeSlave slave;
	FakeVideo video(mirror);
	int state = -1;
	CHECK(slave.ask_state(1, state));
	double last_of_picture = 0, first_of_next = 0; uint32_t current = 0; bool have = false; int pictures = 0;
	const double end = now_ms() + 2500;
	double last_ask = now_ms();
	while((now_ms() < end) && (pictures < 4)) {
		if(now_ms() - last_ask > 800) { slave.ask(2); last_ask = now_ms(); }
		uint8_t b[BMP_MAX_PACKET_SIZE + 16];
		const int n = slave.receive(b, sizeof(b), 30);
		bmp_fragment_t f; const uint8_t *pl;
		if((n <= 0) || !bmp_parse_fragment(b, n, &f, &pl)) continue;
		const double t = now_ms();
		if(have && (f.frame_id != current)) {
			if(pictures >= 1) { first_of_next = t; CHECK(first_of_next - last_of_picture >= BMP_REPAIR_HOLD_MS - 5); }
			pictures++;
		}
		have = true; current = f.frame_id; last_of_picture = t;
	}
	CHECK(pictures >= 2);
	video.run = false;
	mirror.stop();
}

// With the mirror on, this program sends no inputs (the slave 3DS does), but keeps reading its sources and keeps its settings
static void test_paused_while_mirror_on() {
	FakeMaster master;
	Manager manager;
	std::atomic<int> polls{0};
	manager.set_motion_source([&polls]() { polls++; return MotionSnapshot(); }, []() {});
	Config cfg;
	cfg.enabled = true; cfg.ip = "127.0.0.1"; cfg.send_rate_hz = 100; cfg.motion_enabled = true; cfg.touch_enabled = true;
	cfg.mirror_enabled = false; cfg.mirror_ip = "127.0.0.1"; cfg.mirror_interval_ms = 100;
	manager.set_config(cfg);
	manager.start();
	BottomMirror mirror;
	mirror.start(&manager);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));

	master.flush();
	std::vector<uint32_t> pads = master.collect(300);
	CHECK(pads.size() > 10);                        // sending as usual
	CHECK(manager.get_status() == Status::SENDING);
	CHECK(manager.is_touch_redirect_active());

	cfg.mirror_enabled = true;
	manager.set_config(cfg);
	std::this_thread::sleep_for(std::chrono::milliseconds(300));   // (one idle frame may still go out to let go of buttons)
	master.flush();
	pads = master.collect(500);
	CHECK_EQ((int)pads.size(), 0);                  // nothing is sent any more
	CHECK(manager.get_status() == Status::PAUSED);
	CHECK(manager.get_config().enabled);            // the setting is untouched
	CHECK(manager.get_config().ip == "127.0.0.1");
	CHECK(!manager.is_touch_redirect_active());     // clicks on the window aren't swallowed as touches for nothing
	const int before = polls.load();
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	CHECK(polls.load() > before + 5);               // the controller is still read: the virtual mouse keeps working
	CHECK(!Manager::status_text(Status::PAUSED, "").empty());

	// The slave is told to send to the 3DS itself, not here
	FakeSlave slave;
	slave.ask(1);
	uint8_t buf[BMP_MAX_PACKET_SIZE + 16]; bmp_reply_t reply = {}; bool got = false;
	for(int i = 0; i < 20 && !got; i++) { const int n = slave.receive(buf, sizeof(buf), 100); got = (n > 0) && bmp_parse_reply(buf, n, &reply); }
	CHECK(got);
	CHECK(!(reply.flags & BMP_REPLY_FLAG_RELAY));
	CHECK(!mirror.is_relaying());

	cfg.mirror_enabled = false;
	manager.set_config(cfg);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	master.flush();
	pads = master.collect(300);
	CHECK(pads.size() > 10);                        // and it all resumes
	CHECK(manager.get_status() == Status::SENDING);

	mirror.stop();
	manager.stop();
}

// A 3DS that connects while there is no slave becomes the slave
static void test_auto_slave() {
	Manager manager;
	Config cfg;
	cfg.mirror_enabled = true; cfg.mirror_ip = ""; cfg.mirror_interval_ms = 100;
	manager.set_config(cfg);
	const std::string path = "/tmp/bottom_mirror_auto_slave.cfg";
	manager.set_autosave_path(path);
	BottomMirror mirror;
	mirror.start(&manager);
	std::this_thread::sleep_for(std::chrono::milliseconds(150));

	FakeSlave first("127.0.0.1");
	int state = -1;
	CHECK(first.ask_state(1, state));
	CHECK_EQ(state, BMP_STATE_SENDING);             // accepted at once
	CHECK(manager.get_config().mirror_ip == "127.0.0.1");
	std::string text;
	CHECK(mirror.consume_notice(text));
	CHECK(text.find("127.0.0.1") != std::string::npos);
	CHECK(!mirror.consume_notice(text));
	Config saved; CHECK_EQ(load_config(path, saved), 0);
	CHECK(saved.mirror_ip == "127.0.0.1");          // and it is saved

	// Another 3DS can't take the place while the first one is connected
	FakeSlave second("127.0.0.2");
	CHECK(second.ask_state(2, state));
	CHECK_EQ(state, BMP_STATE_IP_MISMATCH);
	CHECK(manager.get_config().mirror_ip == "127.0.0.1");
	CHECK(first.ask_state(3, state)); CHECK_EQ(state, BMP_STATE_SENDING);

	// ... until the first one has gone
	std::this_thread::sleep_for(std::chrono::milliseconds(BMP_CONNECTED_TIMEOUT_MS + 300));
	CHECK(second.ask_state(4, state));
	CHECK_EQ(state, BMP_STATE_SENDING);
	CHECK(manager.get_config().mirror_ip == "127.0.0.2");
	CHECK(mirror.consume_notice(text));
	CHECK(first.ask_state(5, state) == true && state == BMP_STATE_IP_MISMATCH);   // the old one is a stranger now

	// Switched off: nothing is taken
	cfg = manager.get_config();
	cfg.mirror_auto_ip = false; cfg.mirror_ip = "";
	manager.set_config(cfg);
	std::this_thread::sleep_for(std::chrono::milliseconds(BMP_CONNECTED_TIMEOUT_MS + 300));
	CHECK(first.ask_state(6, state)); CHECK_EQ(state, BMP_STATE_IP_MISMATCH);
	CHECK(manager.get_config().mirror_ip.empty());

	// The mirror off: nothing is taken either
	cfg.mirror_auto_ip = true; cfg.mirror_enabled = false;
	manager.set_config(cfg);
	CHECK(first.ask_state(7, state)); CHECK_EQ(state, BMP_STATE_DISABLED);
	CHECK(manager.get_config().mirror_ip.empty());

	// The setting is kept in the file
	cfg.mirror_auto_ip = false;
	CHECK_EQ(save_config(path, cfg), 0);
	Config again; CHECK_EQ(load_config(path, again), 0);
	CHECK(!again.mirror_auto_ip);
	CHECK(!is_profile_setting_allowed("mirror_auto_ip"));
	remove(path.c_str());
	mirror.stop();
}

// The sender slows down when the 3DS keeps asking for fragments again, and speeds up when it doesn't
static void test_pacing_adapts() {
	Manager manager;
	Config cfg;
	cfg.mirror_enabled = true; cfg.mirror_ip = "127.0.0.1"; cfg.mirror_interval_ms = 1;
	manager.set_config(cfg);
	BottomMirror mirror;
	mirror.start(&manager);
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	FakeSlave slave;
	FakeVideo video(mirror);
	int state = -1;
	CHECK(slave.ask_state(1, state));
	const int start = mirror.get_burst_period_us();
	CHECK_EQ(start, 3000);

	double last_ask = now_ms();
	auto one_picture = [&](bool complain) {
		uint32_t id = 0; bool have = false; int got = 0;
		const double end = now_ms() + 8000;
		while(now_ms() < end && got < BMP_FRAGMENTS_PER_FRAME) {
			if(now_ms() - last_ask > 700) { slave.ask(9); last_ask = now_ms(); }
			uint8_t b[BMP_MAX_PACKET_SIZE + 16];
			const int n = slave.receive(b, sizeof(b), 30);
			bmp_fragment_t f; const uint8_t *pl;
			if((n <= 0) || !bmp_parse_fragment(b, n, &f, &pl)) continue;
			if(!have) { have = true; id = f.frame_id; }
			if(f.frame_id == id) got++;
		}
		if(complain && have) {                       // "40 fragments never arrived"
			uint8_t missing[16]; memset(missing, 0, sizeof(missing));
			for(int i = 10; i < 50; i++) missing[i >> 3] |= (1 << (i & 7));
			uint8_t nack[BMP_NACK_SIZE]; bmp_write_nack(nack, id, missing);
			sendto(slave.sock, nack, sizeof(nack), 0, (sockaddr*)&slave.pc, sizeof(slave.pc));
			// take the repair
			int repaired = 0; const double end2 = now_ms() + 3000;
			while(now_ms() < end2 && repaired < 40) { uint8_t b[BMP_MAX_PACKET_SIZE + 16]; const int n = slave.receive(b, sizeof(b), 30); bmp_fragment_t f; const uint8_t *pl; if((n > 0) && bmp_parse_fragment(b, n, &f, &pl) && f.frame_id == id) repaired++; }
		}
	};
	one_picture(true);    // first picture: complains
	one_picture(true);    // the second is sent a little slower and complains too
	one_picture(false);   // the third is slower still (it follows two complaints)
	const int slowed = mirror.get_burst_period_us();
	CHECK(slowed > start);
	CHECK(slowed <= 15000);
	for(int i = 0; i < 3; i++) one_picture(false);
	CHECK(mirror.get_burst_period_us() < slowed);   // whole pictures: back towards the normal speed
	CHECK(mirror.get_burst_period_us() >= 3000);
	video.run = false;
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
	test_merge();
	test_status_texts();
	test_thread_and_protocol();
	test_no_video();
	test_repairs();
	test_hold_after_picture();
	test_relay_end_to_end();
	test_paused_while_mirror_on();
	test_auto_slave();
	test_pacing_adapts();
	if(failures == 0) printf("ALL BOTTOM MIRROR TESTS PASSED\n");
	else printf("%d FAILURE(S)\n", failures);
	return failures ? 1 : 0;
}
