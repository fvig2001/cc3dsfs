#ifndef __BOTTOMMIRROR_HPP
#define __BOTTOMMIRROR_HPP

// Bottom screen mirror: sends the picture of the 3DS bottom screen that is being captured to a second 3DS (the
// "3DS slave console") that runs the Input Redirection Client, so the person using that 3DS can see where to touch.
//
// The protocol is described in BottomMirrorProtocol.h (shared with the 3DS client):
//  - the slave 3DS asks (UDP request to port 4952 of this PC) once a second whether the picture is being sent;
//  - while it keeps asking, and its address is the one set as "slave 3DS IP", the picture is sent to it as
//    320x240 RGB565 fragments every `mirror_interval_ms` milliseconds. Fragments that get lost are sent again when
//    the 3DS asks for them.
//  - there is no switch here: the 3DS decides. The first 3DS that asks while no slave is connected becomes the slave
//    (its address is saved as the slave address, unless the automatic choice is turned off), and while a slave is
//    connected the input redirection of this program is paused (see Manager::set_slave_pause): the slave 3DS sends the
//    inputs to the controlled 3DS itself, and two senders would overwrite each other. When the slave says goodbye or
//    stops asking, everything resumes by itself.
// The bottom screen doesn't have to be visible in any window: the picture is taken from the captured frame.
//
// Like InputRedirection.hpp, this file doesn't depend on SFML so its logic can be unit tested alone.

#include "MicGain.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "BottomMirrorProtocol.h"
#include "InputRedirection.hpp"

namespace ir {

// ---- Pure functions (unit tested) ----

enum class MirrorPixelFormat { RGB888, BGR888, RGB565, BGR565 };

// Size of one row (in pixels) of the buffer a captured 3DS frame is stored in. It is the same computation the
// windows use to put the frame in their textures.
int mirror_frame_stride(bool is_3d, bool continuous_3d, int base_rotation);

// Where the bottom screen starts inside the captured frame and how big it is there. For devices whose picture is
// stored turned by 90 or 270 degrees x and y are swapped, as the windows do. bot_x/bot_y are the device's
// bot_screen_x/bot_screen_y.
void mirror_bottom_region(int base_rotation, int bot_x, int bot_y, int &region_x, int &region_y, int &region_width, int &region_height);

// Turns the bottom screen of a captured frame into an upright 320x240 picture (row by row, top left first) of RGB565
// values in out. base_rotation is the device's (0, 90, 180 or 270; the windows draw the frame turned by minus that).
// frame_pixels is the number of pixels the frame buffer holds. Returns false if the region doesn't fit in it.
bool mirror_extract_bottom_screen(const uint8_t *frame, size_t frame_pixels, MirrorPixelFormat format, int stride, int region_x, int region_y, int base_rotation, uint16_t out[BMP_WIDTH * BMP_HEIGHT]);

// Same, for any screen: out receives width x height upright pixels. col_step/row_step skip stored columns/rows,
// which is how one eye of an interleaved 3D picture is taken.
bool mirror_extract_screen(const uint8_t *frame, size_t frame_pixels, MirrorPixelFormat format, int stride, int region_x, int region_y, int base_rotation, int width, int height, int col_step, int row_step, uint16_t *out);

enum class MirrorStatus {
	WAITING,        // No slave 3DS connected: waiting for one to ask
	NO_HOST_SET,    // Nothing can connect: the automatic slave address is off and no address is set
	SENDING,        // The slave 3DS is connected and the picture is being sent
	NO_VIDEO,       // The slave 3DS is connected, but there is no 3DS video to send
	PORT_IN_USE     // The UDP port couldn't be opened
};

// Owns the thread that talks to the slave 3DS. Settings come from the Input Redirection config (mirror_enabled,
// mirror_ip, mirror_interval_ms).
class BottomMirror {
public:
	BottomMirror();
	~BottomMirror();
	// The manager is only used to read the config; it has to outlive this object.
	void start(Manager *manager);
	void stop();
	// Receives the slave's microphone (output device name, mono samples, count, rate). Set before start().
	using MicSink = std::function<void(const std::string&, const int16_t*, size_t, uint32_t)>;
	void set_mic_sink(MicSink sink) { this->mic_sink = sink; }

