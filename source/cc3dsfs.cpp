#include "SerialPad.hpp"
#include "WavClip.hpp"
#include "InputRedirection.hpp"
#include "MicOutput.hpp"
#include "BottomMirror.hpp"
#include "ControlServer.hpp"
#include <SFML/Audio.hpp>
#include <SFML/Graphics.hpp>

#if (!defined(_MSC_VER)) || (_MSC_VER > 1916)
#include <filesystem>
#else
#include <experimental/filesystem>
#endif
#include <fstream>
#include <sstream>
#include <cstring>
#include <thread>
#include <mutex>
#include <chrono>
#include <queue>

#include "utils.hpp"
#include "devicecapture.hpp"
#include "hw_defs.hpp"
#include "frontend.hpp"
#include "audio.hpp"
#include "conversions.hpp"

// Threshold to keep the audio latency limited in "amount of frames".
#define NUM_CONCURRENT_AUDIO_BUFFERS ((MAX_MAX_AUDIO_LATENCY * 2) + 1)

#define LOW_POLL_DIVISOR 6
#define NO_DATA_CONSECUTIVE_THRESHOLD 4
#define TIME_AUDIO_DEVICE_CHECK 0.25

#define ANDROID_FIRST_CONNECTION_TIMEOUT 0.5

#ifdef ANDROID_COMPILATION
#define PERIOD_CONNECTION_TRY_TIMEOUT 2.0
#else
#define PERIOD_CONNECTION_TRY_TIMEOUT 0.5
#endif

struct override_all_data {
	override_win_data override_top_bot_data;
	override_win_data override_top_data;
	override_win_data override_bot_data;
	bool disable_frame_blending = false;
	bool print_controller_list = false;
	bool no_audio = false;
	int volume = DEFAULT_NO_VOLUME_VALUE;
	bool always_prevent_mouse_showing = false;
	bool auto_connect_to_first = false;
	std::string ir_ip = "";
	int control_port = ctl::DEFAULT_PORT; // Port for --update_settings. 0 turns it off
	std::string config_dir = ""; // Folder for all the config files. Empty means the default one
	bool ir_debug = false;
	bool auto_close = false;
	bool force_disable_nisetro_ds = false;
	bool force_disable_optimize_old_3ds = false;
	bool force_disable_optimize_new_3ds_v2 = false;
	bool force_disable_optimize_old_old_2ds = false;
	bool auto_save = true;
	int loaded_profile = STARTUP_FILE_INDEX;
	bool mono_app = false;
	bool recovery_mode = false;
	bool quit_on_first_connection_failure = false;
};

static void SuccessConnectionOutTextGenerator(OutTextData &out_text_data, CaptureData* capture_data) {
	if(capture_data->status.connected)
		UpdateOutText(out_text_data, "Connected to " + capture_data->status.device.name + " - " + capture_data->status.device.serial_number, "Connected", TEXT_KIND_SUCCESS);
	else if(!capture_data->status.new_error_text) {
		UpdateOutText(out_text_data, "Disconnected", "Disconnected", TEXT_KIND_WARNING);
	}
}

static void apply_version_changes_to_data(std::string version_loaded, ScreenInfo &top_info, ScreenInfo &bottom_info, ScreenInfo &joint_info, DisplayData &display_data, AudioData *audio_data, CaptureStatus* capture_status) {
	version_t loaded_ver_id = get_version_string_number(version_loaded);
	// Apply patches here...
	if(loaded_ver_id < get_version_string_number("1.3.0.2")) {
		#if (defined(__APPLE__))
		// Should this be the default...?
		//top_info.v_sync_enabled = true;
		//bottom_info.v_sync_enabled = true;
		//joint_info.v_sync_enabled = true;
		#endif
	}
}

static bool load_shared(const std::string path, const std::string name, SharedData* shared_data, OutTextData &out_text_data, bool do_print) {
	std::ifstream file(path + name);
	std::string line;

	if((!file) || (!file.is_open()) || (!file.good())) {
		if(do_print)
			UpdateOutText(out_text_data, "File " + path + name + " load failed.\nDefaults re-loaded.", "Load failed\nDefaults re-loaded", TEXT_KIND_ERROR);
		return false;
	}

	bool result = true;

	try {
		while(std::getline(file, line)) {
			std::istringstream kvp(line);
			std::string key;

			if(std::getline(kvp, key, '=')) {
				std::string value;

				if(std::getline(kvp, value)) {

					if(key == "extra_button_enter_short") {
						shared_data->input_data.extra_button_shortcuts.enter_shortcut = get_window_command(static_cast<PossibleWindowCommands>(std::stoi(value)));
						continue;
					}

					if(key == "extra_button_page_up_short") {
						shared_data->input_data.extra_button_shortcuts.page_up_shortcut = get_window_command(static_cast<PossibleWindowCommands>(std::stoi(value)));
						continue;
					}

					if(key == "fast_poll") {
						shared_data->input_data.fast_poll = std::stoi(value);
						continue;
					}

					if(key == "enable_keyboard_input") {
						shared_data->input_data.enable_keyboard_input = std::stoi(value);
						continue;
					}

					if(key == "enable_controller_input") {
						shared_data->input_data.enable_controller_input = std::stoi(value);
						continue;
					}

					if(key == "enable_mouse_input") {
						shared_data->input_data.enable_mouse_input = std::stoi(value);
						continue;
					}

					if(key == "enable_buttons_input") {
						shared_data->input_data.enable_buttons_input = std::stoi(value);
						continue;
					}

					if(key == "periodic_connection_try") {
						shared_data->periodic_connection_try = std::stoi(value);
						continue;
					}
				}
			}
		}
	}
	catch(...) {
		if(do_print)
			UpdateOutText(out_text_data, "File " + path + name + " load failed.\nDefaults re-loaded.", "Load failed\nDefaults re-loaded", TEXT_KIND_ERROR);
		result = false;
	}

	file.close();
	return result;
}

// Settings which only change how things are shown or played. Used when loading a layout file,
// and also when settings are changed from outside while running (--update_settings).
// Returns true if the key was recognized (and applied). Bad values throw, like the numbers parsing does.
static bool load_layout_display_line(const std::string &key, const std::string &value, ScreenInfo &top_info, ScreenInfo &bottom_info, ScreenInfo &joint_info, DisplayData &display_data, AudioData *audio_data, CaptureStatus* capture_status, bool &loaded_3d_request) {
		if(load_screen_info(key, value, "bot_", bottom_info))
			return true;
		if(load_screen_info(key, value, "joint_", joint_info))
			return true;
		if(load_screen_info(key, value, "top_", top_info))
			return true;

		if(key == "split") {
			bool split = std::stoi(value);
			joint_info.window_enabled = !split;
			top_info.window_enabled = split;
			bottom_info.window_enabled = split;
			return true;
		}

		if(key == "requested_3d") {
			set_3d_enabled(capture_status, std::stoi(value));
			loaded_3d_request = true;
			return true;
		}

		if(key == "interleaved_3d") {
			display_data.interleaved_3d = std::stoi(value);
			return true;
		}

		if(key == "do_ratio_cycling") {
			display_data.do_ratio_cycling = std::stoi(value);
			return true;
		}

		if(key == "fixed_output_framerate") {
			display_data.fixed_output_framerate = std::stoi(value);
			return true;
		}

		if(key == "target_fixed_output_framerate") {
			display_data.target_fixed_output_framerate = std::stod(value);
			return true;
		}

		if(audio_data->load_audio_data(key, value))
			return true;
	return false;
}

// Settings which are about the connected capture hardware (battery, scan lists, capture formats...).
// Only for loading layout files: they are not accepted from outside while running.
static bool load_layout_device_line(const std::string &key, const std::string &value, DisplayData &display_data, CaptureStatus* capture_status) {
		if(key == "request_low_bw_format") {
			capture_status->device_specific_status.optimize_status.request_low_bw_format = std::stoi(value);
			return true;
		}

		if(key == "request_low_bw_format_optimize") {
			capture_status->device_specific_status.optimize_status.request_low_bw_format = std::stoi(value);
			return true;
		}

		if(key == "request_low_bw_format_old_2ds_optimize") {
			capture_status->device_specific_status.optimize_status.request_low_bw_format_old_2ds = std::stoi(value);
			return true;
		}

		if(key == "last_connected_ds") {
			display_data.last_connected_ds = std::stoi(value);
			return true;
		}

		if(key == "is_screen_capture_type") {
			capture_status->device_specific_status.is_status.capture_type =  static_cast<CaptureScreensType>(std::stoi(value) % CaptureScreensType::CAPTURE_SCREENS_ENUM_END);
			return true;
		}

		if(key == "is_speed_capture") {
			capture_status->device_specific_status.is_status.capture_speed =  static_cast<CaptureSpeedsType>(std::stoi(value) % CaptureSpeedsType::CAPTURE_SPEEDS_ENUM_END);
			return true;
		}

		if(key == "is_battery_percentage") {
			capture_status->device_specific_status.is_status.battery_percentage =  std::stoi(value);
			// Even though 1 is allowed, it spam-resets the Hardware...
			// So don't allow it as the initial value!
			if(capture_status->device_specific_status.is_status.battery_percentage <= 5)
				capture_status->device_specific_status.is_status.battery_percentage = 5;
			if(capture_status->device_specific_status.is_status.battery_percentage > 100)
				capture_status->device_specific_status.is_status.battery_percentage = 100;
			return true;
		}

		if(key == "is_ac_adapter_connected") {
			capture_status->device_specific_status.is_status.ac_adapter_connected =  std::stoi(value);
			return true;
		}

		if(key == "partner_ctr_battery_percentage") {
			capture_status->device_specific_status.partner_ctr_status.battery_percentage =  std::stoi(value);
			// Even though 0 is allowed, it turns off the Hardware...
			// So don't allow it as the initial value!
			if(capture_status->device_specific_status.partner_ctr_status.battery_percentage <= 1)
				capture_status->device_specific_status.partner_ctr_status.battery_percentage = 1;
			if(capture_status->device_specific_status.partner_ctr_status.battery_percentage > 100)
				capture_status->device_specific_status.partner_ctr_status.battery_percentage = 100;
			return true;
		}

		if(key == "partner_ctr_ac_adapter_connected") {
			capture_status->device_specific_status.partner_ctr_status.ac_adapter_connected =  std::stoi(value);
			return true;
		}

		if(key == "partner_ctr_ac_adapter_charging") {
			capture_status->device_specific_status.partner_ctr_status.ac_adapter_charging =  std::stoi(value);
			return true;
		}

		if(key == "optimize_o3ds_scan_for") {
			capture_status->devices_allowed_scan[CC_OPTIMIZE_O3DS] = std::stoi(value);
			return true;
		}

		if(key == "optimize_n3dsv2_scan_for") {
			capture_status->devices_allowed_scan[CC_OPTIMIZE_N3DSV2] = std::stoi(value);
			return true;
		}

		if(key == "optimize_oo2ds_scan_for") {
			capture_status->devices_allowed_scan[CC_OPTIMIZE_O_O2DS] = std::stoi(value);
			return true;
		}

		if(key == "nisetro_ds_scan_for") {
			capture_status->devices_allowed_scan[CC_NISETRO_DS] = std::stoi(value);
			return true;
		}

	return false;
}

