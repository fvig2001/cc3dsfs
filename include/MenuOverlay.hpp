#ifndef __MENUOVERLAY_HPP
#define __MENUOVERLAY_HPP

// A menu (and virtual mouse cursor) to put on the mirrored bottom screen, for when no window shows that screen.

#include <algorithm>
#include <cstdint>
#include <vector>

namespace ir {

struct MenuOverlay {
	int width = 0, height = 0; // The size of the bottom screen crop it was drawn for. 0: nothing to show
	std::vector<uint8_t> rgba; // As drawn on a transparent canvas: colors already multiplied by alpha

	// picture: w x h RGB565 pixels, little endian. (left, top): where the overlay starts in that picture.
	void blend(uint8_t *picture, int w, int h, int left, int top) const {
		if((width <= 0) || (height <= 0) || (rgba.size() < (size_t)width * height * 4))
			return;
		for(int y = 0; y < height; y++)
			for(int x = 0; x < width; x++) {
				const uint8_t *src = &rgba[(size_t)(y * width + x) * 4];
				const int px = left + x, py = top + y, a = src[3];
				if((a == 0) || (px < 0) || (py < 0) || (px >= w) || (py >= h))
					continue;
				uint8_t *dst = picture + (size_t)(py * w + px) * 2;
				const int old = dst[0] | (dst[1] << 8);
				const int r = std::min(255, src[0] + ((old >> 11) * 255 / 31) * (255 - a) / 255);
				const int g = std::min(255, src[1] + (((old >> 5) & 63) * 255 / 63) * (255 - a) / 255);
				const int b = std::min(255, src[2] + ((old & 31) * 255 / 31) * (255 - a) / 255);
				const int out = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
				dst[0] = (uint8_t)(out & 0xFF);
				dst[1] = (uint8_t)(out >> 8);
			}
	}
};

}

#endif
