#ifndef __REMAP_HPP
#define __REMAP_HPP

// Reassignment of ZL, ZR and the right stick directions. It is only set up here: the Android client
// receives it (BMP_TYPE_REMAP) and applies it before sending to the 3DS. No SFML, so it can be tested alone.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

namespace ir {

constexpr int REMAP_SOURCES = 6;
// The values are sent over the network: they must match Remap.kt in the Android client. Only add at the end.
constexpr int REMAP_TARGETS = 25;
inline const char *remap_target_name(int t) {
	static const char *names[REMAP_TARGETS] = {"Default", "None", "A", "B", "Select", "Start", "D-Pad Right", "D-Pad Left",
		"D-Pad Up", "D-Pad Down", "R", "L", "X", "Y", "ZL", "ZR", "R-Stick Up", "R-Stick Down", "R-Stick Left", "R-Stick Right",
		"Circle Up", "Circle Down", "Circle Left", "Circle Right", "Home"};
	return ((t >= 0) && (t < REMAP_TARGETS)) ? names[t] : names[0];
}
inline const char *remap_source_name(int s) {
	static const char *names[REMAP_SOURCES] = {"ZL", "ZR", "R-Stick Up", "R-Stick Down", "R-Stick Left", "R-Stick Right"};
	return names[s];
}

using RemapTable = std::array<uint8_t, REMAP_SOURCES>; // All 0: nothing is reassigned

inline std::string format_remap(const RemapTable &table) {
	std::string out;
	for(int i = 0; i < REMAP_SOURCES; i++)
		out += (i ? "," : "") + std::to_string((int)table[i]);
	return out;
}

// On bad text the table is left untouched
inline bool parse_remap(const std::string &text, RemapTable &table) {
	RemapTable result{};
	std::stringstream in(text);
	std::string item;
	int count = 0;
	while(std::getline(in, item, ',')) {
		if((count >= REMAP_SOURCES) || item.empty() || (item.size() > 2) || (item.find_first_not_of("0123456789") != std::string::npos))
			return false;
		const int value = std::stoi(item);
		if(value >= REMAP_TARGETS)
			return false;
		result[count++] = (uint8_t)value;
	}
	if(count != REMAP_SOURCES)
		return false;
	table = result;
	return true;
}

// The L3 [0] and R3 [1] assignments of touch key mode, in bottom screen pixels. dir 0 is a tap, anything else a slide.
constexpr int SLIDE_PIXELS = 16; // On each axis, so a diagonal goes 16 across and 16 up or down
enum { DIR_RIGHT = 1, DIR_LEFT = 2, DIR_UP = 4, DIR_DOWN = 8 }; // Same order as the D-pad bits of the 3DS
inline int dir_x(int dir) { return ((dir & DIR_RIGHT) ? 1 : 0) - ((dir & DIR_LEFT) ? 1 : 0); }
inline int dir_y(int dir) { return ((dir & DIR_DOWN) ? 1 : 0) - ((dir & DIR_UP) ? 1 : 0); }
inline std::string dir_name(int dir) {
	std::string out = (dir_y(dir) < 0) ? "up" : ((dir_y(dir) > 0) ? "down" : "");
	if(dir_x(dir) != 0)
		out += std::string(out.empty() ? "" : "-") + ((dir_x(dir) < 0) ? "left" : "right");
	return out;
}

struct TouchSet {
	bool set[2] = {false, false};
	int x[2] = {0, 0}, y[2] = {0, 0}, dir[2] = {0, 0};
	// Moves the start of a slide, when needed, so that it ends on the screen
	void fit(int i) {
		x[i] = std::min(std::max(x[i], (dir_x(dir[i]) < 0) ? SLIDE_PIXELS : 0), 319 - ((dir_x(dir[i]) > 0) ? SLIDE_PIXELS : 0));
		y[i] = std::min(std::max(y[i], (dir_y(dir[i]) < 0) ? SLIDE_PIXELS : 0), 239 - ((dir_y(dir[i]) > 0) ? SLIDE_PIXELS : 0));
	}
};

inline std::string format_touch(const TouchSet &t) {
	std::string out;
	for(int i = 0; i < 2; i++)
		out += std::string(i ? "," : "") + (t.set[i] ? "1," : "0,") + std::to_string(t.x[i]) + "," + std::to_string(t.y[i]) + "," + std::to_string(t.dir[i]);
	return out;
}

// On bad text the set is left untouched
inline bool parse_touch(const std::string &text, TouchSet &t) {
	int v[8], used = 0;
	if((std::sscanf(text.c_str(), "%d,%d,%d,%d,%d,%d,%d,%d%n", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &used) != 8) || (used != (int)text.size()))
		return false;
	TouchSet result;
	for(int i = 0; i < 2; i++) {
		const int *p = v + i * 4;
		if((p[0] < 0) || (p[0] > 1) || (p[3] < 0) || (p[3] > 15))
			return false;
		result.set[i] = p[0] != 0;
		result.x[i] = p[1];
		result.y[i] = p[2];
		result.dir[i] = p[3];
		result.fit(i);
	}
	t = result;
	return true;
}

// Named profiles, one "name=values" line each (format_remap or format_touch). The file is read again for every operation.
class RemapProfiles {
public:
	explicit RemapProfiles(const std::string &path = "") : path(path) {}

	std::map<std::string, std::string> load() const {
		std::map<std::string, std::string> out;
		std::ifstream file(this->path);
		std::string line;
		while(std::getline(file, line)) {
			if((!line.empty()) && (line.back() == '\r'))
				line.pop_back();
			const size_t equal = line.rfind('=');
			if((equal != std::string::npos) && (equal > 0))
				out[line.substr(0, equal)] = line.substr(equal + 1);
		}
		return out;
	}

	bool save(const std::string &name, const std::string &values) const {
		auto all = this->load();
		all[name] = values;
		return this->write(all);
	}

	bool remove(const std::string &name) const {
		auto all = this->load();
		return (all.erase(name) != 0) && this->write(all);
	}

private:
	// Through a temporary file, so a power cut can't leave half of the profiles
	bool write(const std::map<std::string, std::string> &all) const {
		if(this->path.empty())
			return false;
		const std::string temporary = this->path + ".tmp";
		{
			std::ofstream file(temporary, std::ios::trunc);
			for(const auto &entry : all)
				file << entry.first << "=" << entry.second << "\n";
			file.flush();
			if(!file.good())
				return false;
		}
#ifdef _WIN32
		std::remove(this->path.c_str()); // rename() doesn't replace on Windows
#endif
		return std::rename(temporary.c_str(), this->path.c_str()) == 0;
	}
	std::string path;
};

}

#endif