	// Called by the thread that converts the captured frames. When it returns true, a picture is needed: build it
	// (mirror_extract_bottom_screen) from the frame at hand and pass it to submit_frame(). A cheap atomic read.
	bool wants_frame() const { return this->bottom.wanted.load(); }
	// pixels: 320x240 RGB565 values, upright, row by row. Ownership stays with the caller.
	void submit_frame(const uint16_t *pixels) { this->submit(this->bottom, pixels); }
	// Same for the top screen (400x240), only asked for by clients which request it
	bool wants_top_frame() const { return this->top.wanted.load(); }
	void submit_top_frame(const uint16_t *pixels) { this->submit(this->top, pixels); }
	// The part of the screen to send, as the windows crop it. Only used for clients that ask for cropped pictures
	void set_crop(bool is_top, int x, int y, int width, int height) {
		std::lock_guard<std::mutex> lock(this->mtx);
		ScreenStream &s = is_top ? this->top : this->bottom;
		s.crop_x = x; s.crop_y = y; s.crop_w = width; s.crop_h = height;
	}
	// Captured audio: interleaved stereo, count is the number of int16 values. Called by the audio thread.
	bool wants_audio() const { return this->audio_wanted.load(); }
	void submit_audio(const int16_t *samples, size_t count, uint32_t sample_rate);

	MirrorStatus get_status() const;
	// Something worth telling the user (a 3DS became the slave): returns true once per message
	bool consume_notice(std::string &text);
	// Time between two groups of fragments, in microseconds. It grows when the 3DS keeps asking for fragments again (the
	// link can't take that speed) and shrinks back when it stops.
	int get_burst_period_us() const { return this->bottom.burst_period_us.load(); }
	// Returns true (once) if the status changed since the last call, and fills in the new text.
	bool consume_status_change(MirrorStatus &new_status, std::string &text);
	static std::string status_text(MirrorStatus status, const std::string &ip);

private:
	// One screen being sent. Each has its own sending thread, so one doesn't slow the other down.
	struct ScreenStream {
		ScreenStream(int width, int height, uint8_t fragment_type) : width(width), height(height), fragment_type(fragment_type), frame_bytes((size_t)width * height * BMP_BYTES_PER_PIXEL), picture_bytes(frame_bytes.size()) {}
		const int width, height;
		const uint8_t fragment_type;
		std::atomic<bool> wanted{false};
		int crop_x = 0, crop_y = 0, crop_w = 0, crop_h = 0; // Asked for
		struct Rect { int x, y, w, h; };
		Rect frame_rect{0, 0, 0, 0}, picture_rect{0, 0, 0, 0}; // What the two buffers hold
		std::atomic<int> burst_period_us{3000};
		// Everything below is guarded by mtx
		std::vector<uint8_t> frame_bytes;   // Written by submit(), little endian
		bool frame_ready = false;
		std::vector<uint8_t> picture_bytes; // The picture being sent (or last sent, to repair it)
		uint32_t picture_id = 0;
		bool have_picture = false;
		bool send_pending = false;          // A whole new picture
		bool resend_pending = false;        // Only the fragments in resend_missing
		uint8_t resend_missing[16] = {0};
		bool sending = false;
		std::chrono::steady_clock::time_point hold_until{}; // No new picture before this: repairs may still be asked for
		std::condition_variable send_cv;
		std::thread sender;
		// Only used by the listening thread
		std::chrono::steady_clock::time_point next_due{}, wanted_since{};
		int missing_in_picture = 0;         // Fragments asked for again since the last picture was handed over
	};

	std::atomic<bool> crop_peer{false};
	void thread_main();   // Listens: requests, inputs of the 3DS, repair requests; decides when a picture is due
	void sender_main(ScreenStream &stream); // Sends pictures and repairs
	void submit(ScreenStream &stream, const uint16_t *pixels);
	void schedule(ScreenStream &stream, bool enabled, std::chrono::steady_clock::time_point now, int interval_ms);
	void repair(ScreenStream &stream, uint32_t frame_id, const uint8_t missing[16]);

	Manager *manager = nullptr;
	MicSink mic_sink;
	MicGain mic_gain;
	std::thread worker;
	std::atomic<bool> running{false};
	std::atomic<bool> jpeg_peer{false}; // The receiver can decode JPEG pictures
	std::atomic<bool> fast_peer{false}; // The receiver asked for fast pacing (not a 3DS)
	std::atomic<bool> audio_wanted{false};
	std::atomic<long long> shared_socket{-1}; // The socket of the listening thread, also used by the sending threads

	mutable std::mutex mtx;
	ScreenStream bottom{BMP_WIDTH, BMP_HEIGHT, BMP_TYPE_FRAGMENT};
	ScreenStream top{BMP_TOP_WIDTH, BMP_TOP_HEIGHT, BMP_TYPE_TOP_FRAGMENT};
	uint32_t audio_seq = 0;
	uint32_t peer_address_be = 0;
	uint16_t peer_port_be = 0;
	std::string notice;
	MirrorStatus status = MirrorStatus::WAITING;
	MirrorStatus last_reported_status = MirrorStatus::WAITING;
	std::string status_ip;
};

}

#endif
