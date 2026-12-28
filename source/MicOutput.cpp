// miniaudio is compiled "static" so it doesn't clash with the copy inside SFML
#define MA_API static
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <mutex>

#include "MicOutput.hpp"

namespace ir {

struct MicOutput::Impl {
	ma_context context;
	ma_device device;
	bool context_ok = false;
	bool device_ok = false;
	std::string name;
	uint32_t rate = 0;
	std::chrono::steady_clock::time_point next_try{};

	std::mutex mtx;
	std::mutex dev_mtx; // push() and play() come from different threads
	std::vector<int16_t> clip;
	uint32_t clip_rate = 0;
	double clip_pos = 0.0;
	std::deque<int16_t> queue;
	bool playing = false; // false while (re)filling the jitter buffer

	void close() {
		if(device_ok)
			ma_device_uninit(&device);
		device_ok = false;
		std::lock_guard<std::mutex> lock(mtx);
		queue.clear();
		playing = false;
	}

	static void callback(ma_device *dev, void *output, const void*, ma_uint32 frames) {
		Impl *self = (Impl*)dev->pUserData;
		int16_t *out = (int16_t*)output; // Already zeroed by miniaudio
		std::lock_guard<std::mutex> lock(self->mtx);
		// Start once 60 ms are waiting, to absorb Wi-Fi jitter
		if(self->playing || (self->queue.size() >= (self->rate * 60) / 1000)) {
			self->playing = true;
			const size_t n = std::min<size_t>(frames, self->queue.size());
			std::copy(self->queue.begin(), self->queue.begin() + n, out);
			self->queue.erase(self->queue.begin(), self->queue.begin() + n);
			if(n < frames)
				self->playing = false;
		}
		for(ma_uint32 i = 0; (i < frames) && (self->clip_pos < (double)self->clip.size()); i++) {
			const int v = out[i] + self->clip[(size_t)self->clip_pos];
			out[i] = (int16_t)std::min(std::max(v, -32768), 32767);
			self->clip_pos += (double)self->clip_rate / dev->sampleRate;
		}
	}

	bool open() {
		ma_device_config config = ma_device_config_init(ma_device_type_playback);
		ma_device_id id;
		if(!name.empty()) {
			ma_device_info *infos;
			ma_uint32 count;
			if(ma_context_get_devices(&context, &infos, &count, NULL, NULL) != MA_SUCCESS)
				return false;
			ma_uint32 i = 0;
			while((i < count) && (name != infos[i].name))
				i++;
			if(i == count)
				return false;
			id = infos[i].id;
			config.playback.pDeviceID = &id;
		}
		config.playback.format = ma_format_s16;
		config.playback.channels = 1;
		config.sampleRate = rate;
		config.periodSizeInMilliseconds = 10;
		config.dataCallback = callback;
		config.pUserData = this;
		if(ma_device_init(&context, &config, &device) != MA_SUCCESS)
			return false;
		if(ma_device_start(&device) != MA_SUCCESS) {
			ma_device_uninit(&device);
			return false;
		}
		return true;
	}
};

MicOutput::MicOutput() : impl(new Impl) {
	impl->context_ok = ma_context_init(NULL, 0, NULL, &impl->context) == MA_SUCCESS;
}

MicOutput::~MicOutput() {
	impl->close();
	if(impl->context_ok)
		ma_context_uninit(&impl->context);
	delete impl;
}

void MicOutput::play(const std::string &device, const std::vector<int16_t> &samples, uint32_t rate) {
	std::lock_guard<std::mutex> dev_lock(impl->dev_mtx);
	if(!impl->context_ok || (rate == 0))
		return;
	const bool running = impl->device_ok && (ma_device_get_state(&impl->device) == ma_device_state_started);
	if(!running || (device != impl->name)) {
		impl->close();
		impl->name = device;
		impl->rate = rate;
		impl->device_ok = impl->open();
		if(!impl->device_ok)
			return;
	}
	std::lock_guard<std::mutex> lock(impl->mtx);
	impl->clip = samples;
	impl->clip_rate = rate;
	impl->clip_pos = 0.0;
}

void MicOutput::push(const std::string &device, const int16_t *samples, size_t count, uint32_t rate) {
	std::lock_guard<std::mutex> dev_lock(impl->dev_mtx);
	if(!impl->context_ok)
		return;
	const bool changed = (device != impl->name) || (rate != impl->rate);
	const bool stopped = impl->device_ok && (ma_device_get_state(&impl->device) != ma_device_state_started);
	if(changed || stopped) {
		impl->close();
		impl->name = device;
		impl->rate = rate;
		if(changed)
			impl->next_try = {};
	}
	const auto now = std::chrono::steady_clock::now();
	if(!impl->device_ok) {
		if(now < impl->next_try)
			return;
		impl->next_try = now + std::chrono::seconds(2);
		impl->device_ok = impl->open();
		if(!impl->device_ok)
			return;
	}
	std::lock_guard<std::mutex> lock(impl->mtx);
	impl->queue.insert(impl->queue.end(), samples, samples + count);
	// Never more than 200 ms behind
	const size_t max_size = rate / 5;
	if(impl->queue.size() > max_size)
		impl->queue.erase(impl->queue.begin(), impl->queue.end() - max_size);
}

std::vector<std::string> MicOutput::list_devices() {
	std::vector<std::string> names;
	ma_context context;
	if(ma_context_init(NULL, 0, NULL, &context) != MA_SUCCESS)
		return names;
	ma_device_info *infos;
	ma_uint32 count;
	if(ma_context_get_devices(&context, &infos, &count, NULL, NULL) == MA_SUCCESS)
		for(ma_uint32 i = 0; i < count; i++)
			names.push_back(infos[i].name);
	ma_context_uninit(&context);
	return names;
}

}
