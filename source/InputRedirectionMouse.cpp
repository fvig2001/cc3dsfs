#include "InputRedirection.hpp"

// The virtual mouse of Input Redirection: lets a controller move the system cursor and click. It needs /dev/uinput,
// which only exists on Linux (and a user allowed to use it: on a Raspberry Pi, add the user to the "input" group
// or add a udev rule giving access to uinput).

#if defined(__linux__)

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <thread>
#include <unistd.h>

namespace ir {

namespace {

const int ABSOLUTE_RANGE = 32767;

class UinputMouse : public MouseBackend {
public:
	~UinputMouse() override {
		this->destroy(this->relative_fd);
		this->destroy(this->absolute_fd);
	}

	bool open(std::string &error) override {
		int fd = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK);
		if(fd < 0)
			fd = ::open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
		if(fd < 0) {
			if(errno == EACCES || errno == EPERM)
				error = "no permission to use /dev/uinput (add your user to the input group, or give access to /dev/uinput with a udev rule)";
			else if(errno == ENOENT)
				error = "/dev/uinput not found (is the uinput kernel module loaded? try: sudo modprobe uinput)";
			else
				error = std::string("could not open /dev/uinput: ") + strerror(errno);
			return false;
		}
		this->relative_fd = fd;
		bool ok = ioctl(fd, UI_SET_EVBIT, EV_KEY) >= 0 && ioctl(fd, UI_SET_EVBIT, EV_REL) >= 0 && ioctl(fd, UI_SET_EVBIT, EV_SYN) >= 0;
		ok = ok && ioctl(fd, UI_SET_KEYBIT, BTN_LEFT) >= 0 && ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT) >= 0 && ioctl(fd, UI_SET_KEYBIT, BTN_MIDDLE) >= 0;
		ok = ok && ioctl(fd, UI_SET_RELBIT, REL_X) >= 0 && ioctl(fd, UI_SET_RELBIT, REL_Y) >= 0 && ioctl(fd, UI_SET_RELBIT, REL_WHEEL) >= 0;
		if(ok) {
			struct uinput_setup setup;
			memset(&setup, 0, sizeof(setup));
			setup.id.bustype = BUS_VIRTUAL;
			setup.id.vendor = 0x1209;
			setup.id.product = 0x3D5C;
			snprintf(setup.name, UINPUT_MAX_NAME_SIZE, "cc3dsfs virtual mouse");
			ok = ioctl(fd, UI_DEV_SETUP, &setup) >= 0 && ioctl(fd, UI_DEV_CREATE) >= 0;
		}
		if(!ok) {
			error = std::string("could not create the virtual mouse: ") + strerror(errno);
			this->destroy(this->relative_fd);
			return false;
		}

		// A second device, only to put the cursor at a given position: a relative mouse can't do that reliably, since
		// the system speeds up or slows down relative movements. It looks like a pointing tablet (absolute position
		// and a button), which desktops accept like a mouse.
		int afd = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK);
		if(afd < 0)
			afd = ::open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
		if(afd >= 0) {
			this->absolute_fd = afd;
			bool aok = ioctl(afd, UI_SET_EVBIT, EV_KEY) >= 0 && ioctl(afd, UI_SET_EVBIT, EV_ABS) >= 0 && ioctl(afd, UI_SET_EVBIT, EV_SYN) >= 0;
			aok = aok && ioctl(afd, UI_SET_KEYBIT, BTN_LEFT) >= 0 && ioctl(afd, UI_SET_ABSBIT, ABS_X) >= 0 && ioctl(afd, UI_SET_ABSBIT, ABS_Y) >= 0;
			if(aok) {
				struct uinput_abs_setup abs_setup;
				memset(&abs_setup, 0, sizeof(abs_setup));
				abs_setup.code = ABS_X;
				abs_setup.absinfo.minimum = 0;
				abs_setup.absinfo.maximum = ABSOLUTE_RANGE;
				aok = ioctl(afd, UI_ABS_SETUP, &abs_setup) >= 0;
				abs_setup.code = ABS_Y;
				aok = aok && ioctl(afd, UI_ABS_SETUP, &abs_setup) >= 0;
				struct uinput_setup setup;
				memset(&setup, 0, sizeof(setup));
				setup.id.bustype = BUS_VIRTUAL;
				setup.id.vendor = 0x1209;
				setup.id.product = 0x3D5D;
				snprintf(setup.name, UINPUT_MAX_NAME_SIZE, "cc3dsfs virtual pointer");
				aok = aok && ioctl(afd, UI_DEV_SETUP, &setup) >= 0 && ioctl(afd, UI_DEV_CREATE) >= 0;
			}
			if(!aok)
				this->destroy(this->absolute_fd); // Moving the cursor to the bottom screen won't work, the mouse still does
		}
		// The desktop needs a moment to notice new devices, events sent before that are lost
		std::this_thread::sleep_for(std::chrono::milliseconds(250));
		return true;
	}

	void move_relative(int dx, int dy) override {
		if(this->relative_fd < 0)
			return;
		this->emit(this->relative_fd, EV_REL, REL_X, dx);
		this->emit(this->relative_fd, EV_REL, REL_Y, dy);
		this->emit(this->relative_fd, EV_SYN, SYN_REPORT, 0);
	}

	void set_buttons(bool left, bool right) override {
		if(this->relative_fd < 0)
			return;
		this->emit(this->relative_fd, EV_KEY, BTN_LEFT, left ? 1 : 0);
		this->emit(this->relative_fd, EV_KEY, BTN_RIGHT, right ? 1 : 0);
		this->emit(this->relative_fd, EV_SYN, SYN_REPORT, 0);
	}

	void move_absolute(int x, int y, int desktop_width, int desktop_height) override {
		if((this->absolute_fd < 0) || (desktop_width < 2) || (desktop_height < 2))
			return;
		x = (x < 0) ? 0 : ((x >= desktop_width) ? (desktop_width - 1) : x);
		y = (y < 0) ? 0 : ((y >= desktop_height) ? (desktop_height - 1) : y);
		this->emit(this->absolute_fd, EV_ABS, ABS_X, (int)(((long long)x * ABSOLUTE_RANGE) / (desktop_width - 1)));
		this->emit(this->absolute_fd, EV_ABS, ABS_Y, (int)(((long long)y * ABSOLUTE_RANGE) / (desktop_height - 1)));
		this->emit(this->absolute_fd, EV_SYN, SYN_REPORT, 0);
	}

private:
	int relative_fd = -1;
	int absolute_fd = -1;

	static void emit(int fd, int type, int code, int value) {
		struct input_event event;
		memset(&event, 0, sizeof(event));
		event.type = (unsigned short)type;
		event.code = (unsigned short)code;
		event.value = value;
		ssize_t written = ::write(fd, &event, sizeof(event));
		(void)written; // A full queue just drops the event
	}

	static void destroy(int &fd) {
		if(fd >= 0) {
			ioctl(fd, UI_DEV_DESTROY);
			::close(fd);
			fd = -1;
		}
	}
};

}

MouseBackend *create_system_mouse_backend() {
	return new UinputMouse();
}

}

#else

namespace ir {

MouseBackend *create_system_mouse_backend() {
	return nullptr;
}

}

#endif