static bool load(const std::string path, const std::string name, ScreenInfo &top_info, ScreenInfo &bottom_info, ScreenInfo &joint_info, DisplayData &display_data, AudioData *audio_data, OutTextData &out_text_data, CaptureStatus* capture_status) {
	std::string version_loaded = "";
	std::ifstream file(path + name);
	std::string line;
	bool loaded_3d_request = false;

	if((!file) || (!file.is_open()) || (!file.good())) {
		UpdateOutText(out_text_data, "File " + path + name + " load failed.\nDefaults re-loaded.", "Load failed\nDefaults re-loaded", TEXT_KIND_ERROR);
		return false;
	}

	bool result = true;

	try {
		while(std::getline(file, line)) {
			std::istringstream kvp(line);
			std::string key;

			if(!std::getline(kvp, key, '='))
				continue;

			std::string value;
			if(!std::getline(kvp, value))
				continue;

			if(key == "version") {
				version_loaded = value;
				continue;
			}

			if(load_layout_display_line(key, value, top_info, bottom_info, joint_info, display_data, audio_data, capture_status, loaded_3d_request))
				continue;

			if(load_layout_device_line(key, value, display_data, capture_status))
				continue;
		}
		if(!loaded_3d_request)
			set_3d_enabled(capture_status, false);
	}
	catch(...) {
		UpdateOutText(out_text_data, "File " + path + name + " load failed.\nDefaults re-loaded.", "Load failed\nDefaults re-loaded", TEXT_KIND_ERROR);
		result = false;
	}

	file.close();

	apply_version_changes_to_data(version_loaded, top_info, bottom_info, joint_info, display_data, audio_data, capture_status);
	sanitize_display_data(&display_data);

	return result;
}

static void defaults_reload(FrontendData *frontend_data, AudioData* audio_data, CaptureStatus* capture_status) {
	capture_status->device_specific_status.is_status.capture_type = CAPTURE_SCREENS_BOTH;
	capture_status->device_specific_status.is_status.capture_speed = CAPTURE_SPEEDS_FULL;
	capture_status->device_specific_status.is_status.battery_percentage = 100;
	capture_status->device_specific_status.is_status.ac_adapter_connected = true;
	capture_status->device_specific_status.partner_ctr_status.battery_percentage = 100;
	capture_status->device_specific_status.partner_ctr_status.ac_adapter_connected = false;
	capture_status->device_specific_status.partner_ctr_status.ac_adapter_charging = false;
	capture_status->device_specific_status.optimize_status.request_low_bw_format = true;
	capture_status->device_specific_status.optimize_status.request_low_bw_format_old_2ds = false;
	for(int i = 0; i < CC_POSSIBLE_DEVICES_END; i++)
		capture_status->devices_allowed_scan[i] = true;
	reset_screen_info(frontend_data->top_screen->m_info);
	reset_screen_info(frontend_data->bot_screen->m_info);
	reset_screen_info(frontend_data->joint_screen->m_info);
	sanitize_enabled_info(frontend_data->joint_screen->m_info, frontend_data->top_screen->m_info, frontend_data->bot_screen->m_info);
	audio_data->reset();
	reset_display_data(&frontend_data->display_data);
	if(frontend_data->display_data.mono_app_mode)
		frontend_data->joint_screen->m_info.is_fullscreen = true;
	frontend_data->reload = true;
}

static void load_layout_file(int load_index, FrontendData *frontend_data, AudioData* audio_data, OutTextData &out_text_data, CaptureStatus* capture_status, bool skip_io, bool do_print, bool is_first_load) {
	if(skip_io)
		return;

	defaults_reload(frontend_data, audio_data, capture_status);

	if(load_index == SIMPLE_RESET_DATA_INDEX) {
		set_3d_enabled(capture_status, false);
		reset_shared_data(&frontend_data->shared_data);
		UpdateOutText(out_text_data, "Reset detected. Defaults re-loaded", "Reset detected\nDefaults re-loaded", TEXT_KIND_WARNING);
		return;
	}

	bool name_load_success = false;
	std::string layout_name = LayoutNameGenerator(load_index);
	std::string layout_path = LayoutPathGenerator(load_index);
	std::string shared_layout_path = get_base_path(false);
	std::string shared_layout_name = "shared.cfg";
	bool op_success = load(layout_path, layout_name, frontend_data->top_screen->m_info, frontend_data->bot_screen->m_info, frontend_data->joint_screen->m_info, frontend_data->display_data, audio_data, out_text_data, capture_status);
	if(do_print && op_success) {
		std::string load_name = load_layout_name(load_index, name_load_success);
		UpdateOutText(out_text_data, "Layout loaded from: " + layout_path + layout_name, "Layout " + load_name + " loaded", TEXT_KIND_SUCCESS);
	}
	else if(!op_success) {
		defaults_reload(frontend_data, audio_data, capture_status);
		set_3d_enabled(capture_status, false);
	}
	sanitize_enabled_info(frontend_data->joint_screen->m_info, frontend_data->top_screen->m_info, frontend_data->bot_screen->m_info);
	if(!is_first_load)
		return;
	bool shared_op_success = load_shared(shared_layout_path, shared_layout_name, &frontend_data->shared_data, out_text_data, op_success);
	if(!shared_op_success)
		reset_shared_data(&frontend_data->shared_data);
	if(!is_input_data_valid(&frontend_data->shared_data.input_data, are_extra_buttons_usable()))
		reset_input_data(&frontend_data->shared_data.input_data);
}

static bool save_shared(const std::string path, const std::string name, SharedData* shared_data, OutTextData &out_text_data, bool do_print) {
	std::ofstream file(path + name);
	if(!file.good()) {
		if(do_print)
			UpdateOutText(out_text_data, "File " + path + name + " save failed.", "Save failed", TEXT_KIND_ERROR);
		return false;
	}

	file << "extra_button_enter_short=" << shared_data->input_data.extra_button_shortcuts.enter_shortcut->cmd << std::endl;
	file << "extra_button_page_up_short=" << shared_data->input_data.extra_button_shortcuts.page_up_shortcut->cmd << std::endl;
	file << "fast_poll=" << shared_data->input_data.fast_poll << std::endl;
	file << "enable_keyboard_input=" << shared_data->input_data.enable_keyboard_input << std::endl;
	file << "enable_controller_input=" << shared_data->input_data.enable_controller_input << std::endl;
	file << "enable_mouse_input=" << shared_data->input_data.enable_mouse_input << std::endl;
	file << "enable_buttons_input=" << shared_data->input_data.enable_buttons_input << std::endl;
	file << "periodic_connection_try=" << shared_data->periodic_connection_try << std::endl;

	file.close();
	return true;
}

static bool save(const std::string path, const std::string name, const std::string save_name, const ScreenInfo &top_info, const ScreenInfo &bottom_info, const ScreenInfo &joint_info, DisplayData &display_data, AudioData *audio_data, OutTextData &out_text_data, CaptureStatus* capture_status) {
	std::ofstream file(path + name);
	if(!file.good()) {
		UpdateOutText(out_text_data, "File " + path + name + " save failed.", "Save failed", TEXT_KIND_ERROR);
		return false;
	}

	file << "name=" << save_name << std::endl;
	file << "version=" << get_version_string(false) << std::endl;
	file << save_screen_info("bot_", bottom_info);
	file << save_screen_info("joint_", joint_info);
	file << save_screen_info("top_", top_info);
	file << "requested_3d=" << capture_status->requested_3d << std::endl;
	file << "interleaved_3d=" << display_data.interleaved_3d << std::endl;
	file << "do_ratio_cycling=" << display_data.do_ratio_cycling << std::endl;
	file << "fixed_output_framerate=" << display_data.fixed_output_framerate << std::endl;
	file << "target_fixed_output_framerate=" << display_data.target_fixed_output_framerate << std::endl;
	file << "request_low_bw_format_optimize=" << capture_status->device_specific_status.optimize_status.request_low_bw_format << std::endl;
	file << "request_low_bw_format_old_2ds_optimize=" << capture_status->device_specific_status.optimize_status.request_low_bw_format_old_2ds << std::endl;
	file << "last_connected_ds=" << display_data.last_connected_ds << std::endl;
	file << "is_screen_capture_type=" << capture_status->device_specific_status.is_status.capture_type << std::endl;
	file << "is_speed_capture=" << capture_status->device_specific_status.is_status.capture_speed << std::endl;
	file << "is_battery_percentage=" << capture_status->device_specific_status.is_status.battery_percentage << std::endl;
	file << "is_ac_adapter_connected=" << capture_status->device_specific_status.is_status.ac_adapter_connected << std::endl;
	file << "partner_ctr_battery_percentage=" << capture_status->device_specific_status.partner_ctr_status.battery_percentage << std::endl;
	file << "partner_ctr_ac_adapter_connected=" << capture_status->device_specific_status.partner_ctr_status.ac_adapter_connected << std::endl;
	file << "partner_ctr_ac_adapter_charging=" << capture_status->device_specific_status.partner_ctr_status.ac_adapter_charging << std::endl;
	file << "optimize_o3ds_scan_for=" << capture_status->devices_allowed_scan[CC_OPTIMIZE_O3DS] << std::endl;
	file << "optimize_n3dsv2_scan_for=" << capture_status->devices_allowed_scan[CC_OPTIMIZE_N3DSV2] << std::endl;
	file << "optimize_oo2ds_scan_for=" << capture_status->devices_allowed_scan[CC_OPTIMIZE_O_O2DS] << std::endl;
	file << "nisetro_ds_scan_for=" << capture_status->devices_allowed_scan[CC_NISETRO_DS] << std::endl;
	file << audio_data->save_audio_data();

	file.close();
	return true;
}

