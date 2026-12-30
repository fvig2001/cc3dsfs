#include "BottomMirror.hpp"
#include <SFML/Graphics/Image.hpp>
#include <vector>

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#include <cerrno>
#endif

namespace ir {

// ---------------------------------------------------------------------------
// Picking the bottom screen out of a captured frame
// ---------------------------------------------------------------------------

// Same test the windows use to know if the captured picture is stored turned by a quarter
static bool is_vertically_rotated(int rotation) {
	return (rotation / 10) % 2;
}

int mirror_frame_stride(bool is_3d, bool continuous_3d, int base_rotation) {
	int top_width = 400, top_height = 240;
	int bot_width = 320, bot_height = 240;
	if(is_3d) {
		if(continuous_3d)
			top_width *= 2;
		else
			top_height *= 2;
	}
	if(is_vertically_rotated(base_rotation)) {
		std::swap(top_width, top_height);
		std::swap(bot_width, bot_height);
	}
	return std::max(top_width, bot_width);
}

void mirror_bottom_region(int base_rotation, int bot_x, int bot_y, int &region_x, int &region_y, int &region_width, int &region_height) {
	if(is_vertically_rotated(base_rotation)) {
		region_x = bot_y;
		region_y = bot_x;
		region_width = BMP_HEIGHT;
		region_height = BMP_WIDTH;
	}
	else {
		region_x = bot_x;
		region_y = bot_y;
		region_width = BMP_WIDTH;
		region_height = BMP_HEIGHT;
	}
}

static inline uint16_t pack_rgb565(unsigned int r, unsigned int g, unsigned int b) {
	return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static inline uint16_t read_pixel_rgb565(const uint8_t *frame, size_t index, MirrorPixelFormat format) {
	switch(format) {
		case MirrorPixelFormat::RGB888: {
			const uint8_t *p = frame + index * 3;
			return pack_rgb565(p[0], p[1], p[2]);
		}
		case MirrorPixelFormat::BGR888: {
			const uint8_t *p = frame + index * 3;
			return pack_rgb565(p[2], p[1], p[0]);
		}
		case MirrorPixelFormat::RGB565: {
			const uint8_t *p = frame + index * 2;
			return (uint16_t)(p[0] | (p[1] << 8));
		}
		case MirrorPixelFormat::BGR565: {
			const uint8_t *p = frame + index * 2;
			const uint16_t v = (uint16_t)(p[0] | (p[1] << 8));
			const unsigned int r = v & 0x1F, g = (v >> 5) & 0x3F, b = (v >> 11) & 0x1F;
			return (uint16_t)((r << 11) | (g << 5) | b);
		}
	}
	return 0;
}

bool mirror_extract_bottom_screen(const uint8_t *frame, size_t frame_pixels, MirrorPixelFormat format, int stride, int region_x, int region_y, int base_rotation, uint16_t out[BMP_WIDTH * BMP_HEIGHT]) {
	return mirror_extract_screen(frame, frame_pixels, format, stride, region_x, region_y, base_rotation, BMP_WIDTH, BMP_HEIGHT, 1, 1, out);
}

bool mirror_extract_screen(const uint8_t *frame, size_t frame_pixels, MirrorPixelFormat format, int stride, int region_x, int region_y, int base_rotation, int width, int height, int col_step, int row_step, uint16_t *out) {
	const int rotation = ((base_rotation % 360) + 360) % 360;
	if((rotation != 0) && (rotation != 90) && (rotation != 180) && (rotation != 270))
		return false;
	const bool vertical = (rotation == 90) || (rotation == 270);
	const int region_width = vertical ? height : width;
	const int region_height = vertical ? width : height;
	if((frame == NULL) || (stride <= 0) || (region_x < 0) || (region_y < 0))
		return false;
	if((region_x + (region_width - 1) * col_step + 1 > stride) || ((size_t)(region_y + (region_height - 1) * row_step + 1) * (size_t)stride > frame_pixels))
		return false;

	// The windows draw the stored picture turned by -rotation (counter clockwise). That gives, for the pixel (x, y) of
	// the upright picture, the position (bx, by) it is stored at inside the region.
	for(int y = 0; y < height; y++) {
		for(int x = 0; x < width; x++) {
			int bx, by;
			switch(rotation) {
				case 90:
					bx = (height - 1) - y;
					by = x;
					break;
				case 180:
					bx = (width - 1) - x;
					by = (height - 1) - y;
					break;
				case 270:
					bx = y;
					by = (width - 1) - x;
					break;
				default:
					bx = x;
					by = y;
					break;
			}
			const size_t index = (size_t)(region_y + by * row_step) * (size_t)stride + (size_t)(region_x + bx * col_step);
			out[y * width + x] = read_pixel_rgb565(frame, index, format);
		}
	}
	return true;
}

// ---------------------------------------------------------------------------
// Sockets
// ---------------------------------------------------------------------------

#ifdef _WIN32
typedef SOCKET mirror_socket_t;
static const mirror_socket_t MIRROR_INVALID_SOCK = INVALID_SOCKET;
static void mirror_close_socket(mirror_socket_t s) { closesocket(s); }
static void mirror_ensure_winsock() {
	static bool done = false;
	if(!done) {
		WSADATA data;
		WSAStartup(MAKEWORD(2, 2), &data);
		done = true;
	}
}
static void mirror_socket_setup(mirror_socket_t s) {
	// Without this, a "port unreachable" answer to a datagram makes the next receive fail on Windows
	#ifndef SIO_UDP_CONNRESET
	#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
	#endif
	DWORD bytes = 0;
	BOOL behavior = FALSE;
	WSAIoctl(s, SIO_UDP_CONNRESET, &behavior, sizeof(behavior), NULL, 0, &bytes, NULL, NULL);
}
#else
typedef int mirror_socket_t;
static const mirror_socket_t MIRROR_INVALID_SOCK = -1;
static void mirror_close_socket(mirror_socket_t s) { ::close(s); }
static void mirror_ensure_winsock() {}
static void mirror_socket_setup(mirror_socket_t) {}
#endif

typedef std::chrono::steady_clock mirror_clock;

// Waits for a moment of time: sleeps for the long part and spins for the last bit, as sleeping alone is too coarse
// on some systems to pace the fragments.
static void mirror_wait_until(mirror_clock::time_point target) {
	for(;;) {
		const auto now = mirror_clock::now();
		if(now >= target)
			return;
		const auto left = target - now;
		if(left > std::chrono::microseconds(2500))
			std::this_thread::sleep_for(left - std::chrono::microseconds(1500));
		else
			std::this_thread::yield();
	}
}

// How fast a picture is sent: groups of fragments with a pause after each, so the 3DS Wi-Fi and its receiving loop
// aren't flooded (a 3DS drops datagrams that arrive faster than it can read them). 2 fragments of 1224 bytes every
// 3 ms is 0.8 MB/s: a picture takes about 190 ms. What is lost anyway is asked for again by the 3DS (NACK).
// The pause adapts: if a picture needed many repairs the link can't take that speed, so it is made longer (up to
// 5 times slower), and shortened again while pictures arrive whole.
static const int FRAGMENTS_PER_BURST = 2;
static const int BURST_PERIOD_MIN_US = 3000;
static const int BURST_PERIOD_MAX_US = 15000;
// Receivers that set bit 0 of the request's reserved field (phones, handhelds)
static const int FAST_FRAGMENTS_PER_BURST = 4;
static const int FAST_BURST_PERIOD_MIN_US = 1000;
static const int FAST_BURST_PERIOD_MAX_US = 3000;
static const int FAST_HOLD_MS = 6;
static const int FAST_HOLD_NACK_MS = 15;
static const int REPAIRS_THAT_MEAN_TOO_FAST = BMP_FRAGMENTS_PER_FRAME / 16; // More than this many lost fragments in a picture
// How long the picture is waited for before telling the 3DS that there is no video
static const std::chrono::seconds NO_VIDEO_AFTER(2);
static const std::chrono::seconds BIND_RETRY(2);

static bool is_would_block() {
#ifdef _WIN32
	const int e = WSAGetLastError();
	return (e == WSAEWOULDBLOCK) || (e == WSAENOBUFS);
#else
	return (errno == EAGAIN) || (errno == EWOULDBLOCK) || (errno == ENOBUFS);
#endif
}

static bool send_datagram(mirror_socket_t sock, const sockaddr_in &peer, const uint8_t *data, int size) {
	int sent = (int)sendto(sock, (const char*)data, size, 0, (const sockaddr*)&peer, sizeof(peer));
	if((sent != size) && is_would_block()) {
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
		sent = (int)sendto(sock, (const char*)data, size, 0, (const sockaddr*)&peer, sizeof(peer));
	}
	return sent == size;
}

// Sends the fragments of a picture. all = every fragment, otherwise only the ones set in missing[16]. Returns false if
// the 3DS can't be reached (the rest is dropped).
static bool send_fragments(mirror_socket_t sock, const sockaddr_in &peer, uint32_t frame_id, const uint8_t *bytes, bool all, const uint8_t missing[16], std::chrono::microseconds burst_period, int per_burst, size_t total, uint8_t format, uint8_t type, int width, int height, int origin_x, int origin_y) {
	const int count = (int)((total + BMP_FRAGMENT_PAYLOAD - 1) / BMP_FRAGMENT_PAYLOAD);
	uint8_t packet[BMP_MAX_PACKET_SIZE];
	mirror_clock::time_point next_burst = mirror_clock::now() + burst_period;
	int in_burst = 0;
	for(int index = 0; index < count; index++) {
		if(!all && !(missing[index >> 3] & (1 << (index & 7))))
			continue;
		const size_t offset = (size_t)index * BMP_FRAGMENT_PAYLOAD;
		const size_t length = std::min((size_t)BMP_FRAGMENT_PAYLOAD, total - offset);
		bmp_fragment_t fragment;
		fragment.frame_id = frame_id;
		fragment.index = (uint16_t)index;
		fragment.count = (uint16_t)count;
		fragment.width = (uint16_t)width;
		fragment.height = (uint16_t)height;
		fragment.format = format;
		fragment.payload_len = (uint16_t)length;
		bmp_write_fragment_header(packet, &fragment);
		packet[5] = type;
		packet[6] = (uint8_t)origin_x; // Where a cropped picture sits on the screen, for touch
		packet[7] = (uint8_t)origin_y;
		memcpy(packet + BMP_FRAGMENT_HEADER_SIZE, bytes + offset, length);
		if(!send_datagram(sock, peer, packet, (int)(BMP_FRAGMENT_HEADER_SIZE + length)))
			return false;

		if(++in_burst == per_burst) {
			in_burst = 0;
			mirror_wait_until(next_burst);
			next_burst += burst_period;
			if(next_burst < mirror_clock::now())
				next_burst = mirror_clock::now() + burst_period; // Fell behind: don't catch up with a flood
		}
	}
	return true;
}

// The address (IPv4, network order) of the slave 3DS as written in the settings. false if there is none.
static bool resolve_slave(const std::string &host, uint32_t &address_be) {
	if(host.empty())
		return false;
	mirror_ensure_winsock();
	addrinfo hints;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_DGRAM;
	addrinfo *result = NULL;
	if((getaddrinfo(host.c_str(), NULL, &hints, &result) != 0) || (result == NULL))
		return false;
	sockaddr_in addr;
	memcpy(&addr, result->ai_addr, sizeof(addr));
	freeaddrinfo(result);
	address_be = addr.sin_addr.s_addr;
	return true;
}

// ---------------------------------------------------------------------------
// BottomMirror
// ---------------------------------------------------------------------------

BottomMirror::BottomMirror() {}

BottomMirror::~BottomMirror() {
	this->stop();
}

void BottomMirror::start(Manager *manager) {
	if(this->running.load())
		return;
	this->manager = manager;
	this->running = true;
	this->worker = std::thread(&BottomMirror::thread_main, this);
	this->bottom.sender = std::thread(&BottomMirror::sender_main, this, std::ref(this->bottom));
	this->top.sender = std::thread(&BottomMirror::sender_main, this, std::ref(this->top));
}

void BottomMirror::stop() {
	if(!this->running.exchange(false))
		return;
	if(this->worker.joinable())
		this->worker.join();
	for(ScreenStream *stream : {&this->bottom, &this->top}) {
		stream->send_cv.notify_all();
		if(stream->sender.joinable())
			stream->sender.join();
		stream->wanted = false;
	}
}

void BottomMirror::submit(ScreenStream &stream, const uint16_t *pixels) {
	std::lock_guard<std::mutex> lock(this->mtx);
	// Always little endian on the wire, whatever this machine is
	ScreenStream::Rect r{stream.crop_x, stream.crop_y, stream.crop_w, stream.crop_h};
	if((!this->crop_peer.load()) || (r.x < 0) || (r.y < 0) || (r.w <= 0) || (r.h <= 0) || (r.x + r.w > stream.width) || (r.y + r.h > stream.height))
		r = {0, 0, stream.width, stream.height};
	// Crop y values count from the other edge than the rows of this upright picture (Native DS: y=0 is at the
	// bottom of the top screen).
	const int top_row = stream.height - r.y - r.h;
	stream.frame_rect = {r.x, top_row, r.w, r.h}; // Its y is also the touch offset the client gets
	for(int y = 0; y < r.h; y++)
		for(int x = 0; x < r.w; x++) {
			const uint16_t pixel = pixels[(top_row + y) * stream.width + r.x + x];
			const size_t i = (size_t)(y * r.w + x) * 2;
			stream.frame_bytes[i] = (uint8_t)(pixel & 0xFF);
			stream.frame_bytes[i + 1] = (uint8_t)(pixel >> 8);
		}
	// The menu of a window, when no window shows this screen
	if((&stream == &this->bottom) && this->manager) {
		const MenuOverlay overlay = this->manager->get_menu_overlay();
		if(overlay.width > 0) {
			int x, y, width, height;
			this->manager->get_touch_crop(x, y, width, height);
			overlay.blend(stream.frame_bytes.data(), r.w, r.h, x - r.x, y - top_row);
		}
	}
	// Touch key mode marks, so that a client shows them too
	if((&stream == &this->bottom) && this->manager) {
		const auto keys = this->manager->get_touch_keys();
		keys.paint([&](int sx, int sy, uint16_t color) {
			const int x = sx - r.x, y = sy - top_row;
			if((x < 0) || (y < 0) || (x >= r.w) || (y >= r.h))
				return;
			stream.frame_bytes[(y * r.w + x) * 2] = (uint8_t)(color & 0xFF);
			stream.frame_bytes[(y * r.w + x) * 2 + 1] = (uint8_t)(color >> 8);
		});
	}
	stream.frame_ready = true;
	stream.wanted = false;
}

void BottomMirror::submit_audio(const int16_t *samples, size_t count, uint32_t sample_rate) {
	if(!this->audio_wanted.load())
		return;
	std::lock_guard<std::mutex> lock(this->mtx);
	const mirror_socket_t sock = (mirror_socket_t)this->shared_socket.load();
	if((!this->audio_wanted.load()) || (sock == MIRROR_INVALID_SOCK))
		return;
	sockaddr_in peer;
	memset(&peer, 0, sizeof(peer));
	peer.sin_family = AF_INET;
	peer.sin_addr.s_addr = this->peer_address_be;
	peer.sin_port = this->peer_port_be;
	uint8_t packet[BMP_AUDIO_HEADER_SIZE + BMP_AUDIO_MAX_FRAMES * 4];
	for(size_t done = 0; done + 1 < count;) {
		const size_t frames = std::min((count - done) / 2, (size_t)BMP_AUDIO_MAX_FRAMES);
		bmp_write_common(packet, BMP_TYPE_AUDIO);
		bmp_put32(packet + 8, ++this->audio_seq);
		bmp_put32(packet + 12, sample_rate);
		bmp_put16(packet + 16, (uint16_t)frames);
		bmp_put16(packet + 18, 2);
		for(size_t i = 0; i < frames * 2; i++)
			bmp_put16(packet + BMP_AUDIO_HEADER_SIZE + i * 2, (uint16_t)samples[done + i]);
		// Late audio is useless: no retry, this thread must not be held up
		sendto(sock, (const char*)packet, (int)(BMP_AUDIO_HEADER_SIZE + frames * 4), 0, (const sockaddr*)&peer, sizeof(peer));
		done += frames * 2;
	}
}

MirrorStatus BottomMirror::get_status() const {
	std::lock_guard<std::mutex> lock(this->mtx);
	return this->status;
}

std::string BottomMirror::status_text(MirrorStatus status, const std::string &ip) {
	switch(status) {
		case MirrorStatus::NO_HOST_SET:
			return "Bottom screen mirror: no slave 3DS address set and the automatic one is off";
		case MirrorStatus::WAITING:
			return "Bottom screen mirror: no slave 3DS connected";
		case MirrorStatus::SENDING:
			return "Bottom screen mirror: slave 3DS " + ip + " connected, sending its picture";
		case MirrorStatus::NO_VIDEO:
			return "Bottom screen mirror: " + ip + " is connected, but there is no 3DS video to send";
		case MirrorStatus::PORT_IN_USE:
			return "Bottom screen mirror: can't open UDP port " + std::to_string(BMP_CONTROL_PORT);
	}
	return "";
}

bool BottomMirror::consume_notice(std::string &text) {
	std::lock_guard<std::mutex> lock(this->mtx);
	if(this->notice.empty())
		return false;
	text = this->notice;
	this->notice.clear();
	return true;
}

bool BottomMirror::consume_status_change(MirrorStatus &new_status, std::string &text) {
	std::lock_guard<std::mutex> lock(this->mtx);
	if(this->status == this->last_reported_status)
		return false;
	this->last_reported_status = this->status;
	new_status = this->status;
	text = status_text(this->status, this->status_ip);
	return true;
}

// Sends pictures (and repairs) to the 3DS. It is a thread of its own because a picture takes a couple of hundred
// milliseconds to send, and the thread that listens (requests, inputs of the 3DS, repair requests) can't wait for that.
// 320x240 RGB565 (little endian) to JPEG, about a tenth of the size
static bool encode_jpeg(const uint8_t *src, int width, int height, std::vector<uint8_t> &out) {
	std::vector<uint8_t> rgba((size_t)width * height * 4, 255);
	for(int i = 0; i < width * height; i++) {
		const unsigned p = src[i * 2] | (src[i * 2 + 1] << 8);
		rgba[i * 4] = (uint8_t)(((p >> 11) * 255) / 31);
		rgba[i * 4 + 1] = (uint8_t)((((p >> 5) & 63) * 255) / 63);
		rgba[i * 4 + 2] = (uint8_t)(((p & 31) * 255) / 31);
	}
	const sf::Image image(sf::Vector2u(width, height), rgba.data());
	const auto encoded = image.saveToMemory("jpg");
	if((!encoded) || encoded->empty() || (encoded->size() > BMP_FRAME_BYTES))
		return false;
	out = *encoded;
	return true;
}

void BottomMirror::sender_main(ScreenStream &stream) {
	BottomMirror::ScreenStream::Rect rect{0, 0, 0, 0};
	std::vector<uint8_t> wire, previous; // What goes out, and the pixels it was made from
	uint8_t format = BMP_FORMAT_RGB565;
	mirror_clock::time_point last_full{};
	std::unique_lock<std::mutex> lock(this->mtx);
	while(this->running.load()) {
		stream.send_cv.wait(lock, [this, &stream]{ return (!this->running.load()) || stream.send_pending || stream.resend_pending; });
		if(!this->running.load())
			break;
		const mirror_socket_t sock = (mirror_socket_t)this->shared_socket.load();
		sockaddr_in peer;
		memset(&peer, 0, sizeof(peer));
		peer.sin_family = AF_INET;
		peer.sin_addr.s_addr = this->peer_address_be;
		peer.sin_port = this->peer_port_be;

		bool all = false;
		int repaired = 0;
		uint8_t missing[16];
		const uint32_t frame_id = stream.picture_id;
		if(stream.send_pending) {
			all = true;
			memset(missing, 0, sizeof(missing));
			stream.send_pending = false;
			stream.resend_pending = false; // Everything is sent anyway
			memset(stream.resend_missing, 0, sizeof(stream.resend_missing));
		}
		else {
			memcpy(missing, stream.resend_missing, sizeof(missing));
			memset(stream.resend_missing, 0, sizeof(stream.resend_missing));
			stream.resend_pending = false;
			for(int i = 0; i < BMP_FRAGMENTS_PER_FRAME; i++)
				repaired += (missing[i >> 3] >> (i & 7)) & 1;
		}
		const std::chrono::microseconds burst_period(stream.burst_period_us.load());
		stream.sending = true;
		const bool fast = this->fast_peer.load();
		lock.unlock();
		if(sock != MIRROR_INVALID_SOCK)
			{
			// An unchanged picture is only repeated 5 times a second
			const bool jpeg = this->jpeg_peer.load();
			const bool same = all && jpeg && (previous.size() == stream.picture_bytes.size()) && (memcmp(previous.data(), stream.picture_bytes.data(), previous.size()) == 0);
			if(same && (mirror_clock::now() - last_full < std::chrono::milliseconds(200)))
				std::this_thread::sleep_for(std::chrono::milliseconds(8));
			else {
				if(all) {
					previous = stream.picture_bytes;
					rect = stream.picture_rect;
					format = (jpeg && encode_jpeg(previous.data(), rect.w, rect.h, wire)) ? 1 : BMP_FORMAT_RGB565;
					if(format == BMP_FORMAT_RGB565) {
						// Only the bottom screen fits the raw format
						if((stream.fragment_type == BMP_TYPE_FRAGMENT) && (rect.w == stream.width) && (rect.h == stream.height))
							wire = previous;
						else
							wire.clear();
					}
					last_full = mirror_clock::now();
				}
				if(!wire.empty())
					send_fragments(sock, peer, frame_id, wire.data(), all, missing, burst_period, fast ? FAST_FRAGMENTS_PER_BURST : FRAGMENTS_PER_BURST, wire.size(), format, stream.fragment_type, rect.w, rect.h, rect.x, rect.y);
			}
		}
		lock.lock();
		stream.sending = false;
		// Time for the 3DS to ask for what it didn't get before the next picture makes it give up on this one. After a
		// repair, the 3DS waits for it to arrive before it asks again: the next picture must wait for that too.
		const auto hold_end = mirror_clock::now() + std::chrono::milliseconds(all ? (fast ? FAST_HOLD_MS : BMP_REPAIR_HOLD_MS) : (fast ? FAST_HOLD_NACK_MS + repaired / 4 : BMP_REPAIR_HOLD_NACK_MS + BMP_REPAIR_HOLD_PER_FRAGMENT_MS * repaired));
		if(hold_end > stream.hold_until)
			stream.hold_until = hold_end;
	}
}

// Hands the picture that is ready to the sending thread, or asks for a new one when it is time
void BottomMirror::schedule(ScreenStream &stream, bool enabled, std::chrono::steady_clock::time_point now, int interval_ms) {
	std::lock_guard<std::mutex> lock(this->mtx);
	if(!enabled) {
		stream.wanted = false;
		stream.frame_ready = false;
		stream.next_due = now;
		return;
	}
	const bool busy = stream.send_pending || stream.sending || stream.resend_pending;
	if(stream.frame_ready && !busy && (now >= stream.hold_until)) {
		// The sending thread has its own copy, so the next one can be prepared meanwhile
		stream.picture_bytes = stream.frame_bytes;
		stream.picture_rect = stream.frame_rect;
		stream.frame_ready = false;
		stream.picture_id++;
		stream.have_picture = true;
		// Many repairs for the last picture: the link can't take this speed. Whole pictures: it can take a bit more.
		int period = stream.burst_period_us.load();
		if(stream.missing_in_picture > REPAIRS_THAT_MEAN_TOO_FAST)
			period = std::min(this->fast_peer.load() ? FAST_BURST_PERIOD_MAX_US : BURST_PERIOD_MAX_US, period * 3 / 2);
		else if(stream.missing_in_picture == 0)
			period = std::max(this->fast_peer.load() ? FAST_BURST_PERIOD_MIN_US : BURST_PERIOD_MIN_US, period * 9 / 10);
		stream.burst_period_us = period;
		stream.missing_in_picture = 0;
		stream.send_pending = true;
		// The interval counts from the start of the previous picture; a slow link just sends back to back
		stream.next_due = now + std::chrono::milliseconds(interval_ms);
		stream.send_cv.notify_one();
	}
	else if(!stream.wanted.load() && !stream.frame_ready && !busy && (now >= stream.next_due) && (now >= stream.hold_until)) {
		stream.wanted_since = now;
		stream.wanted = true;
	}
}

void BottomMirror::repair(ScreenStream &stream, uint32_t frame_id, const uint8_t missing[16]) {
	std::lock_guard<std::mutex> lock(this->mtx);
	if((!stream.have_picture) || (frame_id != stream.picture_id) || stream.send_pending)
		return;
	int asked = 0;
	for(int i = 0; i < BMP_FRAGMENTS_PER_FRAME; i++)
		asked += (missing[i >> 3] >> (i & 7)) & 1;
	for(int i = 0; i < 16; i++)
		stream.resend_missing[i] |= missing[i];
	stream.resend_pending = true;
	// No new picture until the repair has had time to arrive (the receiver asks again only after that)
	const auto hold_end = mirror_clock::now() + std::chrono::milliseconds(this->fast_peer.load() ? FAST_HOLD_NACK_MS + asked / 4 : BMP_REPAIR_HOLD_NACK_MS + BMP_REPAIR_HOLD_PER_FRAGMENT_MS * asked);
	if(hold_end > stream.hold_until)
		stream.hold_until = hold_end;
	stream.missing_in_picture += asked;
	stream.send_cv.notify_one();
}

void BottomMirror::thread_main() {
	mirror_ensure_winsock();
	mirror_socket_t sock = MIRROR_INVALID_SOCK;
	mirror_clock::time_point next_bind_try = mirror_clock::now();
	bool port_in_use = false;

	std::string resolved_host;
	bool slave_valid = false;
	uint32_t slave_address = 0;

	bool have_request = false;
	sockaddr_in peer;
	memset(&peer, 0, sizeof(peer));
	mirror_clock::time_point last_request{};

	bool slave_paused_input = false; // What this thread last told the manager
	uint8_t peer_flags = 0;          // BMP_REQ_* of the last request

	uint8_t last_state[14] = {0};
	mirror_clock::time_point last_state_time{};

	while(this->running.load()) {
		Config cfg = this->manager->get_config();
		const auto now = mirror_clock::now();

		// The socket is always open: a 3DS can connect at any time
		if((sock == MIRROR_INVALID_SOCK) && (now >= next_bind_try)) {
			sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
			bool ok = (sock != MIRROR_INVALID_SOCK);
			if(ok) {
				mirror_socket_setup(sock);
				sockaddr_in local;
				memset(&local, 0, sizeof(local));
				local.sin_family = AF_INET;
				local.sin_port = htons(BMP_CONTROL_PORT);
				local.sin_addr.s_addr = htonl(INADDR_ANY);
				ok = (bind(sock, (const sockaddr*)&local, sizeof(local)) == 0);
				if(!ok) {
					mirror_close_socket(sock);
					sock = MIRROR_INVALID_SOCK;
				}
			}
			port_in_use = !ok;
			if(!ok)
				next_bind_try = now + BIND_RETRY;
			this->shared_socket = (long long)sock;
		}

		// (Re)resolves the slave address when the setting changed. Called again after waiting, so a request is
		// answered according to the settings of that moment, not of the moment the wait started.
		auto refresh_slave = [&]() {
			if(cfg.mirror_ip != resolved_host) {
				resolved_host = cfg.mirror_ip;
				slave_valid = resolve_slave(resolved_host, slave_address);
				have_request = false; // Another 3DS now: it has to introduce itself again
			}
		};
		refresh_slave();

		// Wait for something to arrive, but not long if a picture is due or being waited for
		int timeout_ms = 50;
		const auto next_due = std::min(this->bottom.next_due, (peer_flags & BMP_REQ_TOP) ? this->top.next_due : this->bottom.next_due);
		if(this->bottom.wanted.load() || this->top.wanted.load())
			timeout_ms = 2;
		else if(have_request && (next_due > now))
			timeout_ms = (int)std::max<long long>(1, std::min<long long>(50, std::chrono::duration_cast<std::chrono::milliseconds>(next_due - now).count()));

		else if(slave_paused_input) // connected: check often whether the sender is free
			timeout_ms = 1;

		// A slide lasts a quarter of a second: with touch keys set, look at the touch often enough to forward it
		const TouchSet touch_keys = this->manager->get_touch_keys();
		if(slave_paused_input && (touch_keys.set[0] || touch_keys.set[1]))
			timeout_ms = std::min(timeout_ms, 5);

		if(sock != MIRROR_INVALID_SOCK) {
			fd_set readable;
			FD_ZERO(&readable);
			FD_SET(sock, &readable);
			timeval timeout;
			timeout.tv_sec = 0;
			timeout.tv_usec = timeout_ms * 1000;
			for(int drained = 0; drained < 64; drained++) {
				const int ready = select((int)sock + 1, &readable, NULL, NULL, &timeout);
				if(ready <= 0)
					break;
				uint8_t buffer[BMP_MIC_HEADER_SIZE + BMP_MIC_MAX_SAMPLES * 2];
				sockaddr_in from;
#ifdef _WIN32
				int from_length = sizeof(from);
#else
				socklen_t from_length = sizeof(from);
#endif
				const int received = (int)recvfrom(sock, (char*)buffer, sizeof(buffer), 0, (sockaddr*)&from, &from_length);
				if(received > 0) {
					// The settings as they are now, for every datagram: one that arrives right after another one must not be
					// treated according to what the settings were when that one was read
					cfg = this->manager->get_config();
					refresh_slave();
					const int type = bmp_packet_type(buffer, (size_t)received);
					bool is_slave = slave_valid && (from.sin_addr.s_addr == slave_address);
					// A 3DS that asks while no slave is connected becomes the slave: its address goes into the setting. One
					// that is connected keeps its place, so several 3DS units can't take it from each other by turns.
					if((!is_slave) && (type == BMP_TYPE_REQUEST) && cfg.mirror_auto_ip) {
						const bool current_active = slave_valid && have_request && ((mirror_clock::now() - last_request) <= std::chrono::milliseconds(BMP_CONNECTED_TIMEOUT_MS));
						char text[INET_ADDRSTRLEN] = {0};
						if((!current_active) && (inet_ntop(AF_INET, &from.sin_addr, text, sizeof(text)) != NULL)) {
							Config updated = this->manager->get_config();
							updated.mirror_ip = text;
							this->manager->update_config_and_save(updated);
							cfg = updated;
							resolved_host = cfg.mirror_ip;
							slave_valid = true;
							slave_address = from.sin_addr.s_addr;
							have_request = false;
							is_slave = true;
							std::lock_guard<std::mutex> lock(this->mtx);
							this->notice = std::string("3DS ") + text + " connected: it is now the slave 3DS";
						}
					}
					uint32_t nonce, nack_frame;
					uint8_t missing[16];
					if((type == BMP_TYPE_REQUEST) && bmp_parse_request(buffer, (size_t)received, &nonce)) {
						bmp_reply_t reply;
						reply.nonce = nonce;
						reply.flags = 0;
						reply.interval_ms = (uint16_t)std::min(std::max(cfg.mirror_interval_ms, MIN_MIRROR_INTERVAL_MS), MAX_MIRROR_INTERVAL_MS);
						reply.width = BMP_WIDTH;
						reply.height = BMP_HEIGHT;
						const bool no_video = (this->bottom.wanted.load() && (mirror_clock::now() - this->bottom.wanted_since > NO_VIDEO_AFTER)) || (this->top.wanted.load() && (mirror_clock::now() - this->top.wanted_since > NO_VIDEO_AFTER));
						if(!is_slave)
							reply.state = BMP_STATE_IP_MISMATCH;
						else if(no_video)
							reply.state = BMP_STATE_NO_VIDEO;
						else
							reply.state = BMP_STATE_SENDING;
						uint8_t out[BMP_REPLY_SIZE];
						bmp_write_reply(out, &reply);
						sendto(sock, (const char*)out, BMP_REPLY_SIZE, 0, (const sockaddr*)&from, sizeof(from));
						if(is_slave) {
							peer = from;
							peer_flags = buffer[6];
							this->crop_peer = (peer_flags & BMP_REQ_CROP) != 0;
							if(peer_flags & BMP_REQ_SERIAL) {
								uint8_t serial_state[BMP_SERIAL_STATE_SIZE] = {0};
								bmp_write_common(serial_state, BMP_TYPE_SERIAL_STATE);
								serial_state[8] = (this->manager->is_serial_connected() ? 1 : 0) | (cfg.serial_home ? 2 : 0) | (cfg.serial_ds_mode ? 4 : 0);
								sendto(sock, (const char*)serial_state, sizeof(serial_state), 0, (const sockaddr*)&from, sizeof(from));
							}
							if(peer_flags & BMP_REQ_REMAP) {
								uint8_t remap[BMP_REMAP_SIZE] = {0};
								bmp_write_common(remap, BMP_TYPE_REMAP);
								std::copy(cfg.remap.begin(), cfg.remap.end(), remap + 8);
								sendto(sock, (const char*)remap, sizeof(remap), 0, (const sockaddr*)&from, sizeof(from));
							}
							const bool fast = (peer_flags & BMP_REQ_FAST) != 0;
							this->jpeg_peer = (peer_flags & BMP_REQ_JPEG) != 0;
							if(this->fast_peer.exchange(fast) != fast) {
								this->bottom.burst_period_us = fast ? FAST_BURST_PERIOD_MIN_US : BURST_PERIOD_MIN_US;
								this->top.burst_period_us = this->bottom.burst_period_us.load();
							}
							std::lock_guard<std::mutex> lock(this->mtx);
							this->peer_address_be = peer.sin_addr.s_addr;
							this->peer_port_be = peer.sin_port;
							have_request = true;
							last_request = mirror_clock::now();
						}
					}
					else if((type == BMP_TYPE_PAD) && is_slave && (received >= 14)) {
						const float rx = (int16_t)bmp_get16(buffer + 10) / 32767.0f;
						const float ry = (int16_t)bmp_get16(buffer + 12) / 32767.0f;
						this->manager->set_remote_pad((buffer[8] & 1) != 0, (buffer[8] & 2) != 0, rx, ry, buffer[9]);
					}
					else if((type == BMP_TYPE_SERIAL_PAD) && is_slave && (received >= BMP_SERIAL_PAD_SIZE)) {
						SerialState pad;
						pad.mask = bmp_get16(buffer + 12);
						pad.x = (int8_t)std::min(std::max((int)(int8_t)buffer[14], -100), 100);
						pad.y = (int8_t)std::min(std::max((int)(int8_t)buffer[15], -100), 100);
						if(!cfg.serial_home)
							pad.mask &= (uint16_t)~SERIAL_HOME;
						const bool extras = received >= BMP_SERIAL_PAD_EXTRA_SIZE;
						this->manager->set_remote_serial(pad, bmp_get32(buffer + 8), extras ? buffer[16] : 0,
							extras ? (int8_t)std::min(std::max((int)(int8_t)buffer[17], -100), 100) : 0);
					}
					else if((type == BMP_TYPE_MIC) && is_slave && this->mic_sink && (received >= BMP_MIC_HEADER_SIZE)) {
						const uint32_t rate = bmp_get16(buffer + 12);
						const int count = bmp_get16(buffer + 14);
						if((rate >= 8000) && (rate <= 48000) && (count > 0) && (count <= BMP_MIC_MAX_SAMPLES) && (received == BMP_MIC_HEADER_SIZE + count * 2)) {
							int16_t samples[BMP_MIC_MAX_SAMPLES];
							for(int i = 0; i < count; i++)
								samples[i] = (int16_t)bmp_get16(buffer + BMP_MIC_HEADER_SIZE + i * 2);
							this->mic_gain.apply(samples, (size_t)count, rate, cfg.mic_gain_db);
							this->mic_sink(cfg.mic_output_device, samples, (size_t)count, rate);
						}
					}
					else if((type == BMP_TYPE_BYE) && is_slave && bmp_parse_bye(buffer, (size_t)received, &nonce)) {
						// The slave is done: this program takes its inputs back at once
						have_request = false;
						this->manager->clear_remote_serial();
					}
					else if(((type == BMP_TYPE_NACK) || (type == BMP_TYPE_TOP_NACK)) && is_slave) {
						buffer[5] = BMP_TYPE_NACK; // Same layout
						if(bmp_parse_nack(buffer, (size_t)received, &nack_frame, missing))
							this->repair((type == BMP_TYPE_NACK) ? this->bottom : this->top, nack_frame, missing);
					}
				}
				FD_ZERO(&readable);
				FD_SET(sock, &readable);
				timeout.tv_sec = 0;
				timeout.tv_usec = 0;
			}
		}
		else
			std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms));

		cfg = this->manager->get_config();
		refresh_slave();
		const int interval_ms = std::min(std::max(cfg.mirror_interval_ms, MIN_MIRROR_INTERVAL_MS), MAX_MIRROR_INTERVAL_MS);

		// Is a 3DS connected? It is while it keeps asking
		const auto after = mirror_clock::now();
		const bool asked_recently = slave_valid && have_request && ((after - last_request) <= std::chrono::milliseconds(BMP_CONNECTED_TIMEOUT_MS));
		const bool connected = asked_recently;

		// While a slave 3DS is connected it sends the inputs to the controlled 3DS, so this program must not
		if(connected != slave_paused_input) {
			slave_paused_input = connected;
			this->manager->set_slave_pause(connected);
		}

		this->manager->set_menu_peer(connected && this->fast_peer.load()); // Only the Android client shows menus

		// Mouse mode and window clicks, for clients that understand it: on change, and 5 times a second
		if(connected && this->fast_peer.load() && (sock != MIRROR_INVALID_SOCK)) {
			const TouchState touch = this->manager->get_touch();
			uint8_t state[14] = {0};
			bmp_write_common(state, BMP_TYPE_STATE);
			state[8] = (this->manager->is_mouse_mode_active() ? 1 : 0) | (touch.pressed ? 2 : 0) | (this->manager->is_motion_user_off() ? 4 : 0) | (this->manager->get_touch_keys().mode ? 8 : 0);
			bmp_put16(state + 10, (uint16_t)std::max(touch.x, 0));
			bmp_put16(state + 12, (uint16_t)std::max(touch.y, 0));
			if((memcmp(state, last_state, sizeof(state)) != 0) || (after - last_state_time >= std::chrono::milliseconds(200))) {
				sendto(sock, (const char*)state, sizeof(state), 0, (const sockaddr*)&peer, sizeof(peer));
				memcpy(last_state, state, sizeof(state));
				last_state_time = after;
			}
		}

		const bool send_bottom = connected && !(peer_flags & BMP_REQ_NO_BOTTOM);
		const bool send_top = connected && (peer_flags & BMP_REQ_TOP) && this->fast_peer.load() && this->jpeg_peer.load();
		this->audio_wanted = connected && (peer_flags & BMP_REQ_AUDIO);
		this->schedule(this->bottom, send_bottom, after, interval_ms);
		this->schedule(this->top, send_top, after, interval_ms);
		const bool no_video = (this->bottom.wanted.load() && (after - this->bottom.wanted_since > NO_VIDEO_AFTER)) || (this->top.wanted.load() && (after - this->top.wanted_since > NO_VIDEO_AFTER));

		MirrorStatus new_status;
		if(port_in_use)
			new_status = MirrorStatus::PORT_IN_USE;
		else if(!slave_valid && !cfg.mirror_auto_ip)
			new_status = MirrorStatus::NO_HOST_SET;
		else if(!connected)
			new_status = MirrorStatus::WAITING;
		else if(no_video)
			new_status = MirrorStatus::NO_VIDEO;
		else
			new_status = MirrorStatus::SENDING;
		{
			std::lock_guard<std::mutex> lock(this->mtx);
			this->status = new_status;
			this->status_ip = cfg.mirror_ip;
		}
	}

	this->bottom.wanted = false;
	this->top.wanted = false;
	{
		// Under the lock, so the audio thread isn't using the socket while it gets closed
		std::lock_guard<std::mutex> lock(this->mtx);
		this->audio_wanted = false;
		this->shared_socket = (long long)MIRROR_INVALID_SOCK;
	}
	if(slave_paused_input)
		this->manager->set_menu_peer(false);
		this->manager->set_slave_pause(false); // (this program takes its inputs back when it stops)
	if(sock != MIRROR_INVALID_SOCK) {
		// Give the sender thread a moment to leave a send in progress
		for(int i = 0; i < 200; i++) {
			{
				std::lock_guard<std::mutex> lock(this->mtx);
				if((!this->bottom.sending) && (!this->top.sending))
					break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		mirror_close_socket(sock);
	}
}

}
