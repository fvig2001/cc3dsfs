#include "BottomMirror.hpp"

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
	const int rotation = ((base_rotation % 360) + 360) % 360;
	if((rotation != 0) && (rotation != 90) && (rotation != 180) && (rotation != 270))
		return false;
	const bool vertical = (rotation == 90) || (rotation == 270);
	const int region_width = vertical ? BMP_HEIGHT : BMP_WIDTH;
	const int region_height = vertical ? BMP_WIDTH : BMP_HEIGHT;
	if((frame == NULL) || (stride <= 0) || (region_x < 0) || (region_y < 0))
		return false;
	if((region_x + region_width > stride) || ((size_t)(region_y + region_height) * (size_t)stride > frame_pixels))
		return false;

	// The windows draw the stored picture turned by -rotation (counter clockwise). That gives, for the pixel (x, y) of
	// the upright picture, the position (bx, by) it is stored at inside the region.
	for(int y = 0; y < BMP_HEIGHT; y++) {
		for(int x = 0; x < BMP_WIDTH; x++) {
			int bx, by;
			switch(rotation) {
				case 90:
					bx = (BMP_HEIGHT - 1) - y;
					by = x;
					break;
				case 180:
					bx = (BMP_WIDTH - 1) - x;
					by = (BMP_HEIGHT - 1) - y;
					break;
				case 270:
					bx = y;
					by = (BMP_WIDTH - 1) - x;
					break;
				default:
					bx = x;
					by = y;
					break;
			}
			const size_t index = (size_t)(region_y + by) * (size_t)stride + (size_t)(region_x + bx);
			out[y * BMP_WIDTH + x] = read_pixel_rgb565(frame, index, format);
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
static bool send_fragments(mirror_socket_t sock, const sockaddr_in &peer, uint32_t frame_id, const uint8_t *bytes, bool all, const uint8_t missing[16], std::chrono::microseconds burst_period) {
	uint8_t packet[BMP_MAX_PACKET_SIZE];
	mirror_clock::time_point next_burst = mirror_clock::now() + burst_period;
	int in_burst = 0;
	for(int index = 0; index < BMP_FRAGMENTS_PER_FRAME; index++) {
		if(!all && !(missing[index >> 3] & (1 << (index & 7))))
			continue;
		const size_t offset = (size_t)index * BMP_FRAGMENT_PAYLOAD;
		const size_t length = std::min((size_t)BMP_FRAGMENT_PAYLOAD, (size_t)BMP_FRAME_BYTES - offset);
		bmp_fragment_t fragment;
		fragment.frame_id = frame_id;
		fragment.index = (uint16_t)index;
		fragment.count = BMP_FRAGMENTS_PER_FRAME;
		fragment.width = BMP_WIDTH;
		fragment.height = BMP_HEIGHT;
		fragment.format = BMP_FORMAT_RGB565;
		fragment.payload_len = (uint16_t)length;
		bmp_write_fragment_header(packet, &fragment);
		memcpy(packet + BMP_FRAGMENT_HEADER_SIZE, bytes + offset, length);
		if(!send_datagram(sock, peer, packet, (int)(BMP_FRAGMENT_HEADER_SIZE + length)))
			return false;

		if(++in_burst == FRAGMENTS_PER_BURST) {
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

BottomMirror::BottomMirror() {
	memset(this->frame_bytes, 0, sizeof(this->frame_bytes));
	memset(this->picture_bytes, 0, sizeof(this->picture_bytes));
	memset(this->resend_missing, 0, sizeof(this->resend_missing));
}

BottomMirror::~BottomMirror() {
	this->stop();
}

void BottomMirror::start(Manager *manager) {
	if(this->running.load())
		return;
	this->manager = manager;
	this->running = true;
	this->worker = std::thread(&BottomMirror::thread_main, this);
	this->sender = std::thread(&BottomMirror::sender_main, this);
}

void BottomMirror::stop() {
	if(!this->running.exchange(false))
		return;
	this->send_cv.notify_all();
	if(this->worker.joinable())
		this->worker.join();
	if(this->sender.joinable())
		this->sender.join();
	this->frame_wanted = false;
}

void BottomMirror::submit_frame(const uint16_t *pixels) {
	std::lock_guard<std::mutex> lock(this->mtx);
	// Always little endian on the wire, whatever this machine is
	for(int i = 0; i < BMP_WIDTH * BMP_HEIGHT; i++) {
		this->frame_bytes[i * 2] = (uint8_t)(pixels[i] & 0xFF);
		this->frame_bytes[i * 2 + 1] = (uint8_t)(pixels[i] >> 8);
	}
	this->frame_ready = true;
	this->frame_wanted = false;
}

MirrorStatus BottomMirror::get_status() const {
	std::lock_guard<std::mutex> lock(this->mtx);
	return this->status;
}

bool BottomMirror::is_relaying() const {
	std::lock_guard<std::mutex> lock(this->mtx);
	return this->relaying;
}

std::string BottomMirror::status_text(MirrorStatus status, const std::string &ip) {
	switch(status) {
		case MirrorStatus::DISABLED:
			return "Bottom screen mirror: off";
		case MirrorStatus::NO_HOST_SET:
			return "Bottom screen mirror: no slave 3DS address set";
		case MirrorStatus::WAITING:
			return "Bottom screen mirror: waiting for the 3DS at " + ip;
		case MirrorStatus::SENDING:
			return "Bottom screen mirror: sending to " + ip;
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
void BottomMirror::sender_main() {
	std::unique_lock<std::mutex> lock(this->mtx);
	while(this->running.load()) {
		this->send_cv.wait(lock, [this]{ return (!this->running.load()) || this->send_pending || this->resend_pending; });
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
		const uint32_t frame_id = this->picture_id;
		if(this->send_pending) {
			all = true;
			memset(missing, 0, sizeof(missing));
			this->send_pending = false;
			this->resend_pending = false; // Everything is sent anyway
			memset(this->resend_missing, 0, sizeof(this->resend_missing));
		}
		else {
			memcpy(missing, this->resend_missing, sizeof(missing));
			memset(this->resend_missing, 0, sizeof(this->resend_missing));
			this->resend_pending = false;
			for(int i = 0; i < BMP_FRAGMENTS_PER_FRAME; i++)
				repaired += (missing[i >> 3] >> (i & 7)) & 1;
		}
		const std::chrono::microseconds burst_period(this->burst_period_us.load());
		this->sending = true;
		lock.unlock();
		if(sock != MIRROR_INVALID_SOCK)
			send_fragments(sock, peer, frame_id, this->picture_bytes, all, missing, burst_period);
		lock.lock();
		this->sending = false;
		// Time for the 3DS to ask for what it didn't get before the next picture makes it give up on this one. After a
		// repair, the 3DS waits for it to arrive before it asks again: the next picture must wait for that too.
		const auto hold_end = mirror_clock::now() + std::chrono::milliseconds(all ? BMP_REPAIR_HOLD_MS : (BMP_REPAIR_HOLD_NACK_MS + BMP_REPAIR_HOLD_PER_FRAGMENT_MS * repaired));
		if(hold_end > this->hold_until)
			this->hold_until = hold_end;
	}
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

	bool have_sequence = false;
	uint32_t last_sequence = 0;
	mirror_clock::time_point last_input_accepted{};
	bool relaying_now = false;

	mirror_clock::time_point next_due = mirror_clock::now();
	mirror_clock::time_point wanted_since{};
	uint32_t frame_id = 0;
	int missing_in_picture = 0; // Fragments the 3DS asked for again since the last picture was handed over

	while(this->running.load()) {
		Config cfg = this->manager->get_config();
		const auto now = mirror_clock::now();

		// The socket is always open (a 3DS asks whether the picture is wanted even while it is off here)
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
				have_sequence = false;
			}
		};
		refresh_slave();

		// Wait for something to arrive, but not long if a picture is due or being waited for
		int timeout_ms = 50;
		if(this->frame_wanted.load())
			timeout_ms = 2;
		else if(cfg.mirror_enabled && have_request && (next_due > now))
			timeout_ms = (int)std::max<long long>(1, std::min<long long>(50, std::chrono::duration_cast<std::chrono::milliseconds>(next_due - now).count()));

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
				uint8_t buffer[128];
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
					if((!is_slave) && (type == BMP_TYPE_REQUEST) && cfg.mirror_enabled && cfg.mirror_auto_ip) {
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
							have_sequence = false;
							is_slave = true;
							std::lock_guard<std::mutex> lock(this->mtx);
							this->notice = std::string("3DS ") + text + " connected: it is now the slave 3DS";
						}
					}
					// Inputs are only taken from the slave 3DS, and only if they have somewhere to go. With the mirror on,
					// this program sends no inputs (see Status::PAUSED): the slave then sends to the 3DS itself.
					const bool can_relay = is_slave && cfg.enabled && !cfg.mirror_enabled && !cfg.ip.empty();
					uint32_t nonce, sequence, nack_frame;
					uint8_t missing[16];
					const uint8_t *input_frame;
					size_t input_size;
					if((type == BMP_TYPE_REQUEST) && bmp_parse_request(buffer, (size_t)received, &nonce)) {
						bmp_reply_t reply;
						reply.nonce = nonce;
						reply.flags = can_relay ? BMP_REPLY_FLAG_RELAY : 0;
						reply.interval_ms = (uint16_t)std::min(std::max(cfg.mirror_interval_ms, MIN_MIRROR_INTERVAL_MS), MAX_MIRROR_INTERVAL_MS);
						reply.width = BMP_WIDTH;
						reply.height = BMP_HEIGHT;
						const bool no_video = this->frame_wanted.load() && (mirror_clock::now() - wanted_since > NO_VIDEO_AFTER);
						if(!cfg.mirror_enabled)
							reply.state = BMP_STATE_DISABLED;
						else if(!is_slave)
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
							have_request = true;
							last_request = mirror_clock::now();
						}
					}
					else if((type == BMP_TYPE_INPUT) && can_relay && bmp_parse_input(buffer, (size_t)received, &sequence, &input_frame, &input_size)) {
						const auto t = mirror_clock::now();
						// Datagrams can arrive out of order: an older one must not undo a newer one
						const bool newer = (!have_sequence) || ((int32_t)(sequence - last_sequence) > 0) || (t - last_input_accepted > std::chrono::seconds(1));
						if(newer) {
							have_sequence = true;
							last_sequence = sequence;
							last_input_accepted = t;
							this->manager->set_remote_frame(input_frame, (int)input_size);
						}
					}
					else if((type == BMP_TYPE_NACK) && is_slave && bmp_parse_nack(buffer, (size_t)received, &nack_frame, missing)) {
						std::lock_guard<std::mutex> lock(this->mtx);
						if(this->have_picture && (nack_frame == this->picture_id) && !this->send_pending) {
							int asked = 0;
							for(int i = 0; i < BMP_FRAGMENTS_PER_FRAME; i++)
								asked += (missing[i >> 3] >> (i & 7)) & 1;
							for(int i = 0; i < 16; i++)
								this->resend_missing[i] |= missing[i];
							this->resend_pending = true;
							// No new picture until the repair has had time to arrive (the 3DS asks again only after that)
							const auto hold_end = mirror_clock::now() + std::chrono::milliseconds(BMP_REPAIR_HOLD_NACK_MS + BMP_REPAIR_HOLD_PER_FRAGMENT_MS * asked);
							if(hold_end > this->hold_until)
								this->hold_until = hold_end;
							missing_in_picture += asked;
							this->send_cv.notify_one();
						}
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
		const bool connected = cfg.mirror_enabled && asked_recently;

		// The inputs of a 3DS that went away must not stay pressed
		const bool relaying_should = asked_recently && cfg.enabled && !cfg.mirror_enabled && !cfg.ip.empty();
		if(relaying_now && !relaying_should)
			this->manager->clear_remote_frame();
		relaying_now = relaying_should;

		bool no_video = false;
		if(connected) {
			std::lock_guard<std::mutex> lock(this->mtx);
			const bool busy = this->send_pending || this->sending || this->resend_pending;
			if(this->frame_ready && !busy && (after >= this->hold_until)) {
				// A picture to send. The thread that sends has its own copy, so the next one can be prepared meanwhile
				memcpy(this->picture_bytes, this->frame_bytes, sizeof(this->picture_bytes));
				this->frame_ready = false;
				this->picture_id = ++frame_id;
				this->have_picture = true;
				// Many repairs for the last picture: the link can't take this speed. Whole pictures: it can take a bit more.
				int period = this->burst_period_us.load();
				if(missing_in_picture > REPAIRS_THAT_MEAN_TOO_FAST)
					period = std::min(BURST_PERIOD_MAX_US, period * 3 / 2);
				else if(missing_in_picture == 0)
					period = std::max(BURST_PERIOD_MIN_US, period * 9 / 10);
				this->burst_period_us = period;
				missing_in_picture = 0;
				this->peer_address_be = peer.sin_addr.s_addr;
				this->peer_port_be = peer.sin_port;
				this->send_pending = true;
				// The interval counts from the start of the previous picture; a slow link just sends back to back
				next_due = after + std::chrono::milliseconds(interval_ms);
				this->send_cv.notify_one();
			}
			else if(!this->frame_wanted.load() && !this->frame_ready && !busy && (after >= next_due) && (after >= this->hold_until)) {
				wanted_since = after;
				this->frame_wanted = true;
			}
			no_video = this->frame_wanted.load() && (after - wanted_since > NO_VIDEO_AFTER);
		}
		else {
			this->frame_wanted = false;
			std::lock_guard<std::mutex> lock(this->mtx);
			this->frame_ready = false;
			next_due = after;
		}

		MirrorStatus new_status;
		if(!cfg.mirror_enabled)
			new_status = MirrorStatus::DISABLED;
		else if(port_in_use)
			new_status = MirrorStatus::PORT_IN_USE;
		else if(!slave_valid)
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
			this->relaying = relaying_now;
		}
	}

	this->frame_wanted = false;
	this->shared_socket = (long long)MIRROR_INVALID_SOCK;
	if(relaying_now)
		this->manager->clear_remote_frame();
	this->send_cv.notify_all();
	if(sock != MIRROR_INVALID_SOCK) {
		// Give the sender thread a moment to leave a send in progress
		for(int i = 0; i < 200; i++) {
			{
				std::lock_guard<std::mutex> lock(this->mtx);
				if(!this->sending)
					break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		mirror_close_socket(sock);
	}
}

}