static void save_layout_file(int save_index, FrontendData *frontend_data, AudioData* audio_data, OutTextData &out_text_data, CaptureStatus* capture_status, bool skip_io, bool do_print) {
	if(skip_io)
		return;

	if(save_index == SIMPLE_RESET_DATA_INDEX)
		return;

	bool name_load_success = false;
	std::string save_name = load_layout_name(save_index, name_load_success);
	std::string layout_name = LayoutNameGenerator(save_index);
	std::string layout_path = LayoutPathGenerator(save_index);
	std::string shared_layout_path = LayoutPathGenerator(STARTUP_FILE_INDEX);
	std::string shared_layout_name = "shared.cfg";
	bool op_success = save(layout_path, layout_name, save_name, frontend_data->top_screen->m_info, frontend_data->bot_screen->m_info, frontend_data->joint_screen->m_info, frontend_data->display_data, audio_data, out_text_data, capture_status);
	if(do_print && op_success) {
		UpdateOutText(out_text_data, "Layout saved to: " + layout_path + layout_name, "Layout " + save_name + " saved", TEXT_KIND_SUCCESS);
	}
	bool shared_op_success = save_shared(shared_layout_path, shared_layout_name, &frontend_data->shared_data, out_text_data, op_success);
}

static void touch_file_at_path(const std::string path) {
	std::ofstream file(path);
	if(!file.good())
		return;

	file << NAME << std::endl;

	file.close();
}


static void executeSoundRestart(Audio &audio, AudioData* audio_data, bool do_restart) {
	if(do_restart) {
		audio.stop();
		audio.~Audio();
		::new(&audio) Audio(audio_data);
	}
	audio.start_audio();
	audio.play();
}

static bool setDefaultAudioDevice(Audio &audio, std::optional<std::string> &curr_device) {
	bool success = true;
	std::string curr_device_default = default_sfml_audio_device_name;
	if(curr_device != curr_device_default) {
		audio.stop_audio();
		audio.stop();
		success = sf::PlaybackDevice::setDeviceToDefault();
		curr_device = curr_device_default;
	}
	return success;
}

static void audioDeviceNotificationCallback(bool& requestAudioResearch, bool resetting, sf::PlaybackDevice::Notification notification) {
	if(resetting)
		return;
	switch (notification)
	{
		case sf::PlaybackDevice::Notification::DeviceStopped:
			if(sf::PlaybackDevice::isDefaultDevice())
				break;
			requestAudioResearch = true;
			break;
		default:
			break;
	}
}

static bool handleAudioDeviceChanges(Audio &audio, AudioData *audio_data, std::optional<std::string> &curr_device, audio_output_device_data &in_use_audio_output_device_data, bool &requestAudioResearch, bool &resetting) {
	// Code for audio device selection
	audio_output_device_data old_in_use_audio_output_device_data = in_use_audio_output_device_data;
	in_use_audio_output_device_data = audio_data->get_audio_output_device_data();
	int index = -1;
	bool success = false;
	bool preference_requested = in_use_audio_output_device_data.preference_requested;
	bool requestedAudioResearch = requestAudioResearch;
	requestAudioResearch = false;
	bool check_audio_device = requestedAudioResearch || ((old_in_use_audio_output_device_data.preference_requested != in_use_audio_output_device_data.preference_requested) || (old_in_use_audio_output_device_data.preferred != in_use_audio_output_device_data.preferred));
	if(check_audio_device)
		resetting = true;
	if(check_audio_device && preference_requested) {
		std::vector<std::string> audio_devices =  sf::PlaybackDevice::getAvailableDevices();
		index = searchAudioDevice(in_use_audio_output_device_data.preferred, audio_devices);
		if((index != -1) && (curr_device != audio_devices[index])) {
			audio.stop_audio();
			audio.stop();
			success = sf::PlaybackDevice::setDevice(audio_devices[index]);
			curr_device = audio_devices[index];
		}
	}
	if(check_audio_device && ((!preference_requested) || (index == -1)))
		success = setDefaultAudioDevice(audio, curr_device);
	resetting = false;
	return success;
}

static uint32_t get_audio_rate_hz(AudioSampleRate rate) {
	switch(rate) {
		case SAMPLE_RATE_48K:
			return 48000;
		case SAMPLE_RATE_44_1K:
			return 44100;
		case SAMPLE_RATE_32K:
			return 32000;
		case SAMPLE_RATE_32768:
			return 32768;
		default:
			return SAMPLE_RATE_DS_BASE / SAMPLE_RATE_DS_DIVISOR;
	}
}

static void soundCall(AudioData *audio_data, CaptureData* capture_data, volatile bool* can_do_output, ir::BottomMirror *mirror) {
	std::int16_t (*out_buf)[MAX_SAMPLES_IN] = new std::int16_t[NUM_CONCURRENT_AUDIO_BUFFERS][MAX_SAMPLES_IN];
	Audio audio(audio_data);
	int audio_buf_counter = 0;
	uint16_t last_buffer_index = -1;
	const bool endianness = is_big_endian();
	volatile size_t loaded_samples;
	audio_output_device_data in_use_audio_output_device_data;
	std::optional<std::string> curr_device = sf::PlaybackDevice::getDevice();
	std::chrono::time_point<std::chrono::high_resolution_clock> last_device_check_time = std::chrono::high_resolution_clock::now();
	bool requestAudioResearch = false;
	bool resetting = false;
	sf::PlaybackDevice::setNotificationCallback([&requestAudioResearch, &resetting](sf::PlaybackDevice::Notification notification){audioDeviceNotificationCallback(requestAudioResearch, resetting, notification);});

	while(capture_data->status.running) {
		if(capture_data->status.connected && capture_data->status.device.has_audio && (*can_do_output)) {
			if(audio.get_current_sample_rate() != capture_data->status.device.sample_rate) {
				audio.stop_audio();
				audio.stop();
				audio.change_sample_rate(capture_data->status.device.sample_rate);
			}

			bool timed_out = !capture_data->status.audio_wait.timed_lock();

			if(!capture_data->status.cooldown_curr_in) {
				CaptureDataSingleBuffer* data_buffer = capture_data->data_buffers.GetReaderBuffer(CAPTURE_READER_AUDIO);
				if(data_buffer != NULL) {
					loaded_samples = audio.samples.size();
					if((data_buffer->read >= get_video_in_size(capture_data, data_buffer->is_3d, data_buffer->should_be_3d, data_buffer->buffer_video_data_type)) && ((loaded_samples < MAX_MAX_AUDIO_LATENCY) || mirror->wants_audio()) && capture_data->status.connected) {
						uint64_t n_samples = get_audio_n_samples(capture_data, data_buffer);
						double out_time = data_buffer->time_in_buf;
						bool conversion_success = convertAudioToOutput(out_buf[audio_buf_counter], n_samples, last_buffer_index, endianness, data_buffer, &capture_data->status);
						if(!conversion_success)
							audio_data->signal_conversion_error();
						if(n_samples > 0)
							mirror->submit_audio(out_buf[audio_buf_counter], (size_t)n_samples, get_audio_rate_hz(capture_data->status.device.sample_rate));
						if((n_samples > 0) && (loaded_samples < MAX_MAX_AUDIO_LATENCY)) {
							audio.samples.emplace(out_buf[audio_buf_counter], n_samples, out_time);
							if(++audio_buf_counter >= NUM_CONCURRENT_AUDIO_BUFFERS)
								audio_buf_counter = 0;
							audio.samples_wait.unlock();
						}
					}
					capture_data->data_buffers.ReleaseReaderBuffer(CAPTURE_READER_AUDIO);
				}
			}

			loaded_samples = audio.samples.size();
			if(audio.getStatus() != sf::SoundStream::Status::Playing) {
				audio.stop_audio();
				if(loaded_samples > 0) {
					bool do_restart = audio.restart;
					executeSoundRestart(audio, audio_data, do_restart);
					if(do_restart) {
						in_use_audio_output_device_data.preference_requested = false;
						curr_device = sf::PlaybackDevice::getDevice();
						last_device_check_time = std::chrono::high_resolution_clock::now();
					}
				}
			}
			else {
				if(loaded_samples > 0) {
					if(audio.hasTooMuchTimeElapsed()) {
						audio.stop_audio();
						executeSoundRestart(audio, audio_data, true);
						in_use_audio_output_device_data.preference_requested = false;
						curr_device = sf::PlaybackDevice::getDevice();
						last_device_check_time = std::chrono::high_resolution_clock::now();
					}
				}
				audio.update_volume();
			}
		}
		else {
			last_buffer_index = -1;
			audio.stop_audio();
			audio.stop();
			default_sleep();
		}

		auto curr_time = std::chrono::high_resolution_clock::now();
		const std::chrono::duration<double> diff = curr_time - last_device_check_time;
		if(diff.count() >= TIME_AUDIO_DEVICE_CHECK) {
			last_device_check_time = curr_time;
			handleAudioDeviceChanges(audio, audio_data, curr_device, in_use_audio_output_device_data, requestAudioResearch, resetting);
		}
	}

	sf::PlaybackDevice::setNotificationCallback([](sf::PlaybackDevice::Notification notification){});
	audio.stop_audio();
	audio.stop();
	delete []out_buf;
}

static void poll_all_windows(FrontendData *frontend_data, bool do_everything, bool &polled) {
	if(!polled) {
		frontend_data->top_screen->poll(do_everything);
		frontend_data->bot_screen->poll(do_everything);
		frontend_data->joint_screen->poll(do_everything);
		polled = true;
	}
}

static void check_close_application(WindowScreen *screen, CaptureData* capture_data, int &ret_val) {
	if(screen->close_capture() && capture_data->status.running) {
		capture_data->status.running = false;
		ret_val = screen->get_ret_val();
	}
}

static float get_time_multiplier(CaptureData* capture_data, bool should_ignore_data_rate) {
	if(should_ignore_data_rate)
		return 1.0;
	if((capture_data->status.device.cc_type == CAPTURE_CONN_PARTNER_CTR) && get_3d_enabled(&capture_data->status))
		return 2.0;
	if(capture_data->status.device.cc_type != CAPTURE_CONN_IS_NITRO)
		return 1.0;
	switch(capture_data->status.device_specific_status.is_status.capture_speed) {
		case CAPTURE_SPEEDS_HALF:
			return 2.0;
		case CAPTURE_SPEEDS_THIRD:
			return 3.0;
		case CAPTURE_SPEEDS_QUARTER:
			return 4.0;
		default:
			return 1.0;
	}
}

