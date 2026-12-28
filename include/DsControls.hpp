#ifndef __DSCONTROLS_HPP
#define __DSCONTROLS_HPP

#include <cstdint>

namespace ir {

// Select + L + R held for 3 s toggles DS mode. In DS mode: ZR = whoosh, ZL + right stick up/down = mic gain.
struct DsControls {
	struct Result {
		bool toggle = false, whoosh = false;
		int gain_step = 0; // dB
	};
	Result update(bool combo, bool zl, bool zr, float ry, bool ds_mode, int64_t now_ms) {
		Result out;
		if(!combo)
			held_since = -1;
		else if(held_since == -1)
			held_since = now_ms;
		else if((held_since >= 0) && (now_ms - held_since >= 3000)) {
			out.toggle = true;
			held_since = -2; // Once per hold
		}
		out.whoosh = ds_mode && zr && !zr_before;
		zr_before = zr;
		const int dir = (ds_mode && zl) ? ((ry > 0.5f) ? 1 : ((ry < -0.5f) ? -1 : 0)) : 0;
		if((dir != 0) && ((dir != dir_before) || (now_ms - last_step >= 250))) {
			out.gain_step = 2 * dir;
			last_step = now_ms;
		}
		dir_before = dir;
		return out;
	}
private:
	int64_t held_since = -1, last_step = 0;
	bool zr_before = false;
	int dir_before = 0;
};

}

#endif
