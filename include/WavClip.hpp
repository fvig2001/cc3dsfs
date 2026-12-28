#ifndef __WAVCLIP_HPP
#define __WAVCLIP_HPP

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace ir {

struct WavClip {
	std::vector<int16_t> samples; // Mono
	uint32_t rate = 0;
};

// 16 bit PCM WAV, mono or stereo (mixed down), at most 10 MB
inline bool load_wav(const std::string &path, WavClip &clip) {
	std::ifstream file(path, std::ios::binary);
	if(!file)
		return false;
	std::vector<uint8_t> d((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	if((d.size() < 12) || (d.size() > 10000000) || memcmp(d.data(), "RIFF", 4) || memcmp(d.data() + 8, "WAVE", 4))
		return false;
	auto le16 = [&](size_t i) { return (uint32_t)(d[i] | (d[i + 1] << 8)); };
	auto le32 = [&](size_t i) { return le16(i) | (le16(i + 2) << 16); };
	uint32_t channels = 0, rate = 0;
	for(size_t pos = 12; pos + 8 <= d.size();) {
		const size_t size = le32(pos + 4), body = pos + 8;
		if(size > d.size() - body)
			return false;
		if(!memcmp(d.data() + pos, "fmt ", 4) && (size >= 16)) {
			if((le16(body) != 1) || (le16(body + 14) != 16))
				return false;
			channels = le16(body + 2);
			rate = le32(body + 4);
		}
		else if(!memcmp(d.data() + pos, "data", 4)) {
			if((channels < 1) || (channels > 2) || (rate < 8000) || (rate > 192000))
				return false;
			clip.rate = rate;
			clip.samples.clear();
			for(size_t i = body; i + 2 * channels <= body + size; i += 2 * channels) {
				int sum = 0;
				for(uint32_t c = 0; c < channels; c++)
					sum += (int16_t)le16(i + 2 * c);
				clip.samples.push_back((int16_t)(sum / (int)channels));
			}
			return !clip.samples.empty();
		}
		pos = body + size + (size & 1);
	}
	return false;
}

}

#endif