static void populate_force_disable_ccs(bool* force_cc_disables, override_all_data &override_data) {
	for(size_t i = 0; i < CC_POSSIBLE_DEVICES_END; i++)
		force_cc_disables[i] = false;
	force_cc_disables[CC_NISETRO_DS] = override_data.force_disable_nisetro_ds;
	force_cc_disables[CC_OPTIMIZE_O3DS] = override_data.force_disable_optimize_old_3ds;
	force_cc_disables[CC_OPTIMIZE_N3DSV2] = override_data.force_disable_optimize_new_3ds_v2;
	force_cc_disables[CC_OPTIMIZE_O_O2DS] = override_data.force_disable_optimize_old_old_2ds;
}

static void check_for_first_connection(bool &did_first_connection, std::chrono::time_point<std::chrono::high_resolution_clock> &start_time, CaptureData* capture_data, FrontendData *frontend_data, bool* force_cc_disables, override_all_data &override_data, OutTextData &out_text_data, int &ret_val, std::chrono::time_point<std::chrono::high_resolution_clock> &last_connection_time) {
	if(did_first_connection)
		return;

	#ifdef ANDROID_COMPILATION
	auto curr_time = std::chrono::high_resolution_clock::now();
	const std::chrono::duration<double> diff = curr_time - start_time;
	if(diff.count() < ANDROID_FIRST_CONNECTION_TIMEOUT)
		return;
	#endif

	capture_data->status.connected = connect(true, capture_data, frontend_data, force_cc_disables, override_data.auto_connect_to_first);
	if((override_data.quit_on_first_connection_failure || override_data.auto_close) && (!capture_data->status.connected)) {
		capture_data->status.running = false;
		ret_val = -3;
	}
	SuccessConnectionOutTextGenerator(out_text_data, capture_data);
	did_first_connection = true;
	last_connection_time = std::chrono::high_resolution_clock::now();
}

static bool should_do_periodic_connection_try(SharedData* shared_data, bool connected, std::chrono::time_point<std::chrono::high_resolution_clock> &last_connection_time) {
	if(connected || (!shared_data->periodic_connection_try))
		return false;

	auto curr_time = std::chrono::high_resolution_clock::now();
	const std::chrono::duration<double> diff = curr_time - last_connection_time;
	return diff.count() >= PERIOD_CONNECTION_TRY_TIMEOUT;
}

// ---------------------------------------------------------------------------
// Settings changed from outside while running: cc3dsfs --update_settings name=value ...
// (see ControlServer.hpp). This runs on the main loop thread, which is the same one which
// changes these settings when a layout is loaded.
// ---------------------------------------------------------------------------

// Hardware related names which load_layout_device_line() accepts from files, but which
// aren't accepted from outside. Only used to give a clearer error message.
static bool is_device_setting_name(const std::string &key) {
	static const char* const names[] = {
		"request_low_bw_format", "request_low_bw_format_optimize", "request_low_bw_format_old_2ds_optimize",
		"last_connected_ds", "is_screen_capture_type", "is_speed_capture", "is_battery_percentage",
		"is_ac_adapter_connected", "partner_ctr_battery_percentage", "partner_ctr_ac_adapter_connected",
		"partner_ctr_ac_adapter_charging", "optimize_o3ds_scan_for", "optimize_n3dsv2_scan_for",
		"optimize_oo2ds_scan_for", "nisetro_ds_scan_for"};
	for(const char* name : names)
		if(key == name)
			return true;
	return false;
}

// Everything which, when changed, means the windows have to be set up again
static std::string layout_state_text(FrontendData *frontend_data, CaptureStatus *capture_status) {
	std::string out = save_screen_info("top_", frontend_data->top_screen->m_info);
	out += save_screen_info("bot_", frontend_data->bot_screen->m_info);
	out += save_screen_info("joint_", frontend_data->joint_screen->m_info);
	// Startup-only window overrides are not part of layout files, but must be
	// included here so --update_settings can detect position changes and reload.
	out += "top_initial_pos_x=" + std::to_string(frontend_data->top_screen->m_info.initial_pos_x) + "\n";
	out += "top_initial_pos_y=" + std::to_string(frontend_data->top_screen->m_info.initial_pos_y) + "\n";
	out += "bot_initial_pos_x=" + std::to_string(frontend_data->bot_screen->m_info.initial_pos_x) + "\n";
	out += "bot_initial_pos_y=" + std::to_string(frontend_data->bot_screen->m_info.initial_pos_y) + "\n";
	out += "joint_initial_pos_x=" + std::to_string(frontend_data->joint_screen->m_info.initial_pos_x) + "\n";
	out += "joint_initial_pos_y=" + std::to_string(frontend_data->joint_screen->m_info.initial_pos_y) + "\n";
	out += "interleaved_3d=" + std::to_string(frontend_data->display_data.interleaved_3d) + "\n";
	out += "do_ratio_cycling=" + std::to_string(frontend_data->display_data.do_ratio_cycling) + "\n";
	out += "fixed_output_framerate=" + std::to_string(frontend_data->display_data.fixed_output_framerate) + "\n";
	out += "target_fixed_output_framerate=" + std::to_string(frontend_data->display_data.target_fixed_output_framerate) + "\n";
	out += "3d=" + std::to_string(get_3d_enabled(capture_status)) + "\n";
	return out;
}

static bool apply_external_layout_setting(const std::string &key, const std::string &value, FrontendData *frontend_data, AudioData *audio_data, CaptureStatus *capture_status, std::string &error) {
	bool loaded_3d_request = false; // Only matters when loading a whole file
	try {
		// These names mirror the startup command-line overrides. Unlike layout
		// settings, window positions are transient and are not stored in profiles.
		struct WindowOverrideTarget { const char *suffix; ScreenInfo *info; };
		WindowOverrideTarget targets[] = {
			{"both", &frontend_data->joint_screen->m_info},
			{"top", &frontend_data->top_screen->m_info},
			{"low", &frontend_data->bot_screen->m_info}
		};
		for(const WindowOverrideTarget &target : targets) {
			if(key == "pos_x_" + std::string(target.suffix)) {
				target.info->initial_pos_x = std::stoi(value);
				return true;
			}
			if(key == "pos_y_" + std::string(target.suffix)) {
				target.info->initial_pos_y = std::stoi(value);
				return true;
			}
			if(key == "scaling_" + std::string(target.suffix)) {
				const double scaling = std::stod(value);
				// Match override_set_data_to_screen_info(): out-of-range values are ignored.
				if((scaling >= MIN_WINDOW_SCALING_VALUE) && (scaling <= MAX_WINDOW_SCALING_VALUE))
					target.info->scaling = scaling;
				return true;
			}
			if(key == "enabled_" + std::string(target.suffix)) {
				target.info->window_enabled = (std::stoi(value) != 0);
				return true;
			}
		}
		if(load_layout_display_line(key, value, frontend_data->top_screen->m_info, frontend_data->bot_screen->m_info, frontend_data->joint_screen->m_info, frontend_data->display_data, audio_data, capture_status, loaded_3d_request))
			return true;
	}
	catch(...) {
		error = "invalid value '" + value + "'";
		return false;
	}
	if(is_device_setting_name(key))
		error = "this setting is about the capture hardware and can't be changed from outside";
	else if(key == "version")
		error = "not a setting";
	else
		error = "unknown setting";
	return false;
}

static bool apply_external_ir_setting(ir::Config &config, const std::string &key, const std::string &value, std::string &error) {
	if((key == "ip") && (!ir::is_valid_host(value))) {
		error = "'" + value + "' is not a valid IPv4 address or hostname";
		return false;
	}
	switch(ir::apply_config_setting(config, key, value)) {
		case ir::SettingResult::APPLIED:
			return true;
		case ir::SettingResult::BAD_VALUE:
			error = "invalid value '" + value + "'";
			return false;
		default:
			error = "unknown Input Redirection setting";
			return false;
	}
}

// Screen mirror: picks the wanted screens out of the frame that was just converted and gives it to the thread
// that sends it to the slave 3DS. Only done when that thread asks for a picture, so it costs nothing the rest of the time.
static void submit_mirror_frames(ir::BottomMirror &mirror, CaptureStatus *status, VideoOutputData *frame, InputVideoDataType video_data_type, bool interleaved_3d) {
	const CaptureDevice &device = status->device;
	if(!device.is_3ds)
		return; // The picture is always the 320x240 screen of a 3DS
	ir::MirrorPixelFormat format = ir::MirrorPixelFormat::RGB888;
	switch(video_data_type) {
		case VIDEO_DATA_BGR:
			format = ir::MirrorPixelFormat::BGR888;
			break;
		case VIDEO_DATA_RGB16:
			format = ir::MirrorPixelFormat::RGB565;
			break;
		case VIDEO_DATA_BGR16:
			format = ir::MirrorPixelFormat::BGR565;
			break;
		default:
			break;
	}
	const bool enabled_3d = get_3d_enabled(status);
	const bool interleaved = enabled_3d && interleaved_3d;
	const bool vertical = (device.base_rotation / 10) % 2;
	int stride = ir::mirror_frame_stride(enabled_3d, device.continuous_3d_screens, device.base_rotation);
	if(interleaved && (!vertical))
		stride = TOP_WIDTH_3DS * 2;
	if(mirror.wants_frame()) {
		int region_x, region_y, region_width, region_height;
		ir::mirror_bottom_region(device.base_rotation, device.bot_screen_x, device.bot_screen_y, region_x, region_y, region_width, region_height);
		static uint16_t picture[BMP_WIDTH * BMP_HEIGHT];
		if(ir::mirror_extract_bottom_screen((const uint8_t*)frame, MAX_IN_VIDEO_SIZE, format, stride, region_x, region_y, device.base_rotation, picture))
			mirror.submit_frame(picture);
	}
	if(mirror.wants_top_frame()) {
		int top_x = device.top_screen_x, top_y = device.top_screen_y;
		// Only one eye is sent in 3D
		if(enabled_3d && (!interleaved) && (!device.is_second_top_screen_right)) {
			top_x = device.second_top_screen_x;
			top_y = device.second_top_screen_y;
		}
		// Stored turned by a quarter: x and y are swapped, and interleaved screen columns are stored rows
		if(vertical)
			std::swap(top_x, top_y);
		static uint16_t top_picture[BMP_TOP_WIDTH * BMP_TOP_HEIGHT];
		if(ir::mirror_extract_screen((const uint8_t*)frame, MAX_IN_VIDEO_SIZE, format, stride, top_x, top_y, device.base_rotation, BMP_TOP_WIDTH, BMP_TOP_HEIGHT, (interleaved && !vertical) ? 2 : 1, (interleaved && vertical) ? 2 : 1, top_picture))
			mirror.submit_top_frame(top_picture);
	}
}

