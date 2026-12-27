#include "SerialPad.hpp"

#if defined(__unix__) || defined(__APPLE__)

#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <sys/file.h>
#include <termios.h>
#include <unistd.h>

namespace ir {
namespace {

using clk = std::chrono::steady_clock;
using std::chrono::milliseconds;

class SerialPad : public SerialSink {
public:
	SerialPad() {
		if(pipe(this->wake) != 0)
			this->wake[0] = this->wake[1] = -1;
		for(int end : this->wake)
			if(end >= 0)
				fcntl(end, F_SETFL, O_NONBLOCK);
		this->worker = std::thread(&SerialPad::run, this);
	}
	~SerialPad() override {
		this->running = false;
		this->poke();
		this->worker.join();
		for(int end : this->wake)
			if(end >= 0)
				::close(end);
	}
	void configure(bool new_enabled, const std::string &new_port, bool new_ds_mode) override {
		std::lock_guard<std::mutex> lock(this->mtx);
		if((new_enabled == this->enabled) && (new_port == this->port) && (new_ds_mode == this->ds_mode))
			return;
		this->enabled = new_enabled;
		this->port = new_port;
		this->ds_mode = new_ds_mode;
		this->poke();
	}
	bool connected() const override { return this->up.load(); }
	void set_local(const SerialState &state) override {
		std::lock_guard<std::mutex> lock(this->mtx);
		this->local = state;
		this->changed();
	}
	void set_remote(const SerialState &state, uint32_t seq) override {
		std::lock_guard<std::mutex> lock(this->mtx);
		const auto now = clk::now();
		if((now - this->remote_time < REMOTE_TIMEOUT) && ((int32_t)(seq - this->remote_seq) <= 0))
			return;
		this->remote = state;
		this->remote_seq = seq;
		this->remote_time = now;
		this->changed();
	}
	void clear_remote() override {
		std::lock_guard<std::mutex> lock(this->mtx);
		this->remote = SerialState();
		this->remote_time = clk::time_point();
		this->changed();
	}

private:
	static constexpr milliseconds REMOTE_TIMEOUT{500};

	void poke() {
		const char c = 0;
		if(this->wake[1] >= 0 && write(this->wake[1], &c, 1) < 0) {} // Full pipe: already awake
	}
	// Local and remote together: buttons of both, the stick which is pushed further. Caller holds mtx.
	SerialState merged() {
		SerialState out = this->local;
		if(clk::now() - this->remote_time < REMOTE_TIMEOUT) {
			out.mask |= this->remote.mask;
			if(this->remote.x * this->remote.x + this->remote.y * this->remote.y > out.x * out.x + out.y * out.y) {
				out.x = this->remote.x;
				out.y = this->remote.y;
			}
		}
		return out;
	}
	// Every change is queued, so a short tap is not lost if the thread is late. Caller holds mtx.
	void changed() {
		const SerialState now = this->merged();
		if(now == this->last_queued)
			return;
		this->last_queued = now;
		if(this->queue.size() >= 32)
			this->queue.pop_front();
		this->queue.push_back(now);
		this->poke();
	}

	static std::vector<std::string> candidates(const std::string &wanted) {
		if(!wanted.empty())
			return {wanted};
		std::vector<std::string> found;
		// Only Pico-named devices: probing every serial port could upset other hardware
		for(const char *pattern : {"/dev/serial/by-id/*Raspberry_Pi_Pico*", "/dev/serial/by-id/*RP2040*", "/dev/cu.usbmodem*"}) {
			glob_t g;
			if(glob(pattern, 0, NULL, &g) == 0)
				for(size_t i = 0; i < g.gl_pathc; i++)
					found.push_back(g.gl_pathv[i]);
			globfree(&g);
		}
		return found;
	}
	static int open_port(const std::string &path) {
		const int fd = ::open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
		if(fd < 0)
			return -1;
		termios t;
		if((flock(fd, LOCK_EX | LOCK_NB) != 0) || (tcgetattr(fd, &t) != 0)) {
			::close(fd);
			return -1;
		}
		cfmakeraw(&t);
		t.c_cflag |= CLOCAL | CREAD | HUPCL; // HUPCL: DTR drops on close, the pad then releases everything
		cfsetispeed(&t, B115200);
		cfsetospeed(&t, B115200);
		tcsetattr(fd, TCSANOW, &t);
		tcflush(fd, TCIOFLUSH);
		return fd;
	}
	static bool send(int fd, const std::string &line) {
		return write(fd, line.data(), line.size()) == (ssize_t)line.size();
	}
	static std::string state_line(const SerialState &s) {
		char text[32];
		snprintf(text, sizeof(text), "S %04X %d %d\n", s.mask, s.x, s.y);
		return text;
	}

