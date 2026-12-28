#ifndef __MICOUTPUT_HPP
#define __MICOUTPUT_HPP

// Plays the microphone sent by the Android client on an audio output of its own choosing.
// SFML plays everything on a single global device, so this uses miniaudio directly.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ir {

class MicOutput {
public:
	MicOutput();
	~MicOutput();
	// Mono 16 bit samples. device: name of the output, empty for the system default.
	// If the named output isn't there, nothing is played (never fall back to the speakers).
	void push(const std::string &device, const int16_t *samples, size_t count, uint32_t rate);
	// Plays a sound once on the same output, mixed with the microphone. May be called from another thread.
	void play(const std::string &device, const std::vector<int16_t> &samples, uint32_t rate);
	static std::vector<std::string> list_devices();
private:
	struct Impl;
	Impl *impl;
};

}
#endif