static std::vector<ctl::Result> apply_external_settings(const std::vector<ctl::Setting> &settings, FrontendData *frontend_data, AudioData *audio_data, CaptureStatus *capture_status, ir::Manager &ir_manager) {
	std::vector<ctl::Result> results;
	const std::string state_before = layout_state_text(frontend_data, capture_status);
	ir::Config ir_config = ir_manager.get_config();
	bool layout_applied = false;
	bool ir_applied = false;

	for(const ctl::Setting &setting : settings) {
		std::string error;
		bool ok;
		// "ir_" settings are the ones of input_redirection.cfg: ir_ip, ir_enabled, ir_invert_y, ir_bind_home...
		if(setting.key.compare(0, 3, "ir_") == 0) {
			ok = apply_external_ir_setting(ir_config, setting.key.substr(3), setting.value, error);
			ir_applied = ir_applied || ok;
		}
		else {
			ok = apply_external_layout_setting(setting.key, setting.value, frontend_data, audio_data, capture_status, error);
			layout_applied = layout_applied || ok;
		}
		results.push_back({setting.key, ok, error});
	}

	if(layout_applied) {
		sanitize_enabled_info(frontend_data->joint_screen->m_info, frontend_data->top_screen->m_info, frontend_data->bot_screen->m_info);
		sanitize_display_data(&frontend_data->display_data);
		// Setting the windows up again flickers, so only do it if something actually changed
		if(layout_state_text(frontend_data, capture_status) != state_before)
			frontend_data->reload = true;
	}
	if(ir_applied && (!ir_manager.update_config_and_save(ir_config)))
		results.push_back({"input_redirection.cfg", false, "the settings were applied, but could not be saved to the file"});
	return results;
}

static int run_update_settings_client(int argc, char **argv) {
	int port = ctl::DEFAULT_PORT;
	bool update_mode = false;
	std::vector<std::string> assignments;
	for(int i = 1; i < argc; i++) {
		const std::string arg = argv[i];
		if(arg == "--update_settings") {
			update_mode = true;
			continue;
		}
		if(arg == "--control_port") {
			try {
				port = std::stoi((i + 1 < argc) ? argv[i + 1] : "x");
				i++;
			}
			catch(...) {
				fputs("Error with input for: --control_port\n", stderr);
				return ctl::CLIENT_BAD_USAGE;
			}
			continue;
		}
		if(update_mode)
			assignments.push_back(arg);
	}
	if((port < 0) || (port > 65535)) {
		fputs("The control port must be between 1 and 65535\n", stderr);
		return ctl::CLIENT_BAD_USAGE;
	}
	std::string output;
	const int code = ctl::send_update((uint16_t)port, assignments, 3000, output);
	fputs(output.c_str(), (code == ctl::CLIENT_OK) ? stdout : stderr);
	if(assignments.empty())
		fputs("Usage: cc3dsfs --update_settings name=value [name=value ...]\nExample: cc3dsfs --update_settings bot_fullscreen=0 bot_have_titlebar=1 ir_ip=192.168.1.50\n", stderr);
	return code;
}