	void run() {
		int fd = -1;
		size_t next_candidate = 0;
		std::string opened_wanted, rx;
		int sent_ds = -1;
		SerialState sent;
		clk::time_point next_open{}, next_query{}, last_reply{}, last_send{};
		auto drop = [&](bool release) {
			if(fd >= 0) {
				if(release)
					send(fd, "Z\n");
				::close(fd);
			}
			fd = -1;
			this->up = false;
			rx.clear();
		};
		while(this->running.load()) {
			bool on, ds;
			std::string wanted;
			{
				std::lock_guard<std::mutex> lock(this->mtx);
				on = this->enabled;
				wanted = this->port;
				ds = this->ds_mode;
			}
			const auto now = clk::now();
			if((fd >= 0) && (!on || (wanted != opened_wanted)))
				drop(true);
			if((fd < 0) && on && (now >= next_open)) {
				const std::vector<std::string> paths = candidates(wanted);
				if(!paths.empty())
					fd = open_port(paths[next_candidate++ % paths.size()]);
				next_open = now + milliseconds(1000);
				opened_wanted = wanted;
				sent_ds = -1;
				next_query = now;
				last_reply = now;
			}
			if(fd >= 0) {
				bool ok = true;
				if(now >= next_query) {
					ok = send(fd, "C?\n");
					next_query = now + milliseconds(500);
				}
				char buf[64];
				ssize_t n;
				while((n = read(fd, buf, sizeof(buf))) > 0 && rx.size() < 512)
					rx.append(buf, (size_t)n);
				size_t end;
				while((end = rx.find('\n')) != std::string::npos) {
					int state;
					if(sscanf(rx.c_str(), "C %d", &state) == 1) {
						this->up = (state == 1);
						last_reply = now;
					}
					rx.erase(0, end + 1);
				}
				if(rx.size() >= 512)
					rx.clear();
				if(!ok || (now - last_reply > milliseconds(2000)))
					drop(false); // Unplugged, or not the pad
			}
			std::deque<SerialState> pending;
			SerialState current;
			{
				std::lock_guard<std::mutex> lock(this->mtx);
				this->changed(); // Notices a remote which went silent
				pending.swap(this->queue);
				current = this->merged();
			}
			if((fd >= 0) && this->up.load()) {
				bool ok = true;
				if(sent_ds != (int)ds) {
					ok = send(fd, ds ? "DS 1\n" : "DS 0\n");
					sent_ds = ds;
					last_send = clk::time_point(); // Also send the state
				}
				for(const SerialState &s : pending)
					if(s != sent) {
						ok = ok && send(fd, state_line(s));
						sent = s;
						last_send = now;
					}
				if((current != sent) || (now - last_send > milliseconds(200))) {
					ok = ok && send(fd, state_line(current));
					sent = current;
					last_send = now;
				}
				if(!ok)
					drop(false);
			}
			pollfd fds[2] = {{this->wake[0], POLLIN, 0}, {fd, POLLIN, 0}};
			poll(fds, 2, 50);
			char skip[64];
			while(read(this->wake[0], skip, sizeof(skip)) > 0) {}
			if(fds[1].revents & (POLLERR | POLLHUP))
				drop(false);
		}
		drop(true);
	}

	std::mutex mtx;
	std::thread worker;
	std::atomic<bool> running{true}, up{false};
	int wake[2] = {-1, -1};
	bool enabled = false, ds_mode = false;
	std::string port;
	SerialState local, remote, last_queued;
	std::deque<SerialState> queue;
	uint32_t remote_seq = 0;
	clk::time_point remote_time{};
};

constexpr milliseconds SerialPad::REMOTE_TIMEOUT;

}

SerialSink *create_serial_pad() { return new SerialPad(); }

}

#else

namespace ir {
SerialSink *create_serial_pad() { return nullptr; }
}

#endif
