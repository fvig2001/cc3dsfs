#ifndef __MICGAIN_HPP
#define __MICGAIN_HPP

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace ir {

// Gain followed by a peak limiter: turns down at once for a loud sample, recovers over about 150 ms.
struct MicGain {
	float level = 1.0f; // Limiter attenuation, 1 = none

	void apply(int16_t *samples, size_t count, uint32_t rate, int gain_db) {
		if(gain_db <= 0) {
			level = 1.0f;
			return;
		}
		const float gain = std::pow(10.0f, gain_db / 20.0f);
		const float release = 1.0f / (0.15f * (float)rate);
		const float ceiling = 29200.0f; // About -1 dBFS
		for(size_t i = 0; i < count; i++) {
			const float v = samples[i] * gain;
			level += (1.0f - level) * release;
			if(std::fabs(v) * level > ceiling)
				level = ceiling / std::fabs(v);
			samples[i] = (int16_t)std::lround(v * level);
		}
	}
};

}

#endif