static int mainVideoOutputCall(AudioData* audio_data, CaptureData* capture_data, override_all_data &override_data, volatile bool* can_do_output, ir::BottomMirror &bottom_mirror, ir::MicOutput &mic_output) {
	VideoOutputData *out_buf;
	double last_frame_time = 0.0;
	FrontendData frontend_data;
	ConsumerMutex draw_lock;
	reset_display_data(&frontend_data.display_data);
	reset_shared_data(&frontend_data.shared_data);
	frontend_data.display_data.mono_app_mode = override_data.mono_app;
	frontend_data.display_data.force_disable_mouse = override_data.always_prevent_mouse_showing;
	frontend_data.reload = true;
	bool skip_io = false;
	// Input redirection to a 3DS. Kept apart from the layouts/profiles, as it is about the
	// user's controller and 3DS, not about how the screens are shown.
	ir::Manager ir_manager;
	const std::string ir_cfg_path = get_base_path(false) + "input_redirection.cfg";
	frontend_data.shared_data.ir_manager = &ir_manager;
	if((!skip_io) && (!override_data.recovery_mode))
		ir_manager.load(ir_cfg_path);
	// Changes made from the Input Redirection menus are saved to the same file right away
	if(!skip_io) {
		ir_manager.set_autosave_path(ir_cfg_path);
		// Settings that only apply to a given controller (by VID:PID), added automatically when one is first used
		ir_manager.set_profiles_path(get_base_path(false) + "input_redirection_controllers.cfg");
	}
	if(override_data.ir_ip != "") {
		ir::Config ir_config = ir_manager.get_config();
		ir_config.ip = override_data.ir_ip;
		ir_config.enabled = true;
		ir_manager.set_config(ir_config);
	}
	if(ir::motion_backend_available())
		ir_manager.set_motion_source(ir::poll_motion_sdl, ir::close_motion_sdl, ir::configure_motion_sdl);
	ir_manager.set_serial_sink(ir::create_serial_pad());
	ir_manager.set_whoosh_player([&mic_output](const std::string &device, const std::string &path) {
		ir::WavClip clip;
		if(!ir::load_wav(path, clip) && !ir::load_wav("whoosh.wav", clip))
			return false;
		mic_output.play(device, clip.samples, clip.rate);
		return true;
	});
	ir_manager.start();
	// Sends the screens (and audio) to a second 3DS or an Android device if the settings say so (settings are in input_redirection.cfg)
	bottom_mirror.set_mic_sink([&mic_output](const std::string &device, const int16_t *samples, size_t count, uint32_t rate) {
		mic_output.push(device, samples, count, rate);
	});
	bottom_mirror.start(&ir_manager);
	ctl::Server control_server;
	bool did_first_connection = false;
	const double max_time_no_frames_allowed = MAX_ALLOWED_NO_FRAME_TIME;
	std::chrono::time_point<std::chrono::high_resolution_clock> start_time = std::chrono::high_resolution_clock::now();
	std::chrono::time_point<std::chrono::high_resolution_clock> last_valid_frame_time = start_time;
	std::chrono::time_point<std::chrono::high_resolution_clock> last_output_check_time = start_time;
	std::chrono::time_point<std::chrono::high_resolution_clock> last_connection_time = start_time;
	OutTextData out_text_data;

	// Lets a script change settings while running: cc3dsfs --update_settings name=value ...
	if((override_data.control_port > 0) && (override_data.control_port <= 65535)) {
		std::string control_error;
		if(!control_server.start((uint16_t)override_data.control_port, control_error))
			UpdateOutText(out_text_data, "Settings control disabled: " + control_error, "Settings control disabled", TEXT_KIND_WARNING);
	}
	int ret_val = 0;
	int poll_timeout = 0;
	const bool endianness = is_big_endian();
	bool force_cc_disables[CC_POSSIBLE_DEVICES_END];

	populate_force_disable_ccs(force_cc_disables, override_data);
	out_buf = new VideoOutputData;
	memset(out_buf, 0, sizeof(VideoOutputData));

	draw_lock.unlock();
	WindowScreen *top_screen = new WindowScreen(ScreenType::TOP, &capture_data->status, &frontend_data.display_data, &frontend_data.shared_data, audio_data, &draw_lock, override_data.disable_frame_blending);
	WindowScreen *bot_screen = new WindowScreen(ScreenType::BOTTOM, &capture_data->status, &frontend_data.display_data, &frontend_data.shared_data, audio_data, &draw_lock, override_data.disable_frame_blending);
	WindowScreen *joint_screen = new WindowScreen(ScreenType::JOINT, &capture_data->status, &frontend_data.display_data, &frontend_data.shared_data, audio_data, &draw_lock, override_data.disable_frame_blending);
	frontend_data.top_screen = top_screen;
	frontend_data.bot_screen = bot_screen;
	frontend_data.joint_screen = joint_screen;

	if(!override_data.recovery_mode)
		load_layout_file(override_data.loaded_profile, &frontend_data, audio_data, out_text_data, &capture_data->status, skip_io, false, true);
	if(override_data.volume != DEFAULT_NO_VOLUME_VALUE)
		audio_data->set_audio_volume(override_data.volume);
	override_set_data_to_screen_info(override_data.override_top_bot_data, frontend_data.joint_screen->m_info);
	override_set_data_to_screen_info(override_data.override_top_data, frontend_data.top_screen->m_info);
	override_set_data_to_screen_info(override_data.override_bot_data, frontend_data.bot_screen->m_info);
	sanitize_enabled_info(frontend_data.joint_screen->m_info, frontend_data.top_screen->m_info, frontend_data.bot_screen->m_info);
	// Due to the risk for seizures, at the start of the program, set BFI to false!
	top_screen->m_info.bfi = false;
	bot_screen->m_info.bfi = false;
	joint_screen->m_info.bfi = false;

	top_screen->build();
	bot_screen->build();
	joint_screen->build();

	std::thread top_thread(screen_display_thread, top_screen);
	std::thread bot_thread(screen_display_thread, bot_screen);
	std::thread joint_thread(screen_display_thread, joint_screen);

	bool last_connected = false;
	int no_data_consecutive = 0;

	if(override_data.print_controller_list)
		joystick_print_all(true);

	while(capture_data->status.running) {
		check_for_first_connection(did_first_connection, start_time, capture_data, &frontend_data, force_cc_disables, override_data, out_text_data, ret_val, last_connection_time);
		if(!capture_data->status.running)
			break;

		bool polled = false;
		bool poll_everything = true;
		if(poll_timeout > 0) {
			poll_everything = false;
			poll_timeout--;
		}
		else if(frontend_data.shared_data.input_data.fast_poll)
			poll_timeout = LOW_POLL_DIVISOR;
		VideoOutputData *chosen_buf = out_buf;
		InputVideoDataType video_data_type = VIDEO_DATA_RGB;
		bool blank_out = false;
		bool update_rendered_buffer = true;
		bool is_connected = capture_data->status.connected;
		if(is_connected != last_connected) {
			update_connected_specific_settings(&frontend_data, capture_data->status.device);
			no_data_consecutive = 0;
			last_valid_frame_time = std::chrono::high_resolution_clock::now();
		}
		last_connected = is_connected;
		if(is_connected) {
			if(no_data_consecutive > NO_DATA_CONSECUTIVE_THRESHOLD)
				no_data_consecutive = NO_DATA_CONSECUTIVE_THRESHOLD;
			capture_data->status.video_wait.update_time_multiplier(get_time_multiplier(capture_data, no_data_consecutive >= NO_DATA_CONSECUTIVE_THRESHOLD));

			bool do_periodic_check = frontend_data.display_data.fixed_output_framerate;
			double target_frametime = 1.0 / frontend_data.display_data.target_fixed_output_framerate;
			bool timed_out = false;
			if(do_periodic_check) {
				auto curr_time = std::chrono::high_resolution_clock::now();
				std::chrono::duration<double> diff = curr_time - last_output_check_time;
				double to_sleep_time = target_frametime - diff.count();
				if(to_sleep_time > 0)
					precise_sleep(to_sleep_time * 1000.0);
				last_output_check_time = std::chrono::high_resolution_clock::now();
				timed_out = true;
			}
			else
				timed_out = !capture_data->status.video_wait.timed_lock();

			bool data_processed = false;
			CaptureDataSingleBuffer* data_buffer = capture_data->data_buffers.GetReaderBuffer(CAPTURE_READER_VIDEO);
			if(data_buffer != NULL) {
				last_frame_time = data_buffer->time_in_buf;
				if(data_buffer->read >= get_video_in_size(capture_data, data_buffer->is_3d, data_buffer->should_be_3d, data_buffer->buffer_video_data_type)) {
					if(capture_data->status.cooldown_curr_in || (!capture_data->status.connected))
						blank_out = true;
					else {
						video_data_type = data_buffer->buffer_video_data_type;
						{
							// Touch keys and their pointer stay inside the bottom picture, shown on a window or not
							const CropData *bot = (frontend_data.joint_screen->m_info.window_enabled ? frontend_data.joint_screen : frontend_data.bot_screen)->current_crop();
							if((bot->bot_width > 0) && (bot->bot_height > 0))
								ir_manager.set_touch_crop(bot->bot_x, HEIGHT_3DS - bot->bot_y - bot->bot_height, bot->bot_width, bot->bot_height);
							else
								ir_manager.set_touch_crop(0, 0, BOT_WIDTH_3DS, HEIGHT_3DS);
						}
						bool conversion_success = convertVideoToOutput(out_buf, endianness, data_buffer, &capture_data->status, frontend_data.display_data.interleaved_3d);
						if(!conversion_success)
							UpdateOutText(out_text_data, "", "Video conversion failed...", TEXT_KIND_NORMAL);
						else if(bottom_mirror.wants_frame() || bottom_mirror.wants_top_frame())
							{
								// The joint window decides the crop when it is open, else each screen's own window setting
								const bool joint = frontend_data.joint_screen->m_info.window_enabled;
								const CropData *top = (joint ? frontend_data.joint_screen : frontend_data.top_screen)->current_crop();
								const CropData *bot = (joint ? frontend_data.joint_screen : frontend_data.bot_screen)->current_crop();
								bottom_mirror.set_crop(true, top->top_x, top->top_y, top->top_width, top->top_height);
								bottom_mirror.set_crop(false, bot->bot_x, bot->bot_y, bot->bot_width, bot->bot_height);
							}
							submit_mirror_frames(bottom_mirror, &capture_data->status, out_buf, video_data_type, frontend_data.display_data.interleaved_3d);
					}
					last_valid_frame_time = std::chrono::high_resolution_clock::now();
					no_data_consecutive = 0;
					data_processed = true;
				}
				capture_data->data_buffers.ReleaseReaderBuffer(CAPTURE_READER_VIDEO);
			}
			if(!data_processed) {
				auto curr_time = std::chrono::high_resolution_clock::now();
				const std::chrono::duration<double> diff = curr_time - last_valid_frame_time;
				if(diff.count() > max_time_no_frames_allowed)
					blank_out = true;
				if(capture_data->status.cooldown_curr_in || (!capture_data->status.connected))
					blank_out = true;
				no_data_consecutive++;
				if(!blank_out)
					update_rendered_buffer = false;
			}
			last_connection_time = std::chrono::high_resolution_clock::now();
		}
		else {
			default_sleep();
			blank_out = true;
		}

		if(blank_out) {
			last_frame_time = 0.0;
			chosen_buf = NULL;
		}

		if(frontend_data.shared_data.input_data.fast_poll)
			poll_all_windows(&frontend_data, poll_everything, polled);

		*can_do_output = should_do_output(&frontend_data);

		if(*can_do_output)
			update_output(&frontend_data, last_frame_time, chosen_buf, video_data_type, update_rendered_buffer);

		if(!frontend_data.shared_data.input_data.fast_poll)
			poll_all_windows(&frontend_data, poll_everything, polled);

		int load_index = 0;
		int save_index = 0;

		if(top_screen->scheduled_split() || bot_screen->scheduled_split()) {
			top_screen->m_info.window_enabled = false;
			bot_screen->m_info.window_enabled = false;
			joint_screen->m_info.window_enabled = true;
		}
		if(joint_screen->scheduled_split()) {
			top_screen->m_info.window_enabled = true;
			bot_screen->m_info.window_enabled = true;
			joint_screen->m_info.window_enabled = false;
		}

		bool asked_for_connect = top_screen->open_capture() || bot_screen->open_capture() || joint_screen->open_capture();
		if(asked_for_connect || should_do_periodic_connection_try(&frontend_data.shared_data, capture_data->status.connected, last_connection_time)) {
			if(did_first_connection && (*can_do_output)) {
				capture_data->status.connected = connect(asked_for_connect, capture_data, &frontend_data, force_cc_disables);
				if(capture_data->status.connected || asked_for_connect)
					SuccessConnectionOutTextGenerator(out_text_data, capture_data);
				last_connection_time = std::chrono::high_resolution_clock::now();
			}
		}

		check_close_application(top_screen, capture_data, ret_val);
		check_close_application(bot_screen, capture_data, ret_val);
		check_close_application(joint_screen, capture_data, ret_val);
		if(override_data.auto_close && (!capture_data->status.connected)) {
			capture_data->status.running = false;
			ret_val = -4;
		}
		
		if((load_index = top_screen->load_data()) || (load_index = bot_screen->load_data()) || (load_index = joint_screen->load_data())) {
			// This value should only be loaded when starting the program...
			bool previous_last_connected_ds = frontend_data.display_data.last_connected_ds;
			load_layout_file(load_index, &frontend_data, audio_data, out_text_data, &capture_data->status, skip_io, true, false);
			frontend_data.display_data.last_connected_ds = previous_last_connected_ds;
		}
		
		if((save_index = top_screen->save_data()) || (save_index = bot_screen->save_data()) || (save_index = joint_screen->save_data())) {
			save_layout_file(save_index, &frontend_data, audio_data, out_text_data, &capture_data->status, skip_io, true);
			top_screen->update_save_menu();
			bot_screen->update_save_menu();
			joint_screen->update_save_menu();
		}

		if(audio_data->has_text_to_print()) {
			UpdateOutText(out_text_data, "", audio_data->text_to_print(), TEXT_KIND_NORMAL);
		}

		control_server.poll([&](const std::vector<ctl::Setting> &settings) {
			return apply_external_settings(settings, &frontend_data, audio_data, &capture_data->status, ir_manager);
		});

		ir::Status ir_status;
		std::string ir_text;
		if(ir_manager.consume_status_change(ir_status, ir_text))
			UpdateOutText(out_text_data, ir_text, ir_text, (ir_status == ir::Status::RETRYING) ? TEXT_KIND_WARNING : TEXT_KIND_NORMAL);

		{
			ir::MirrorStatus mirror_status;
			std::string mirror_text;
			if(bottom_mirror.consume_status_change(mirror_status, mirror_text))
				UpdateOutText(out_text_data, mirror_text, mirror_text, ((mirror_status == ir::MirrorStatus::PORT_IN_USE) || (mirror_status == ir::MirrorStatus::NO_VIDEO)) ? TEXT_KIND_WARNING : TEXT_KIND_NORMAL);
			std::string mirror_notice;
			if(bottom_mirror.consume_notice(mirror_notice))
				UpdateOutText(out_text_data, mirror_notice, mirror_notice, TEXT_KIND_NORMAL);
		}
		{
			// Messages of the virtual mouse and of the motion data switch: shown on every screen like the other IR messages
			std::string ir_notification_text;
			int ir_notification_kind;
			while(ir_manager.consume_notification(ir_notification_text, ir_notification_kind))
				UpdateOutText(out_text_data, ir_notification_text, ir_notification_text, (ir_notification_kind == 2) ? TEXT_KIND_ERROR : ((ir_notification_kind == 1) ? TEXT_KIND_SUCCESS : TEXT_KIND_NORMAL));
		}
		{
			// What the motion backend (SDL2) is doing, printed whenever it changes (not only in debug mode)
			static std::string ir_motion_status_prev;
			const std::string ir_motion_status = ir::motion_backend_status();
			if(ir_motion_status != ir_motion_status_prev) {
				ir_motion_status_prev = ir_motion_status;
				ActualConsoleOutText("IR motion: " + ir_motion_status);
			}
			static std::string ir_profile_status_prev;
			const std::string ir_profile_status = ir_manager.get_profile_status();
			if(ir_profile_status != ir_profile_status_prev) {
				ir_profile_status_prev = ir_profile_status;
				ActualConsoleOutText("IR controller profile: " + ir_profile_status);
			}
		}
		if(override_data.ir_debug) {
			static ir::JoystickSnapshot ir_debug_prev;
			const ir::JoystickSnapshot ir_debug_now = ir_manager.get_joystick_snapshot();
			for(int b = 0; b < ir::MAX_JOY_BUTTONS; b++)
				if(ir_debug_now.buttons[b] != ir_debug_prev.buttons[b])
					ActualConsoleOutText("IR debug: button:" + std::to_string(b) + (ir_debug_now.buttons[b] ? " pressed" : " released"));
			for(int a = 0; a < ir::NUM_JOY_AXES; a++) {
				// Only report when crossing the same +/-0.5 threshold the bindings use
				const int now_state = (ir_debug_now.axes[a] > 0.5f) ? 1 : ((ir_debug_now.axes[a] < -0.5f) ? -1 : 0);
				const int prev_state = (ir_debug_prev.axes[a] > 0.5f) ? 1 : ((ir_debug_prev.axes[a] < -0.5f) ? -1 : 0);
				if(now_state != prev_state)
					ActualConsoleOutText("IR debug: axis " + std::to_string(a) + ((now_state == 1) ? " is above +0.5 (axis+:" : ((now_state == -1) ? " is below -0.5 (axis-:" : " back to center (axis:")) + std::to_string(a) + ")");
			}
			ir_debug_prev = ir_debug_now;

			// What is actually being sent to the 3DS. Buttons are active-low (a 1 means released).
			static uint8_t ir_debug_prev_frame[ir::FRAME_SIZE] = {};
			uint8_t ir_debug_frame[ir::FRAME_SIZE];
			ir_manager.get_last_frame(ir_debug_frame);
			if(memcmp(ir_debug_frame, ir_debug_prev_frame, ir::FRAME_SIZE) != 0) {
				auto word = [&](int i) { return (uint32_t)ir_debug_frame[i] | ((uint32_t)ir_debug_frame[i + 1] << 8) | ((uint32_t)ir_debug_frame[i + 2] << 16) | ((uint32_t)ir_debug_frame[i + 3] << 24); };
				std::ostringstream ir_debug_text;
				ir_debug_text << std::hex << std::uppercase << "IR debug: sending buttons=0x" << word(0) << " touch=0x" << word(4) << " circlepad=0x" << word(8) << " cstick=0x" << word(12) << " interface(home=bit0,power=bit1,power_long=bit2)=0x" << word(16);
				ActualConsoleOutText(ir_debug_text.str());
				memcpy(ir_debug_prev_frame, ir_debug_frame, ir::FRAME_SIZE);
			}

			// Motion data (gyro/accelerometer) changes all the time, so only report it twice per second.
			// Raw 3DS units: use them to check the axis maps and scales in input_redirection.cfg.
			static auto ir_debug_motion_time = std::chrono::steady_clock::now();
			const auto ir_debug_motion_now = std::chrono::steady_clock::now();
			if(ir_debug_motion_now - ir_debug_motion_time >= std::chrono::milliseconds(500)) {
				ir_debug_motion_time = ir_debug_motion_now;
				// What the virtual mouse costs, when it is on: asking the window system where things are (the window does
				// it now and then), and how many cursor position events are sent to the system
				uint32_t ir_mouse_queries, ir_mouse_events;
				double ir_mouse_average_us, ir_mouse_maximum_us;
				if(ir_manager.is_mouse_mode_active() && ir_manager.consume_mouse_stats(ir_mouse_queries, ir_mouse_average_us, ir_mouse_maximum_us, ir_mouse_events))
					ActualConsoleOutText("IR debug: virtual mouse: " + std::to_string(ir_mouse_events) + " cursor moves, " + std::to_string(ir_mouse_queries) + " window system queries (" + std::to_string((int)ir_mouse_average_us) + " us on average, " + std::to_string((int)ir_mouse_maximum_us) + " us at most) in the last 0.5 s");
				// How long the sender waits for the controller (a slow one delays the buttons too)
				double ir_poll_average_us, ir_poll_maximum_us;
				if(ir_manager.consume_motion_poll_stats(ir_poll_average_us, ir_poll_maximum_us))
					ActualConsoleOutText("IR debug: reading the controller takes " + std::to_string((int)ir_poll_average_us) + " us on average, " + std::to_string((int)ir_poll_maximum_us) + " us at most");
				uint8_t ir_debug_motion[ir::MOTION_EXT_SIZE];
				if(ir_manager.get_last_motion(ir_debug_motion)) {
					auto s16 = [&](int i) { return (int)(int16_t)((uint16_t)ir_debug_motion[i] | ((uint16_t)ir_debug_motion[i + 1] << 8)); };
					ActualConsoleOutText("IR debug: motion accel(x,y,z)=" + std::to_string(s16(0)) + "," + std::to_string(s16(2)) + "," + std::to_string(s16(4)) + " gyro(roll,pitch,yaw)=" + std::to_string(s16(6)) + "," + std::to_string(s16(8)) + "," + std::to_string(s16(10)));
				}
			}
		}

		if(capture_data->status.new_error_text) {
			UpdateOutText(out_text_data, capture_data->status.detailed_error_text, capture_data->status.graphical_error_text, TEXT_KIND_ERROR);
			capture_data->status.new_error_text = false;
		}

		top_screen->process_own_out_text_data();
		bot_screen->process_own_out_text_data();
		joint_screen->process_own_out_text_data();
		if((!out_text_data.consumed) && (!frontend_data.reload)) {
			ConsumeOutText(out_text_data, false);
			top_screen->print_notification(out_text_data.small_text, out_text_data.kind);
			bot_screen->print_notification(out_text_data.small_text, out_text_data.kind);
			joint_screen->print_notification(out_text_data.small_text, out_text_data.kind);
			out_text_data.consumed = true;
		}
	}

	if(override_data.print_controller_list)
		joystick_print_all(false);

	bottom_mirror.stop();
	ir_manager.stop();
	if(!skip_io)
		ir_manager.save(ir_cfg_path);

	top_screen->end();
	bot_screen->end();
	joint_screen->end();

	top_thread.join();
	bot_thread.join();
	joint_thread.join();

	top_screen->after_thread_join();
	bot_screen->after_thread_join();
	joint_screen->after_thread_join();

	if(override_data.auto_save)
		save_layout_file(override_data.loaded_profile, &frontend_data, audio_data, out_text_data, &capture_data->status, skip_io, false);

	top_screen->process_own_out_text_data(false);
	bot_screen->process_own_out_text_data(false);
	joint_screen->process_own_out_text_data(false);
	ConsumeOutText(out_text_data);

	delete out_buf;
	return ret_val;
}

static bool create_folder(const std::string path) {
	try {
		#if (!defined(_MSC_VER)) || (_MSC_VER > 1916)
		std::filesystem::create_directories(path);
		#else
		std::experimental::filesystem::create_directories(path);
		#endif
		return true;
	}
	catch(...) {
		ActualConsoleOutTextError("Error creating folder " + path);
	}
	return false;
}

static bool create_file(const std::string path, std::string base_content) {
	try {
		#if (!defined(_MSC_VER)) || (_MSC_VER > 1916)
		bool file_exists = std::filesystem::exists(path);
		#else
		bool file_exists = std::experimental::filesystem::exists(path);
		#endif
		if(file_exists)
			return true;
		std::ofstream file(path, std::ios_base::app | std::ios_base::out);
		if(!file.good()) {
			ActualConsoleOutTextError("Error creating file " + path);
			return false;
		}
		file << base_content << std::endl;
		file.close();
		return true;
	}
	catch(...) {
		ActualConsoleOutTextError("Error creating file " + path);
	}
	return false;
}

static bool create_out_folder() {
	bool success = create_folder(get_base_path(false, false));
	if(!success)
		create_folder(get_base_path(false));
	create_folder(get_base_path(true));
	create_folder(get_base_path_keys());
	create_folder(get_base_path_device_specific_configs());
	create_file(get_optimize_keys_file_path(true), "THIS-ISAN-EXAM-PLE0-KEY0\nONE0-LINE-FOR0-ONE0-KEY0");
	create_file(get_optimize_keys_file_path(false), "THIS-ISAN-EXAM-PLE0-KEY0\nONE0-LINE-FOR0-ONE0-KEY0");
	return success;
}

static bool parse_existence_arg(int &index, char **argv, bool &target, bool existence_value, std::string to_check) {
	if(argv[index] != to_check)
		return false;
	target = existence_value;
	return true;
}

static bool parse_int_arg(int &index, int argc, char **argv, int &target, std::string to_check) {
	if(argv[index] != to_check)
		return false;
	if((++index) >= argc)
		return true;
	try {
		target = std::stoi(argv[index]);
	}
	catch(...) {
		ActualConsoleOutTextError("Error with input for: " + to_check);
	}
	return true;
}

static bool parse_double_arg(int &index, int argc, char **argv, double &target, std::string to_check) {
	if(argv[index] != to_check)
		return false;
	if((++index) >= argc)
		return true;
	try {
		target = std::stod(argv[index]);
	}
	catch(...) {
		ActualConsoleOutTextError("Error with input for: " + to_check);
	}
	return true;
}

static bool parse_string_arg(int &index, int argc, char **argv, std::string &target, std::string to_check) {
	if(argv[index] != to_check)
		return false;
	if((++index) >= argc)
		return true;
	try {
		target = std::string(argv[index]);
	}
	catch(...) {
		ActualConsoleOutTextError("Error with input for: " + to_check);
	}
	return true;
}

// Options about where the settings are loaded from and saved to. Returns true if argv[i] was one of them.
static bool parse_storage_arg(int &i, int argc, char **argv, override_all_data &override_data, bool &config_dir_requested) {
	// Same as --profile, but the profile is not saved over when the program closes
	if(parse_int_arg(i, argc, argv, override_data.loaded_profile, "--profile_no_save")) {
		override_data.auto_save = false;
		return true;
	}
	// Folder for all the config files. (--config_path is accepted as well)
	if(parse_string_arg(i, argc, argv, override_data.config_dir, "--config_dir") || parse_string_arg(i, argc, argv, override_data.config_dir, "--config_path")) {
		config_dir_requested = true;
		return true;
	}
	return false;
}

int main(int argc, char **argv) {
	// "--update_settings name=value ...": talks to an already running cc3dsfs instead of starting a new one
	for(int i = 1; i < argc; i++)
		if(std::string(argv[i]) == "--update_settings")
			return run_update_settings_client(argc, argv);
	init_threads();
	init_start_time();
	int page_up_id = -1;
	int page_down_id = -1;
	int enter_id = -1;
	int power_id = -1;
	bool use_pud_up = true;
	volatile bool can_do_output = true;
	bool mono_app_default_value = false;
	std::string touch_file_path = "";
	bool config_dir_requested = false;
	#ifdef ANDROID_COMPILATION
		mono_app_default_value = true;
	#endif
	override_all_data override_data;
	override_data.mono_app = mono_app_default_value;
	for (int i = 1; i < argc; i++) {
		if(parse_existence_arg(i, argv, override_data.mono_app, !mono_app_default_value, "--mono_app"))
			continue;
		if(parse_existence_arg(i, argv, override_data.recovery_mode, true, "--recovery_mode"))
			continue;
		if(parse_existence_arg(i, argv, override_data.disable_frame_blending, true, "--no_frame_blend"))
			continue;
		if(parse_int_arg(i, argc, argv, override_data.override_top_bot_data.pos_x, "--pos_x_both"))
			continue;
		if(parse_int_arg(i, argc, argv, override_data.override_top_bot_data.pos_y, "--pos_y_both"))
			continue;
		if(parse_double_arg(i, argc, argv, override_data.override_top_bot_data.scaling, "--scaling_both"))
			continue;
		if(parse_int_arg(i, argc, argv, override_data.override_top_bot_data.enabled, "--enabled_both"))
			continue;
		if(parse_int_arg(i, argc, argv, override_data.override_top_data.pos_x, "--pos_x_top"))
			continue;
		if(parse_int_arg(i, argc, argv, override_data.override_top_data.pos_y, "--pos_y_top"))
			continue;
		if(parse_double_arg(i, argc, argv, override_data.override_top_data.scaling, "--scaling_top"))
			continue;
		if(parse_int_arg(i, argc, argv, override_data.override_top_data.enabled, "--enabled_top"))
			continue;
		if(parse_int_arg(i, argc, argv, override_data.override_bot_data.pos_x, "--pos_x_low"))
			continue;
		if(parse_int_arg(i, argc, argv, override_data.override_bot_data.pos_y, "--pos_y_low"))
			continue;
		if(parse_double_arg(i, argc, argv, override_data.override_bot_data.scaling, "--scaling_low"))
			continue;
		if(parse_int_arg(i, argc, argv, override_data.override_bot_data.enabled, "--enabled_low"))
			continue;
		if(parse_int_arg(i, argc, argv, override_data.volume, "--volume"))
			continue;
		if(parse_existence_arg(i, argv, override_data.no_audio, true, "--no_audio"))
			continue;
		if(parse_existence_arg(i, argv, override_data.always_prevent_mouse_showing, true, "--no_cursor"))
			continue;
		if(parse_existence_arg(i, argv, override_data.auto_connect_to_first, true, "--auto_connect"))
			continue;
		if(parse_existence_arg(i, argv, override_data.auto_close, true, "--auto_close"))
			continue;
		if(parse_existence_arg(i, argv, override_data.quit_on_first_connection_failure, true, "--failure_close"))
			continue;
		if(parse_existence_arg(i, argv, override_data.force_disable_nisetro_ds, true, "--no_nisetro"))
			continue;
		if(parse_existence_arg(i, argv, override_data.force_disable_optimize_old_3ds, true, "--no_opt_o3ds_cc"))
			continue;
		if(parse_existence_arg(i, argv, override_data.force_disable_optimize_new_3ds_v2, true, "--no_opt_n3ds2_cc"))
			continue;
		if(parse_existence_arg(i, argv, override_data.force_disable_optimize_old_old_2ds, true, "--no_opt_o2ds_cc"))
			continue;
		if(parse_storage_arg(i, argc, argv, override_data, config_dir_requested))
			continue;
		if(parse_int_arg(i, argc, argv, override_data.loaded_profile, "--profile"))
			continue;
		if(parse_existence_arg(i, argv, override_data.auto_save, false, "--no_auto_save"))
			continue;
		if(parse_existence_arg(i, argv, override_data.print_controller_list, true, "--list_joysticks"))
			continue;
		if(parse_string_arg(i, argc, argv, touch_file_path, "--touch_file"))
			continue;
		if(parse_string_arg(i, argc, argv, override_data.ir_ip, "--ir_ip"))
			continue;
		if(parse_int_arg(i, argc, argv, override_data.control_port, "--control_port"))
			continue;
		if(parse_existence_arg(i, argv, override_data.ir_debug, true, "--ir_debug"))
			continue;
		#ifdef RASPI
		if(parse_int_arg(i, argc, argv, page_up_id, "--pi_select"))
			continue;
		if(parse_int_arg(i, argc, argv, page_down_id, "--pi_menu"))
			continue;
		if(parse_int_arg(i, argc, argv, enter_id, "--pi_enter"))
			continue;
		if(parse_int_arg(i, argc, argv, power_id, "--pi_power"))
			continue;
		if(parse_existence_arg(i, argv, use_pud_up, false, "--pi_pud_down"))
			continue;
		#endif
		std::string mono_app_action_str = "Enables";
		std::string default_mono_app_strn = "Disabled";
		if(mono_app_default_value) {
			mono_app_action_str = "Disables";
			default_mono_app_strn = "Enabled";
		}
		ActualConsoleOutText("Help:");
		ActualConsoleOutText("  --mono_app        " + mono_app_action_str + " special mode for when only this application");
		ActualConsoleOutText("                    should run on the system. " + default_mono_app_strn + " by default.");
		ActualConsoleOutText("  --recovery_mode   Resets to the defaults.");
		ActualConsoleOutText("  --pos_x_both      Set default x position for the window with both screens.");
		ActualConsoleOutText("  --pos_y_both      Set default y position for the window with both screens.");
		ActualConsoleOutText("  --scaling_both    Overrides the scale factor for the window with both screens.");
		ActualConsoleOutText("  --enabled_both    Overrides the presence of the window with both screens.");
		ActualConsoleOutText("                    1 On, 0 Off.");
		ActualConsoleOutText("  --pos_x_top       Set default x position for the top screen's window.");
		ActualConsoleOutText("  --pos_y_top       Set default y position for the top screen's window.");
		ActualConsoleOutText("  --scaling_top     Overrides the top screen window's scale factor.");
		ActualConsoleOutText("  --enabled_top     Overrides the presence of the top screen's window.");
		ActualConsoleOutText("                    1 On, 0 Off.");
		ActualConsoleOutText("  --pos_x_low       Set default x position for the bottom screen's window.");
		ActualConsoleOutText("  --pos_y_low       Set default y position for the bottom screen's window.");
		ActualConsoleOutText("  --scaling_low     Overrides the bottom screen window's scale factor.");
		ActualConsoleOutText("  --enabled_low     Overrides the presence of the bottom screen's window.");
		ActualConsoleOutText("                    1 On, 0 Off.");
		ActualConsoleOutText("  --no_frame_blend  Disables support for frame blending shader.");
		ActualConsoleOutText("                    May improve compatibility with lower end hardware.");
		ActualConsoleOutText("  --volume          Overrides the saved volume for the audio. 0 - 200");
		ActualConsoleOutText("  --no_audio        Disables audio output and processing completely.");
		ActualConsoleOutText("  --no_cursor       Prevents the mouse cursor from showing, unless moved.");
		ActualConsoleOutText("  --auto_connect    Automatically connects to the first available device,");
		ActualConsoleOutText("                    even if multiple are present.");
		ActualConsoleOutText("  --failure_close   Automatically closes the software if the first connection");
		ActualConsoleOutText("                    doesn't succeed.");
		ActualConsoleOutText("  --auto_close      Automatically closes the software on disconnect.");
		ActualConsoleOutText("  --no_nisetro      Force disables Nisetro DS(i) Capture Card.");
		ActualConsoleOutText("  --no_opt_o3ds_cc  Force disables Optimize Old 3DS Capture Card.");
		ActualConsoleOutText("  --no_opt_n3ds2_cc Force disables Optimize New 3DS V2 Capture Card.");
		ActualConsoleOutText("  --no_opt_o2ds_cc  Force disables Optimize Old 2DS 2014 Capture Card.");
		ActualConsoleOutText("  --profile         Loads the profile with the specified ID at startup");
		ActualConsoleOutText("                    instead of the default one. When the program closes,");
		ActualConsoleOutText("                    the data is also saved to the specified profile.");
		ActualConsoleOutText("  --profile_no_save Same as --profile, but the data is not saved to the");
		ActualConsoleOutText("                    profile when the program closes.");
		ActualConsoleOutText("  --no_auto_save    Disables automatic save when closing the software.");
		ActualConsoleOutText("  --config_dir PATH Uses this folder for all the config files, instead of");
		ActualConsoleOutText("                    the default one (--config_path works too).");
		ActualConsoleOutText("  --list_joysticks  Prints a list of all the detected joysticks.");
		ActualConsoleOutText("  --touch_file      Path of a file that the program should create when exiting.");
		ActualConsoleOutText("  --ir_ip IP        Sends controller/touch input to the 3DS at IP (InputRedirection).");
		ActualConsoleOutText("                    Enables input redirection and saves the address.");
		ActualConsoleOutText("  --update_settings name=value ...");
		ActualConsoleOutText("                    Changes settings of a cc3dsfs which is already running, e.g.");
		ActualConsoleOutText("                    --update_settings bot_fullscreen=0 bot_have_titlebar=1 ir_ip=192.168.1.50");
		ActualConsoleOutText("                    Also supports pos_x_both/top/low, pos_y_both/top/low,");
		ActualConsoleOutText("                    scaling_both/top/low and enabled_both/top/low.");
		ActualConsoleOutText("  --control_port N  Local port used by --update_settings (default 47951). 0 turns it off.");
		ActualConsoleOutText("  --ir_debug        Prints which controller buttons/axes are pressed (to find the numbers for bindings).");
		#ifdef RASPI
		ActualConsoleOutText("  --pi_select ID    Specifies ID for the select GPIO button.");
		ActualConsoleOutText("  --pi_menu ID      Specifies ID for the menu GPIO button.");
		ActualConsoleOutText("  --pi_enter ID     Specifies ID for the enter GPIO button.");
		ActualConsoleOutText("  --pi_power ID     Specifies ID for the poweroff GPIO button.");
		ActualConsoleOutText("  --pi_pud_down     Sets the pull-up GPIO mode to down. Default is up.");
		#endif
		return 0;
	}
	if(config_dir_requested) {
		if(override_data.config_dir.empty()) {
			// Quietly using the default folder would defeat the point of asking for another one
			ActualConsoleOutTextError("--config_dir needs the path of a folder.");
			return 1;
		}
		set_config_dir_override(override_data.config_dir);
	}
	create_out_folder();
	init_extra_buttons_poll(page_up_id, page_down_id, enter_id, power_id, use_pud_up);
	AudioData audio_data;
	audio_data.reset();
	CaptureData* capture_data = new CaptureData;
	capture_init();

	std::thread capture_thread(captureCall, capture_data);
	// Used by both the audio and the video thread. MicOutput first: it has to outlive the mirror thread
	ir::MicOutput mic_output;
	ir::BottomMirror bottom_mirror;
	std::thread audio_thread;
	if(!override_data.no_audio)
		audio_thread = std::thread(soundCall, &audio_data, capture_data, &can_do_output, &bottom_mirror);

	int ret_val = mainVideoOutputCall(&audio_data, capture_data, override_data, &can_do_output, bottom_mirror, mic_output);
	if(!override_data.no_audio)
		audio_thread.join();
	capture_thread.join();
	delete capture_data;
	end_extra_buttons_poll();
	capture_close();
	complete_threads();

	if(touch_file_path != "")
		touch_file_at_path(touch_file_path);

	return ret_val;
}
