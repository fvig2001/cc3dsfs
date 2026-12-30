#include <cmath>

#include "frontend.hpp"
#include "SFML/Audio/PlaybackDevice.hpp"
#include "devicecapture.hpp"
#include "InputRedirection.hpp"
#include "MicOutput.hpp"

#define FPS_WINDOW_SIZE 64

static const int is_battery_levels[] = {1, 5, 12, 25, 50, 100};
static const int partner_ctr_battery_levels[] = {0, 1, 10, 30, 60, 100};

static const sf::VideoMode default_fs_mode_4_5k_macos = sf::VideoMode({4480, 2520});
static const sf::VideoMode default_fs_mode_4k_macos = sf::VideoMode({4096, 2304});
static const sf::VideoMode default_fs_mode_4k = sf::VideoMode({3840, 2160});
static const sf::VideoMode default_fs_mode_1440p = sf::VideoMode({2560, 1440});
static const sf::VideoMode default_fs_mode_4_5k_half_macos = sf::VideoMode({2240, 1260});
static const sf::VideoMode default_fs_mode_4k_half_macos = sf::VideoMode({2048, 1152});
static const sf::VideoMode default_fs_mode_1080p = sf::VideoMode({1920, 1080});
static const sf::VideoMode default_fs_mode_1050p = sf::VideoMode({1680, 1050});
static const sf::VideoMode default_fs_mode_900p = sf::VideoMode({1600, 900});
static const sf::VideoMode default_fs_mode_720p = sf::VideoMode({1280, 720});
static const sf::VideoMode default_fs_mode_600p = sf::VideoMode({800, 600});
static const sf::VideoMode default_fs_mode_480p = sf::VideoMode({720, 480});
static const sf::VideoMode default_fs_mode_240p = sf::VideoMode({400, 240});
static const sf::VideoMode default_fs_mode_240p_2 = sf::VideoMode({320, 240});

static const sf::VideoMode* default_fs_modes[] = {
&default_fs_mode_4_5k_macos,
&default_fs_mode_4k_macos,
&default_fs_mode_4k,
&default_fs_mode_1440p,
&default_fs_mode_4_5k_half_macos,
&default_fs_mode_4k_half_macos,
&default_fs_mode_1080p,
&default_fs_mode_1050p,
&default_fs_mode_900p,
&default_fs_mode_720p,
&default_fs_mode_600p,
&default_fs_mode_480p,
&default_fs_mode_240p,
&default_fs_mode_240p_2,
};

static void check_held_reset(bool value, HeldTime &action_time) {
	if(value) {
		if(!action_time.started) {
			action_time.start_time = std::chrono::high_resolution_clock::now();
			action_time.started = true;
		}
	}
	else
		action_time.started = false;
}

static float check_held_diff(std::chrono::time_point<std::chrono::high_resolution_clock> &curr_time, HeldTime &action_time) {
	if(!action_time.started)
		return 0.0;
	const std::chrono::duration<float> diff = curr_time - action_time.start_time;
	return diff.count();
}

static bool is_shortcut_valid() {
	return ((get_extra_button_name(sf::Keyboard::Key::Enter) != "") || (get_extra_button_name(sf::Keyboard::Key::PageUp) != ""));
}

void FPSArrayInit(FPSArray *array) {
	array->data = new double[FPS_WINDOW_SIZE];
	array->index = 0;
}

void FPSArrayDestroy(FPSArray *array) {
	delete []array->data;
}

void FPSArrayInsertElement(FPSArray *array, double frame_time) {
	if(array->index < 0)
		array->index = 0;
	double rate = 0.0;
	if(frame_time != 0.0)
		rate = 1.0 / frame_time;
	array->data[array->index % FPS_WINDOW_SIZE] = rate;
	array->index++;
	if(array->index == (2 * FPS_WINDOW_SIZE))
		array->index = FPS_WINDOW_SIZE;
}

static double FPSArrayGetAverage(FPSArray *array) {
	int available_fps = FPS_WINDOW_SIZE;
	if(array->index < available_fps)
		available_fps = array->index;
	if(available_fps == 0)
		return 0.0;
	double fps_sum = 0;
	for(int i = 0; i < available_fps; i++)
		fps_sum += array->data[i];
	return fps_sum / available_fps;
}

static void change_display_data_fixed_framerate(DisplayData* display_data, double change) {
	display_data->target_fixed_output_framerate += change;
	sanitize_display_data(display_data);
}

void WindowScreen::init_menus() {
	for(int i = 0; i < NUM_FINGERS_SUPPORTED; i++)
		this->is_touch_currently_active[i] = false;

	this->last_menu_change_time = std::chrono::high_resolution_clock::now();
	this->last_data_format_change_time = std::chrono::high_resolution_clock::now();

	this->connection_menu = new ConnectionMenu(this->text_rectangle_pool);
	this->main_menu = new MainMenu(this->text_rectangle_pool);
	this->video_menu = new VideoMenu(this->text_rectangle_pool);
	this->crop_menu = new CropMenu(this->text_rectangle_pool);
	this->par_menu = new PARMenu(this->text_rectangle_pool);
	this->offset_menu = new OffsetMenu(this->text_rectangle_pool);
	this->rotation_menu = new RotationMenu(this->text_rectangle_pool);
	this->audio_menu = new AudioMenu(this->text_rectangle_pool);
	this->bfi_menu = new BFIMenu(this->text_rectangle_pool);
	this->relpos_menu = new RelativePositionMenu(this->text_rectangle_pool);
	this->resolution_menu = new ResolutionMenu(this->text_rectangle_pool);
	this->fileconfig_menu = new FileConfigMenu(this->text_rectangle_pool);
	this->extra_menu = new ExtraSettingsMenu(this->text_rectangle_pool);
	this->input_redirection_menu = new InputRedirectionMenu(this->text_rectangle_pool);
	this->input_redirection_ip_menu = new InputRedirectionIPMenu(this->text_rectangle_pool);
	this->remap_menu = new RemapMenu(&this->text_font);
	this->status_menu = new StatusMenu(this->text_rectangle_pool);
	this->license_menu = new LicenseMenu(this->text_rectangle_pool);
	this->shortcut_menu = new ShortcutMenu(this->text_rectangle_pool);
	this->action_selection_menu = new ActionSelectionMenu(this->text_rectangle_pool);
	this->scaling_ratio_menu = new ScalingRatioMenu(this->text_rectangle_pool);
	this->is_nitro_menu = new ISNitroMenu(this->text_rectangle_pool);
	this->partner_ctr_menu = new PartnerCTRMenu(this->text_rectangle_pool);
	this->video_effects_menu = new VideoEffectsMenu(this->text_rectangle_pool);
	this->input_menu = new InputMenu(this->text_rectangle_pool);
	this->audio_device_menu = new AudioDeviceMenu(this->text_rectangle_pool);
	this->separator_menu = new SeparatorMenu(this->text_rectangle_pool);
	this->color_correction_menu = new ColorCorrectionMenu(this->text_rectangle_pool);
	this->main_3d_menu = new Main3DMenu(this->text_rectangle_pool);
	this->second_screen_3d_relpos_menu = new SecondScreen3DRelativePositionMenu(this->text_rectangle_pool);
	this->usb_conflict_resolution_menu = new USBConflictResolutionMenu(this->text_rectangle_pool);
	this->optimize_3ds_menu = new Optimize3DSMenu(this->text_rectangle_pool);
	this->optimize_serial_key_add_menu = new OptimizeSerialKeyAddMenu(this->text_rectangle_pool);
	this->optimize_old_fw_config_menu = new OptimizeOldFWConfigMenu(this->text_rectangle_pool);
	this->optimize_3ds_downgradev2_menu = new Optimize3DSDowngradeV2Menu(this->text_rectangle_pool);
	this->output_framerate_menu = new OutputFramerateMenu(this->text_rectangle_pool);
}

void WindowScreen::destroy_menus() {
	delete this->connection_menu;
	delete this->main_menu;
	delete this->video_menu;
	delete this->crop_menu;
	delete this->par_menu;
	delete this->offset_menu;
	delete this->rotation_menu;
	delete this->audio_menu;
	delete this->bfi_menu;
	delete this->relpos_menu;
	delete this->resolution_menu;
	delete this->fileconfig_menu;
	delete this->extra_menu;
	delete this->input_redirection_menu;
	delete this->input_redirection_ip_menu;
	delete this->remap_menu;
	delete this->status_menu;
	delete this->license_menu;
	delete this->shortcut_menu;
	delete this->action_selection_menu;
	delete this->scaling_ratio_menu;
	delete this->is_nitro_menu;
	delete this->partner_ctr_menu;
	delete this->video_effects_menu;
	delete this->input_menu;
	delete this->audio_device_menu;
	delete this->separator_menu;
	delete this->color_correction_menu;
	delete this->main_3d_menu;
	delete this->second_screen_3d_relpos_menu;
	delete this->usb_conflict_resolution_menu;
	delete this->optimize_3ds_menu;
	delete this->optimize_serial_key_add_menu;
	delete this->optimize_old_fw_config_menu;
	delete this->optimize_3ds_downgradev2_menu;
	delete this->output_framerate_menu;
}

void WindowScreen::set_close(int ret_val) {
	this->m_prepare_quit = true;
	this->ret_val = ret_val;
}

void WindowScreen::split_change() {
	if(this->curr_menu != CONNECT_MENU_TYPE)
		this->setup_no_menu();
	this->m_info.is_fullscreen = false;
	this->m_scheduled_split = true;
}

void WindowScreen::fullscreen_change() {
	if(this->curr_menu != CONNECT_MENU_TYPE)
		this->setup_no_menu();
	this->m_info.is_fullscreen = !this->m_info.is_fullscreen;
	this->create_window(true);
	if(this->m_info.is_fullscreen && this->m_info.failed_fullscreen)
		this->print_notification("Fullscreen impossible", TEXT_KIND_ERROR);
}

void WindowScreen::async_change() {
	this->m_info.async = !this->m_info.async;
	this->print_notification_on_off("Async", this->m_info.async);
}

void WindowScreen::vsync_change() {
	this->m_info.v_sync_enabled = !this->m_info.v_sync_enabled;
	this->print_notification_on_off("VSync", this->m_info.v_sync_enabled);
}

void WindowScreen::blur_change() {
	this->m_info.is_blurred = !this->m_info.is_blurred;
	this->future_operations.call_blur = true;
	this->print_notification_on_off("Blur", this->m_info.is_blurred);
}

void WindowScreen::fast_poll_change() {
	this->shared_data->input_data.fast_poll = !this->shared_data->input_data.fast_poll;
	this->print_notification_on_off("Slow Input checks", this->shared_data->input_data.fast_poll);
}

void WindowScreen::is_nitro_capture_type_change(bool positive) {
	int new_value = (int)(this->capture_status->device_specific_status.is_status.capture_type);
	if(positive)
		new_value += 1;
	else
		new_value += CAPTURE_SCREENS_ENUM_END - 1;
	this->capture_status->device_specific_status.is_status.capture_type = static_cast<CaptureScreensType>(new_value % CAPTURE_SCREENS_ENUM_END);
}

void WindowScreen::is_nitro_capture_speed_change(bool positive) {
	int new_value = (int)(this->capture_status->device_specific_status.is_status.capture_speed);
	if(positive)
		new_value += 1;
	else
		new_value += CAPTURE_SPEEDS_ENUM_END - 1;
	this->capture_status->device_specific_status.is_status.capture_speed = static_cast<CaptureSpeedsType>(new_value % CAPTURE_SPEEDS_ENUM_END);
}

void WindowScreen::is_nitro_capture_reset_hw() {
	this->capture_status->device_specific_status.is_status.reset_hardware = true;
}

void WindowScreen::generic_battery_change(bool positive, int &battery_percentage, const int *allowed_battery_levels, size_t num_levels) {
	if(battery_percentage < allowed_battery_levels[0])
		battery_percentage = allowed_battery_levels[0];
	if(battery_percentage > 100)
		battery_percentage = 100;
	size_t closest_level = 0;
	int curr_diff = 100;
	for(size_t i = 0; i < num_levels; i++) {
		int level_diff = abs(allowed_battery_levels[i] - battery_percentage);
		if(level_diff < curr_diff) {
			closest_level = i;
			curr_diff = level_diff;
		}
	}
	if((!positive) && (closest_level > 0))
		closest_level -= 1;
	if((positive) && (closest_level < (num_levels - 1)))
		closest_level += 1;
	if(allowed_battery_levels[closest_level] != battery_percentage)
		this->print_notification("Changing battery level...\nPlease wait...");
	battery_percentage = allowed_battery_levels[closest_level];
}

void WindowScreen::is_nitro_battery_change(bool positive) {
	this->generic_battery_change(positive, this->capture_status->device_specific_status.is_status.battery_percentage, is_battery_levels, sizeof(is_battery_levels) / sizeof(is_battery_levels[0]));
}

void WindowScreen::is_nitro_ac_adapter_change() {
	this->capture_status->device_specific_status.is_status.ac_adapter_connected = !this->capture_status->device_specific_status.is_status.ac_adapter_connected;
}

void WindowScreen::partner_ctr_reset_hw() {
	this->capture_status->device_specific_status.partner_ctr_status.reset_hardware = true;
}

void WindowScreen::partner_ctr_battery_change(bool positive) {
	this->generic_battery_change(positive, this->capture_status->device_specific_status.partner_ctr_status.battery_percentage, partner_ctr_battery_levels, sizeof(partner_ctr_battery_levels) / sizeof(partner_ctr_battery_levels[0]));
}

void WindowScreen::partner_ctr_ac_adapter_connected_change() {
	this->capture_status->device_specific_status.partner_ctr_status.ac_adapter_connected = !this->capture_status->device_specific_status.partner_ctr_status.ac_adapter_connected;
}

void WindowScreen::partner_ctr_ac_adapter_charging_change() {
	this->capture_status->device_specific_status.partner_ctr_status.ac_adapter_charging = !this->capture_status->device_specific_status.partner_ctr_status.ac_adapter_charging;
}

void WindowScreen::padding_change() {
	if(this->m_info.is_fullscreen)
		return;
	this->m_info.rounded_corners_fix = !this->m_info.rounded_corners_fix;
	this->future_operations.call_screen_settings_update = true;
	this->print_notification_on_off("Extra Padding", this->m_info.rounded_corners_fix);
}

void WindowScreen::game_crop_enable_change() {
	this->m_info.allow_games_crops = !this->m_info.allow_games_crops;
	this->print_notification_on_off("Game Specific Crops", this->m_info.allow_games_crops);
	this->crop_value_change(*this->get_crop_index_ptr(&this->m_info), false, false);
}

void WindowScreen::crop_value_change(int new_crop_value, bool do_print_notification, bool do_cycle) {
	std::vector<const CropData*> *crops = this->get_crop_data_vector(&this->m_info);
	int *crop_value = this->get_crop_index_ptr(&this->m_info);
	int num_crops = (int)crops->size();
	int new_value = new_crop_value % num_crops;
	if((!do_cycle) && ((new_crop_value < 0) || (new_crop_value >= num_crops)))
		new_value = 0;
	if(new_value < 0)
		new_value = 0;
	if((*crop_value) != new_value) {
		*crop_value = new_value;
		if(do_print_notification)
			this->print_notification("Crop: " + (*crops)[*crop_value]->name);
		this->prepare_size_ratios(false, false);
		this->future_operations.call_crop = true;
	}
}

void WindowScreen::par_value_change(int new_par_value, bool is_top) {
	if(((!is_top) && (this->m_stype == ScreenType::TOP)) || ((is_top) && (this->m_stype == ScreenType::BOTTOM)))
		return;
	int par_index = new_par_value % this->possible_pars.size();
	if(par_index < 0)
		par_index = 0;
	std::string setting_name = "PAR: ";
	bool updated = false;
	if(is_top) {
		if(this->m_info.top_par != par_index)
			updated = true;
		this->m_info.top_par = par_index;
		if(this->m_stype == ScreenType::JOINT)
			setting_name = "Top " + setting_name;
	}
	else {
		if(this->m_info.bot_par != par_index)
			updated = true;
		this->m_info.bot_par = par_index;
		if(this->m_stype == ScreenType::JOINT)
			setting_name = "Bottom " + setting_name;
	}
	if(updated) {
		this->prepare_size_ratios(false, false);
		this->future_operations.call_screen_settings_update = true;
		this->print_notification(setting_name + this->possible_pars[par_index]->name);
	}
}

void WindowScreen::color_correction_value_change(int new_color_correction_value) {
	int color_correction_index = new_color_correction_value % this->possible_color_profiles.size();
	if(color_correction_index < 0)
		color_correction_index = 0;
	std::string setting_name = "Color Correction: ";
	bool updated = false;
	if(this->m_info.top_color_correction != color_correction_index)
		updated = true;
	this->m_info.top_color_correction = color_correction_index;
	if(this->m_info.bot_color_correction != color_correction_index)
		updated = true;
	this->m_info.bot_color_correction = color_correction_index;
	if(updated)
		this->print_notification(setting_name + this->possible_color_profiles[color_correction_index]->name);
}

void WindowScreen::request_3d_change() {
	bool updated = update_3d_enabled(this->capture_status);
	if(updated) {
		this->prepare_size_ratios(false, false);
		this->future_operations.call_crop = true;
	}
}

void WindowScreen::interleaved_3d_change() {
	this->display_data->interleaved_3d = !this->display_data->interleaved_3d;
	bool updated = get_3d_enabled(this->capture_status);
	if(updated) {
		this->prepare_size_ratios(false, false);
		this->future_operations.call_crop = true;
	}
}

void WindowScreen::squish_3d_change(bool is_top) {
	if(is_top)
		this->m_info.squish_3d_top = !this->m_info.squish_3d_top;
	else
		this->m_info.squish_3d_bot = !this->m_info.squish_3d_bot;
	bool updated = get_3d_enabled(this->capture_status);
	if(updated) {
		this->prepare_size_ratios(false, false);
		this->future_operations.call_screen_settings_update = true;
	}
}

void WindowScreen::offset_change(float &value, float change) {
	if(change >= 1.0)
		return;
	if(change <= -1.0)
		return;
	float absolute_change = std::abs(change);
	if(absolute_change == 0.0)
		return;
	float close_slice = ((int)(value / absolute_change)) * absolute_change;
	if((value - close_slice) > (absolute_change / 2.0))
		close_slice += absolute_change;
	close_slice += change;
	if(close_slice > (1.0 + (absolute_change / 2.0)))
		close_slice = 0.0;
	else if(close_slice > 1.0)
		close_slice = 1.0;
	else if(close_slice < (0.0 - (absolute_change / 2.0)))
		close_slice = 1.0;
	else if (close_slice < 0.0)
		close_slice = 0.0;
	value = close_slice;
	this->future_operations.call_screen_settings_update = true;
}

void WindowScreen::audio_device_change(audio_output_device_data new_device_data) {
	this->audio_data->set_audio_output_device_data(new_device_data);
	this->print_notification("Audio device changed");
}

void WindowScreen::menu_scaling_change(bool positive) {
	double old_scaling = this->m_info.menu_scaling_factor;
	if(positive)
		this->m_info.menu_scaling_factor += 0.1;
	else
		this->m_info.menu_scaling_factor -= 0.1;
	if(this->m_info.menu_scaling_factor < 0.35)
		this->m_info.menu_scaling_factor = 0.3;
	if(this->m_info.menu_scaling_factor > 9.95)
		this->m_info.menu_scaling_factor = 10.0;
	if(old_scaling != this->m_info.menu_scaling_factor) {
		this->print_notification_float("Menu Scaling", (float)this->m_info.menu_scaling_factor, 1);
	}
}

void WindowScreen::window_scaling_change(bool positive) {
	if(this->m_info.is_fullscreen)
		return;
	double old_scaling = this->m_info.scaling;
	double closest_foor_scaling = std::floor(old_scaling / WINDOW_SCALING_CHANGE) * WINDOW_SCALING_CHANGE;
	double closest_ceil_scaling = std::ceil(old_scaling / WINDOW_SCALING_CHANGE) * WINDOW_SCALING_CHANGE;
	double greater_scaling = old_scaling + WINDOW_SCALING_CHANGE;
	double lower_scaling = old_scaling - WINDOW_SCALING_CHANGE;
	if(closest_foor_scaling != closest_ceil_scaling) {
		greater_scaling = closest_ceil_scaling;
		lower_scaling = closest_foor_scaling;
	}
	if(positive)
		this->m_info.scaling = greater_scaling;
	else
		this->m_info.scaling = lower_scaling;
	if (this->m_info.scaling < (MIN_WINDOW_SCALING_VALUE + (WINDOW_SCALING_CHANGE / 2)))
		this->m_info.scaling = MIN_WINDOW_SCALING_VALUE;
	if (this->m_info.scaling > (MAX_WINDOW_SCALING_VALUE - (WINDOW_SCALING_CHANGE / 2)))
		this->m_info.scaling = MAX_WINDOW_SCALING_VALUE;
	if(old_scaling != this->m_info.scaling) {
		this->print_notification_float("Scaling", (float)this->m_info.scaling, 1);
		this->future_operations.call_screen_settings_update = true;
	}
}

void WindowScreen::rotation_change(int &value, bool right) {
	int add_value = 90;
	if(!right)
		add_value = 270;
	value = (value + add_value) % 360;
	this->prepare_size_ratios(false, false);
	this->future_operations.call_rotate = true;
}

void WindowScreen::force_same_scaling_change() {
	this->m_info.force_same_scaling = !this->m_info.force_same_scaling;
	this->prepare_size_ratios(true, true);
	this->future_operations.call_screen_settings_update = true;
}

void WindowScreen::change_ratio_cycle() {
	this->display_data->do_ratio_cycling = !this->display_data->do_ratio_cycling;
	this->print_notification_on_off("Ratio Cycling", this->display_data->do_ratio_cycling);
}

void WindowScreen::ratio_change(bool top_priority, bool cycle) {
	this->prepare_size_ratios(top_priority, !top_priority, cycle || this->display_data->do_ratio_cycling);
	this->future_operations.call_screen_settings_update = true;
}

void WindowScreen::bfi_change() {
	this->m_info.bfi = !this->m_info.bfi;
	this->print_notification_on_off("BFI", this->m_info.bfi);
}

void WindowScreen::input_toggle_change(bool &target) {
	target = !target;
	if(!is_input_data_valid(&this->shared_data->input_data, are_extra_buttons_usable()))
		target = !target;
	if(!is_input_data_valid(&this->shared_data->input_data, are_extra_buttons_usable()))
		this->shared_data->input_data.enable_keyboard_input = true;
}

void WindowScreen::bottom_pos_change(int new_bottom_pos) {
	BottomRelativePosition cast_new_bottom_pos = static_cast<BottomRelativePosition>(new_bottom_pos % BottomRelativePosition::BOT_REL_POS_END);
	bool updated = cast_new_bottom_pos != this->m_info.bottom_pos;
	this->m_info.bottom_pos = cast_new_bottom_pos;
	if(updated) {
		this->prepare_size_ratios(false, false);
		this->future_operations.call_screen_settings_update = true;
	}
}

void WindowScreen::second_screen_3d_pos_change(int new_second_screen_3d_pos) {
	SecondScreen3DRelativePosition cast_new_pos = static_cast<SecondScreen3DRelativePosition>(new_second_screen_3d_pos % SecondScreen3DRelativePosition::SECOND_SCREEN_3D_REL_POS_END);
	SecondScreen3DRelativePosition prev_pos = get_second_screen_pos(&this->m_info, this->m_stype);
	this->m_info.second_screen_pos = cast_new_pos;
	SecondScreen3DRelativePosition curr_pos = get_second_screen_pos(&this->m_info, this->m_stype);
	bool updated = get_3d_enabled(this->capture_status) && (prev_pos != curr_pos);

	if(updated) {
		this->prepare_size_ratios(false, false);
		this->future_operations.call_screen_settings_update = true;
	}
}

void WindowScreen::second_screen_3d_match_bottom_pos_change() {
	SecondScreen3DRelativePosition prev_pos = get_second_screen_pos(&this->m_info, this->m_stype);
	this->m_info.match_bottom_pos_and_second_screen_pos = !this->m_info.match_bottom_pos_and_second_screen_pos;
	SecondScreen3DRelativePosition curr_pos = get_second_screen_pos(&this->m_info, this->m_stype);
	bool updated = get_3d_enabled(this->capture_status) && (prev_pos != curr_pos);
	if(updated) {
		this->prepare_size_ratios(false, false);
		this->future_operations.call_screen_settings_update = true;
	}
}

void WindowScreen::non_int_scaling_change(bool target_top) {
	if(this->m_stype == ScreenType::TOP)
		target_top = true;
	else if(this->m_stype == ScreenType::BOTTOM)
		target_top = false;
	if(target_top)
		this->m_info.use_non_integer_scaling_top = !this->m_info.use_non_integer_scaling_top;
	else
		this->m_info.use_non_integer_scaling_bottom = !this->m_info.use_non_integer_scaling_bottom;
	this->prepare_size_ratios(true, true);
	this->future_operations.call_screen_settings_update = true;
}

void WindowScreen::non_int_mode_change(bool positive) {
	int change = 1;
	if(!positive)
		change = END_NONINT_SCALE_MODES - 1;
	this->m_info.non_integer_mode = static_cast<NonIntegerScalingModes>((this->m_info.non_integer_mode + change) % END_NONINT_SCALE_MODES);
	this->prepare_size_ratios(true, true);
	this->future_operations.call_screen_settings_update = true;
}

void WindowScreen::titlebar_change() {
	this->m_info.have_titlebar = !this->m_info.have_titlebar;
	this->create_window(true, false);
	this->future_operations.call_titlebar = true;
}

void WindowScreen::input_colorspace_mode_change(bool positive) {
	int change = 1;
	if(!positive)
		change = INPUT_COLORSPACE_END - 1;
	this->m_info.in_colorspace_top = static_cast<InputColorspaceMode>((this->m_info.in_colorspace_top + change) % INPUT_COLORSPACE_END);
	this->m_info.in_colorspace_bot = this->m_info.in_colorspace_top;
}

void WindowScreen::frame_blending_mode_change(bool positive) {
	int change = 1;
	if(!positive)
		change = FRAME_BLENDING_END - 1;
	this->m_info.frame_blending_top = static_cast<FrameBlendingMode>((this->m_info.frame_blending_top + change) % FRAME_BLENDING_END);
	this->m_info.frame_blending_bot = this->m_info.frame_blending_top;
}

void WindowScreen::separator_size_change(int change) {
	if(this->m_stype != ScreenType::JOINT)
		return;
	int new_size = this->m_info.separator_pixel_size + change;
	if(new_size < 0)
		new_size = 0;
	if(new_size > MAX_SEP_SIZE)
		new_size = MAX_SEP_SIZE;
	if(new_size != this->m_info.separator_pixel_size) {
		this->m_info.separator_pixel_size = new_size;
		this->prepare_size_ratios(true, true);
		this->future_operations.call_screen_settings_update = true;
	}
}

void WindowScreen::separator_multiplier_change(bool positive, float& multiplier_to_check, float lower_limit, float upper_limit) {
	if(this->m_stype != ScreenType::JOINT)
		return;
	float change = WINDOW_SCALING_CHANGE;
	if(!positive)
		change = -WINDOW_SCALING_CHANGE;
	float new_value = multiplier_to_check + change;
	if(new_value < lower_limit)
		new_value = lower_limit;
	if(new_value > upper_limit)
		new_value = upper_limit;
	if(new_value != multiplier_to_check) {
		multiplier_to_check = new_value;
		this->prepare_size_ratios(true, true);
		this->future_operations.call_screen_settings_update = true;
	}
}

void WindowScreen::separator_windowed_multiplier_change(bool positive) {
	if(this->m_info.is_fullscreen)
		return;
	this->separator_multiplier_change(positive, this->m_info.separator_windowed_multiplier, SEP_WINDOW_SCALING_MIN_MULTIPLIER, MAX_WINDOW_SCALING_VALUE);
}

void WindowScreen::separator_fullscreen_multiplier_change(bool positive) {
	if(!this->m_info.is_fullscreen)
		return;
	this->separator_multiplier_change(positive, this->m_info.separator_fullscreen_multiplier, SEP_FULLSCREEN_SCALING_MIN_MULTIPLIER, MAX_WINDOW_SCALING_VALUE);
}

void WindowScreen::devices_allowed_change(PossibleCaptureDevices device) {
	if((device < 0) || (device >= CC_POSSIBLE_DEVICES_END))
		return;
	this->capture_status->devices_allowed_scan[device] = !this->capture_status->devices_allowed_scan[device];
}

void WindowScreen::input_video_data_format_request_change(bool positive, bool &target_format) {
	std::chrono::time_point<std::chrono::high_resolution_clock> curr_time = std::chrono::high_resolution_clock::now();
	const std::chrono::duration<double> diff = curr_time - this->last_data_format_change_time;
	if(diff.count() < this->input_data_format_change_timeout)
		return;
	target_format = !target_format;
	this->print_notification("Changing data format...\nPlease wait...");
	this->last_data_format_change_time = curr_time;
}

void WindowScreen::optimize_old_fw_menu_change_param(bool positive) {
	CaptureOptimizeOldFirmwareConfig* to_edit_fw_config = &this->capture_status->device_specific_status.optimize_status.old_fw_config_full_bw_format;
	if(this->capture_status->device_specific_status.optimize_status.request_low_bw_format_old_2ds)
		to_edit_fw_config = &this->capture_status->device_specific_status.optimize_status.old_fw_config_low_bw_format;
	
	CaptureOptimizeOldFirmwareConfig base_fw_config = *to_edit_fw_config;

	uint8_t* to_edit = this->optimize_old_fw_config_menu->get_data_to_edit(&base_fw_config);
	if(positive)
		*to_edit += 1;
	else
		*to_edit -= 1;
	sanitize_capture_optimize_old_fw_config(&base_fw_config);

	*to_edit_fw_config = base_fw_config;
}

bool WindowScreen::add_new_cc_key(std::string key, CaptureConnectionType conn_type, bool discriminator) {
	bool ret = false;
	KeySaveError save_error = save_cc_key(key, conn_type, discriminator);
	switch(save_error) {
		case KEY_SAVE_METHOD_NOT_FOUND:
			this->print_notification("Key saving method missing", TEXT_KIND_ERROR);
			break;
		case KEY_INVALID:
			this->print_notification("Key invalid", TEXT_KIND_ERROR);
			break;
		case KEY_ALREADY_PRESENT:
			this->print_notification("Key already present", TEXT_KIND_WARNING);
			break;
		case KEY_SAVED:
			this->print_notification("Key saved successfully");
			ret = true;
			break;
		default:
			break;
	}
	return ret;
}

bool WindowScreen::can_execute_cmd(const WindowCommand* window_cmd, bool is_extra, bool is_always) {
	if((!window_cmd->usable_always) && is_always)
		return false;
	if((!window_cmd->available_mono_extra) && is_extra && this->display_data->mono_app_mode)
		return false;
	return true;
}

bool WindowScreen::execute_cmd(PossibleWindowCommands id) {
	bool consumed = true;
	switch(id) {
		case WINDOW_COMMAND_CONNECT:
			this->m_prepare_open = true;
			break;
		case WINDOW_COMMAND_SPLIT:
			this->split_change();
			break;
		case WINDOW_COMMAND_FULLSCREEN:
			this->fullscreen_change();
			break;
		case WINDOW_COMMAND_CROP:
			this->crop_value_change(*this->get_crop_index_ptr(&this->m_info) + 1);
			break;
		case WINDOW_COMMAND_ASYNC:
			this->async_change();
			break;
		case WINDOW_COMMAND_VSYNC:
			this->vsync_change();
			break;
		case WINDOW_COMMAND_MENU_SCALING_INC:
			this->menu_scaling_change(true);
			break;
		case WINDOW_COMMAND_MENU_SCALING_DEC:
			this->menu_scaling_change(false);
			break;
		case WINDOW_COMMAND_WINDOW_SCALING_INC:
			this->window_scaling_change(true);
			break;
		case WINDOW_COMMAND_WINDOW_SCALING_DEC:
			this->window_scaling_change(false);
			break;
		case WINDOW_COMMAND_RATIO_CYCLE:
			this->ratio_change(true, true);
			break;
		case WINDOW_COMMAND_RATIO_TOP:
			this->ratio_change(true);
			break;
		case WINDOW_COMMAND_RATIO_BOT:
			this->ratio_change(false);
			break;
		case WINDOW_COMMAND_BLUR:
			this->blur_change();
			break;
		case WINDOW_COMMAND_TRANSPOSE:
			this->bottom_pos_change(this->m_info.bottom_pos + 1);
			break;
		case WINDOW_COMMAND_SCREEN_OFFSET:
			this->offset_change(this->m_info.subscreen_offset, 0.5);
			break;
		case WINDOW_COMMAND_SUB_SCREEN_DISTANCE:
			this->offset_change(this->m_info.subscreen_attached_offset, 0.5);
			break;
		case WINDOW_COMMAND_CANVAS_X:
			this->offset_change(this->m_info.total_offset_x, 0.5);
			break;
		case WINDOW_COMMAND_CANVAS_Y:
			this->offset_change(this->m_info.total_offset_y, 0.5);
			break;
		case WINDOW_COMMAND_ROT_INC:
			this->rotation_change(this->m_info.top_rotation, true);
			this->rotation_change(this->m_info.bot_rotation, true);
			break;
		case WINDOW_COMMAND_ROT_DEC:
			this->rotation_change(this->m_info.top_rotation, false);
			this->rotation_change(this->m_info.bot_rotation, false);
			break;
		case WINDOW_COMMAND_ROT_TOP_INC:
			this->rotation_change(this->m_info.top_rotation, true);
			break;
		case WINDOW_COMMAND_ROT_TOP_DEC:
			this->rotation_change(this->m_info.top_rotation, false);
			break;
		case WINDOW_COMMAND_ROT_BOT_INC:
			this->rotation_change(this->m_info.bot_rotation, true);
			break;
		case WINDOW_COMMAND_ROT_BOT_DEC:
			this->rotation_change(this->m_info.bot_rotation, false);
			break;
		case WINDOW_COMMAND_PADDING:
			this->padding_change();
			break;
		case WINDOW_COMMAND_TOP_PAR:
			this->par_value_change(this->m_info.top_par + 1, true);
			break;
		case WINDOW_COMMAND_BOT_PAR:
			this->par_value_change(this->m_info.bot_par + 1, false);
			break;
		case WINDOW_COMMAND_AUDIO_MUTE:
			audio_data->change_audio_mute();
			break;
		case WINDOW_COMMAND_VOLUME_DEC:
			audio_data->change_audio_volume(false);
			break;
		case WINDOW_COMMAND_VOLUME_INC:
			audio_data->change_audio_volume(true);
			break;
		case WINDOW_COMMAND_AUDIO_RESTART:
			audio_data->request_audio_restart();
			break;
		case WINDOW_COMMAND_LOAD_PROFILE_STARTUP:
			this->m_prepare_load = STARTUP_FILE_INDEX;
			break;
		case WINDOW_COMMAND_LOAD_PROFILE_1:
		case WINDOW_COMMAND_LOAD_PROFILE_2:
		case WINDOW_COMMAND_LOAD_PROFILE_3:
		case WINDOW_COMMAND_LOAD_PROFILE_4:
			this->m_prepare_load = id - WINDOW_COMMAND_LOAD_PROFILE_1 + 1;
			break;
		case WINDOW_COMMAND_SAVE_PROFILE_STARTUP:
			this->m_prepare_save = STARTUP_FILE_INDEX;
			break;
		case WINDOW_COMMAND_SAVE_PROFILE_1:
		case WINDOW_COMMAND_SAVE_PROFILE_2:
		case WINDOW_COMMAND_SAVE_PROFILE_3:
		case WINDOW_COMMAND_SAVE_PROFILE_4:
			this->m_prepare_save = id - WINDOW_COMMAND_SAVE_PROFILE_1 + 1;
			break;
		default:
			consumed = false;
			break;
	}
	return consumed;
}

bool WindowScreen::common_poll(SFEvent &event_data) {
	bool consumed = true;
	switch(event_data.type) {
		case EVENT_CLOSED:
			this->set_close(0);
			break;

		case EVENT_TEXT_ENTERED:
			if(this->has_menu_textbox()) {
				consumed = false;
				break;
			}
			switch(event_data.unicode) {
				case 's':
					this->execute_cmd(WINDOW_COMMAND_SPLIT);
					break;

				case 'f':
					this->execute_cmd(WINDOW_COMMAND_FULLSCREEN);
					break;

				case 'a':
					this->execute_cmd(WINDOW_COMMAND_ASYNC);
					break;

				case 'v':
					this->execute_cmd(WINDOW_COMMAND_VSYNC);
					break;

				case 'z':
					this->execute_cmd(WINDOW_COMMAND_MENU_SCALING_DEC);
					break;

				case 'x':
					this->execute_cmd(WINDOW_COMMAND_MENU_SCALING_INC);
					break;

				case '-':
					this->execute_cmd(WINDOW_COMMAND_WINDOW_SCALING_DEC);
					break;

				case '0':
					this->execute_cmd(WINDOW_COMMAND_WINDOW_SCALING_INC);
					break;

				default:
					consumed = false;
					break;
			}

			break;
			
		case EVENT_KEY_PRESSED:
			switch(event_data.code) {
				case sf::Keyboard::Key::Escape:
					this->set_close(0);
					break;
				case sf::Keyboard::Key::Enter:
					if(event_data.is_extra)
						check_held_reset(true, this->extra_enter_action);
					else
						check_held_reset(true, this->enter_action);
					consumed = false;
					break;
				case sf::Keyboard::Key::PageDown:
					if(event_data.is_extra)
						check_held_reset(true, this->extra_pgdown_action);
					else
						check_held_reset(true, this->pgdown_action);
					consumed = false;
					break;
				default:
					consumed = false;
					break;
			}

			break;
		case EVENT_KEY_RELEASED:
			switch(event_data.code) {
				case sf::Keyboard::Key::Enter:
					if(event_data.is_extra)
						check_held_reset(false, this->extra_enter_action);
					else
						check_held_reset(false, this->enter_action);
					consumed = false;
					break;
				case sf::Keyboard::Key::PageDown:
					if(event_data.is_extra)
						check_held_reset(false, this->extra_pgdown_action);
					else
						check_held_reset(false, this->pgdown_action);
					consumed = false;
					break;
				default:
					consumed = false;
					break;
			}

			break;
		case EVENT_MOUSE_MOVED:
			this->m_info.show_mouse = true;
			this->last_mouse_action_time = std::chrono::high_resolution_clock::now();
			consumed = false;
			break;
		case EVENT_MOUSE_BTN_PRESSED:
			this->m_info.show_mouse = true;
			this->last_mouse_action_time = std::chrono::high_resolution_clock::now();
			consumed = false;
			break;
		case EVENT_MOUSE_BTN_RELEASED:
			this->m_info.show_mouse = true;
			this->last_mouse_action_time = std::chrono::high_resolution_clock::now();
			consumed = false;
			break;
		case EVENT_JOYSTICK_BTN_PRESSED:
			consumed = false;
			break;
		case EVENT_JOYSTICK_MOVED:
			consumed = false;
			break;
		case EVENT_RESIZED:
			if((this->m_info.is_fullscreen) && (this->curr_desk_mode.size.x != event_data.width) && (this->curr_desk_mode.size.y != event_data.height)) {
				#if defined(ANDROID_COMPILATION)
				bool was_old_automatic = (this->m_info.fullscreen_mode_width <= 0) || (this->m_info.fullscreen_mode_height <= 0) || (this->m_info.fullscreen_mode_bpp <= 0);
				this->m_info.fullscreen_mode_width = event_data.width;
				this->m_info.fullscreen_mode_height = event_data.height;
				this->m_info.fullscreen_mode_bpp = this->curr_desk_mode.bitsPerPixel;
				/*
				// Test stuff for SFML PR
				this->m_info.fullscreen_mode_width = 0;
				this->m_info.fullscreen_mode_height = 0;
				this->m_info.fullscreen_mode_bpp = 0;
				*/
				this->create_window(true);
				if(was_old_automatic) {
					this->m_info.fullscreen_mode_width = 0;
					this->m_info.fullscreen_mode_height = 0;
					this->m_info.fullscreen_mode_bpp = 0;
				}
				#else
				consumed = false;
				#endif
			}
			else
				consumed = false;
			break;
		default:
			consumed = false;
			break;
	}
	return consumed;
}

bool WindowScreen::can_setup_menu() {
	auto curr_time = std::chrono::high_resolution_clock::now();
	const std::chrono::duration<double> diff = curr_time - this->last_menu_change_time;
	return diff.count() > this->menu_change_timeout;
}

void WindowScreen::switch_to_menu(CurrMenuType new_menu_type, GenericMenu* new_menu, bool reset_data, bool update_last_menu_change_time) {
	if((this->curr_menu != new_menu_type) && (this->curr_menu_ptr != NULL))
		this->curr_menu_ptr->on_menu_unloaded();
	this->curr_menu = new_menu_type;
	this->curr_menu_ptr = new_menu;
	if(this->curr_menu_ptr != NULL)
		this->curr_menu_ptr->reset_data(reset_data);
	if(update_last_menu_change_time)
		this->last_menu_change_time = std::chrono::high_resolution_clock::now();
}

void WindowScreen::setup_no_menu() {
	this->switch_to_menu(DEFAULT_MENU_TYPE, NULL);
}

void WindowScreen::setup_connection_menu(std::vector<CaptureDevice> *devices_list, bool reset_data) {
	// Skip the check here. It's special.
	this->switch_to_menu(CONNECT_MENU_TYPE, this->connection_menu, reset_data);
	this->connection_menu->insert_data(devices_list);
}

void WindowScreen::setup_reconnection_menu(bool reset_data) {
	// Skip the check here. It's special.
	this->switch_to_menu(RECONNECT_MENU_TYPE, NULL, reset_data);
}

void WindowScreen::setup_main_menu(bool reset_data, bool skip_setup_check) {
	if((!skip_setup_check) && (!this->can_setup_menu()))
		return;
	if(this->curr_menu != MAIN_MENU_TYPE) {
		this->switch_to_menu(MAIN_MENU_TYPE, this->main_menu, reset_data);
		this->main_menu->insert_data(this->m_stype, this->m_info.is_fullscreen, this->display_data->mono_app_mode, &this->capture_status->device, this->capture_status->connected);
	}
}

void WindowScreen::setup_input_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != INPUT_MENU_TYPE) {
		this->switch_to_menu(INPUT_MENU_TYPE, this->input_menu, reset_data);
		this->input_menu->insert_data(is_shortcut_valid(), are_extra_buttons_usable());
	}
}

void WindowScreen::setup_audio_devices_menu(bool reset_data){
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != AUDIO_DEVICE_MENU_TYPE) {
		this->possible_audio_devices.clear();
		this->possible_audio_devices = sf::PlaybackDevice::getAvailableDevices();
		this->switch_to_menu(AUDIO_DEVICE_MENU_TYPE, this->audio_device_menu, reset_data);
		this->audio_device_menu->insert_data(&this->possible_audio_devices);
	}
}

void WindowScreen::setup_video_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != VIDEO_MENU_TYPE) {
		this->switch_to_menu(VIDEO_MENU_TYPE, this->video_menu, reset_data);
		this->video_menu->insert_data(this->m_stype, this->m_info.is_fullscreen, (!this->m_info.is_fullscreen) || this->m_info.failed_fullscreen);
	}
}

void WindowScreen::setup_crop_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != CROP_MENU_TYPE) {
		this->switch_to_menu(CROP_MENU_TYPE, this->crop_menu, reset_data);
		this->crop_menu->insert_data(this->get_crop_data_vector(&this->m_info));
	}
}

void WindowScreen::setup_par_menu(bool is_top, bool reset_data) {
	if(!this->can_setup_menu())
		return;
	CurrMenuType wanted_type = TOP_PAR_MENU_TYPE;
	if(!is_top)
		wanted_type = BOTTOM_PAR_MENU_TYPE;
	if(this->curr_menu != wanted_type) {
		this->switch_to_menu(wanted_type, this->par_menu, reset_data);
		std::string title_piece = "";
		if((is_top) && (this->m_stype == ScreenType::JOINT))
			title_piece = "Top";
		else if((!is_top) && (this->m_stype == ScreenType::JOINT))
			title_piece = "Bot.";
		this->par_menu->setup_title(title_piece);
		this->par_menu->insert_data(&this->possible_pars);
	}
}

void WindowScreen::setup_offset_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != OFFSET_MENU_TYPE) {
		this->switch_to_menu(OFFSET_MENU_TYPE, this->offset_menu, reset_data);
		this->offset_menu->insert_data();
	}
}

void WindowScreen::setup_rotation_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != ROTATION_MENU_TYPE) {
		this->switch_to_menu(ROTATION_MENU_TYPE, this->rotation_menu, reset_data);
		this->rotation_menu->insert_data();
	}
}

void WindowScreen::setup_audio_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != AUDIO_MENU_TYPE) {
		this->switch_to_menu(AUDIO_MENU_TYPE, this->audio_menu, reset_data);
		this->audio_menu->insert_data();
	}
}

void WindowScreen::setup_bfi_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != BFI_MENU_TYPE) {
		this->switch_to_menu(BFI_MENU_TYPE, this->bfi_menu, reset_data);
		this->bfi_menu->insert_data();
	}
}

void WindowScreen::setup_fileconfig_menu(bool is_save, bool reset_data, bool skip_setup_check) {
	if((!skip_setup_check) && (!this->can_setup_menu()))
		return;
	CurrMenuType wanted_type = LOAD_MENU_TYPE;
	if(is_save)
		wanted_type = SAVE_MENU_TYPE;
	if(this->curr_menu != wanted_type) {
		this->possible_files.clear();
		FileData file_data;
		bool success = false;
		if(is_save) {
			file_data.index = CREATE_NEW_FILE_INDEX;
			file_data.name = "";
			this->possible_files.push_back(file_data);
		}
		file_data.index = STARTUP_FILE_INDEX;
		file_data.name = load_layout_name(file_data.index, success);
		this->possible_files.push_back(file_data);
		for(int i = 1; i <= 4; i++) {
			file_data.index = i;
			file_data.name = load_layout_name(file_data.index, success);
			this->possible_files.push_back(file_data);
		}
		int first_free;
		bool failed = false;
		for(first_free = 5; first_free <= 100; first_free++) {
			file_data.index = first_free;
			file_data.name = load_layout_name(file_data.index, success);
			if(!success) {
				failed = true;
				break;
			}
			this->possible_files.push_back(file_data);
		}
		if(is_save && (!failed)) {
			this->possible_files.erase(this->possible_files.begin());
		}
		this->switch_to_menu(wanted_type, this->fileconfig_menu, reset_data, !skip_setup_check);
		std::string title_piece = "Load";
		if(is_save)
			title_piece = "Save";
		this->fileconfig_menu->setup_title(title_piece);
		this->fileconfig_menu->insert_data(&this->possible_files);
	}
}

void WindowScreen::setup_resolution_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != RESOLUTION_MENU_TYPE) {
		this->possible_resolutions.clear();
		/*
		#if defined(ANDROID_COMPILATION)
		this->possible_resolutions.push_back(sf::VideoMode::getDesktopMode());
		#endif
		*/
		std::vector<sf::VideoMode> modes = sf::VideoMode::getFullscreenModes();
		if(modes.size() > 0) {
			this->possible_resolutions.push_back(sf::VideoMode({0, 0}, 0));
			this->possible_resolutions.push_back(modes[0]);
			for(size_t i = 1; i < modes.size(); ++i)
				if(modes[0].bitsPerPixel == modes[i].bitsPerPixel)
					this->possible_resolutions.push_back(modes[i]);
		}
		else {
			this->print_notification("No Fullscreen resolution found", TEXT_KIND_WARNING);
			for(size_t i = 0; i < (sizeof(default_fs_modes) / sizeof(default_fs_modes[0])); i++) {
				this->possible_resolutions.push_back(*default_fs_modes[i]);
			}
		}
		if(this->possible_resolutions.size() > 0) {
			this->switch_to_menu(RESOLUTION_MENU_TYPE, this->resolution_menu, reset_data);
			this->resolution_menu->insert_data(&this->possible_resolutions, sf::VideoMode::getDesktopMode());
		}
	}
}

void WindowScreen::setup_extra_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != EXTRA_MENU_TYPE) {
		this->switch_to_menu(EXTRA_MENU_TYPE, this->extra_menu, reset_data);
		this->extra_menu->insert_data(this->m_stype, this->m_info.is_fullscreen, this->display_data->mono_app_mode);
	}
}

// Steps through "System Default" followed by every output there is now
void WindowScreen::input_redirection_mic_device_change(int direction) {
	if(this->shared_data->ir_manager == NULL)
		return;
	ir::Config config = this->shared_data->ir_manager->get_config();
	std::vector<std::string> devices = ir::MicOutput::list_devices();
	devices.insert(devices.begin(), "");
	const int size = (int)devices.size();
	int index = 0;
	for(int i = 0; i < size; i++)
		if(devices[i] == config.mic_output_device)
			index = i;
	config.mic_output_device = devices[(index + direction + size) % size];
	this->input_redirection_apply(config);
}

// step: 2 * axis (accel X, Y, Z, gyro X, Y, Z) + 0 for previous, 1 for next. Order: +X -X +Y -Y +Z -Z
void WindowScreen::input_redirection_axis_change(int step) {
	if(this->shared_data->ir_manager == NULL)
		return;
	ir::Config config = this->shared_data->ir_manager->get_config();
	ir::AxisMap &map = (step / 2 < 3) ? config.accel_map : config.gyro_map;
	const int axis = (step / 2) % 3;
	int choice = (map.src[axis] * 2) + (map.sign[axis] < 0 ? 1 : 0);
	choice = (choice + ((step % 2) ? 1 : 5)) % 6;
	map.src[axis] = choice / 2;
	map.sign[axis] = (choice % 2) ? -1 : 1;
	this->input_redirection_apply(config);
}

void WindowScreen::setup_input_redirection_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != INPUT_REDIRECTION_MENU_TYPE) {
		this->switch_to_menu(INPUT_REDIRECTION_MENU_TYPE, this->input_redirection_menu, reset_data);
		this->input_redirection_menu->insert_data((this->m_stype != ScreenType::TOP) || this->mirror_menu);
	}
}

void WindowScreen::setup_input_redirection_ip_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != INPUT_REDIRECTION_IP_MENU_TYPE) {
		this->switch_to_menu(INPUT_REDIRECTION_IP_MENU_TYPE, this->input_redirection_ip_menu, reset_data);
		this->input_redirection_ip_menu->set_title(this->ir_ip_menu_for_mirror ? "3DS Slave IP Address" : "3DS IP Address");
		this->input_redirection_ip_menu->insert_data();
	}
}

// Only for windows showing the bottom screen, which it is drawn into
void WindowScreen::setup_remap_menu(bool touch_keys) {
	if((!this->can_setup_menu()) || ((this->m_stype == ScreenType::TOP) && (!this->mirror_menu)) || (this->shared_data->ir_manager == NULL))
		return;
	std::string path = this->shared_data->ir_manager->get_autosave_path();
	if(!path.empty())
		path = path.substr(0, path.find_last_of("/\\") + 1) + (touch_keys ? "input_redirection_touch.cfg" : "input_redirection_remaps.cfg");
	if(touch_keys)
		this->remap_menu->open_touch(this->shared_data->ir_manager->get_touch_keys(), path);
	else
		this->remap_menu->open(this->shared_data->ir_manager->get_config().remap, path);
	this->switch_to_menu(REMAP_MENU_TYPE, this->remap_menu);
}

// Applies a changed Input Redirection config and saves it to input_redirection.cfg right away
void WindowScreen::input_redirection_apply(const ir::Config &config) {
	if(this->shared_data->ir_manager == NULL)
		return;
	if(!this->shared_data->ir_manager->update_config_and_save(config))
		this->print_notification("Input Redirection: couldn't save the settings", TEXT_KIND_WARNING);
}

void WindowScreen::input_redirection_enabled_change() {
	if(this->shared_data->ir_manager == NULL)
		return;
	ir::Config config = this->shared_data->ir_manager->get_config();
	config.enabled = !config.enabled;
	this->input_redirection_apply(config);
}

// Bigger steps when it is already fast
static float next_virtual_mouse_speed(float speed, int direction) {
	float step = (speed < 0.99f) ? 0.1f : ((speed < 2.99f) ? 0.25f : 0.5f);
	if((direction < 0) && (speed < 1.01f))
		step = 0.1f; // Going down from 1.0 has to end at 0.9, not at 0.75
	float value = speed + (step * (float)direction);
	value = std::round(value * 100.0f) / 100.0f;
	return std::min(std::max(value, 0.1f), 10.0f);
}

void WindowScreen::input_redirection_mouse_speed_change(int direction) {
	if(this->shared_data->ir_manager == NULL)
		return;
	ir::Config config = this->shared_data->ir_manager->get_config();
	config.virtual_mouse_speed = next_virtual_mouse_speed(config.virtual_mouse_speed, direction);
	this->input_redirection_apply(config);
}

void WindowScreen::input_redirection_mouse_right_click_change() {
	if(this->shared_data->ir_manager == NULL)
		return;
	ir::Config config = this->shared_data->ir_manager->get_config();
	config.virtual_mouse_right_click = !config.virtual_mouse_right_click;
	this->input_redirection_apply(config);
}

void WindowScreen::input_redirection_serial_toggle(bool ir::Config::*setting) {
	if(this->shared_data->ir_manager == NULL)
		return;
	ir::Config config = this->shared_data->ir_manager->get_config();
	config.*setting = !(config.*setting);
	this->input_redirection_apply(config);
}

void WindowScreen::input_redirection_mic_gain_change(int delta) {
	if(this->shared_data->ir_manager == NULL)
		return;
	ir::Config config = this->shared_data->ir_manager->get_config();
	config.mic_gain_db = std::min(std::max(config.mic_gain_db + delta, 0), 36);
	this->input_redirection_apply(config);
}

void WindowScreen::input_redirection_ip_octet_change(int octet, int delta) {
	if(this->shared_data->ir_manager == NULL)
		return;
	ir::Config config = this->shared_data->ir_manager->get_config();
	if(this->ir_ip_menu_for_mirror)
		config.mirror_ip = ir::adjust_ipv4_octet(config.mirror_ip, octet, delta);
	else
		config.ip = ir::adjust_ipv4_octet(config.ip, octet, delta);
	this->input_redirection_apply(config);
}

void WindowScreen::input_redirection_mirror_auto_ip_change() {
	if(this->shared_data->ir_manager == NULL)
		return;
	ir::Config config = this->shared_data->ir_manager->get_config();
	config.mirror_auto_ip = !config.mirror_auto_ip;
	this->input_redirection_apply(config);
}

// Fine steps for short intervals, big ones for long intervals (the range is 1 to 5000 ms). The step is chosen from the
// lower end of the move, so going up and then down again passes through the same values.
static int next_mirror_interval(int interval, int direction) {
	const int base = (direction > 0) ? interval : (interval - 1);
	int step = 250;
	if(base < 20)
		step = 1;
	else if(base < 100)
		step = 5;
	else if(base < 500)
		step = 25;
	else if(base < 2000)
		step = 100;
	const int value = interval + (step * direction);
	return std::min(std::max(value, ir::MIN_MIRROR_INTERVAL_MS), ir::MAX_MIRROR_INTERVAL_MS);
}

void WindowScreen::input_redirection_mirror_interval_change(int direction) {
	if(this->shared_data->ir_manager == NULL)
		return;
	ir::Config config = this->shared_data->ir_manager->get_config();
	config.mirror_interval_ms = next_mirror_interval(config.mirror_interval_ms, direction);
	this->input_redirection_apply(config);
}

void WindowScreen::setup_action_selection_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != ACTION_SELECTION_MENU_TYPE) {
		this->switch_to_menu(ACTION_SELECTION_MENU_TYPE, this->action_selection_menu, reset_data);
		this->possible_actions.clear();
		create_window_commands_list(this->possible_actions, this->possible_buttons_extras[this->chosen_button] && this->display_data->mono_app_mode);
		this->action_selection_menu->insert_data(this->possible_actions);
	}
}

void WindowScreen::setup_shortcuts_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(!is_shortcut_valid())
		return;
	if(this->curr_menu != SHORTCUTS_MENU_TYPE) {
		this->switch_to_menu(SHORTCUTS_MENU_TYPE, this->shortcut_menu, reset_data);
		this->possible_buttons_names.clear();
		this->possible_buttons_ptrs.clear();
		this->possible_buttons_extras.clear();
		if(get_extra_button_name(sf::Keyboard::Key::Enter) != "") {
			this->possible_buttons_ptrs.push_back(&this->shared_data->input_data.extra_button_shortcuts.enter_shortcut);
			this->possible_buttons_names.push_back(get_extra_button_name(sf::Keyboard::Key::Enter) + " Button: " + this->shared_data->input_data.extra_button_shortcuts.enter_shortcut->name);
			this->possible_buttons_extras.push_back(true);
		}
		if(get_extra_button_name(sf::Keyboard::Key::PageUp) != "") {
			this->possible_buttons_ptrs.push_back(&this->shared_data->input_data.extra_button_shortcuts.page_up_shortcut);
			this->possible_buttons_names.push_back(get_extra_button_name(sf::Keyboard::Key::PageUp) + " Button: " + this->shared_data->input_data.extra_button_shortcuts.page_up_shortcut->name);
			this->possible_buttons_extras.push_back(true);
		}
		this->shortcut_menu->insert_data(this->possible_buttons_names);
	}
}

void WindowScreen::setup_status_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != STATUS_MENU_TYPE) {
		this->switch_to_menu(STATUS_MENU_TYPE, this->status_menu, reset_data);
		this->status_menu->insert_data();
	}
}

void WindowScreen::setup_licenses_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != LICENSES_MENU_TYPE) {
		this->switch_to_menu(LICENSES_MENU_TYPE, this->license_menu, reset_data);
		this->license_menu->insert_data();
	}
}

void WindowScreen::setup_relative_pos_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != RELATIVE_POS_MENU_TYPE) {
		this->switch_to_menu(RELATIVE_POS_MENU_TYPE, this->relpos_menu, reset_data);
		this->relpos_menu->insert_data();
	}
}

void WindowScreen::setup_scaling_ratio_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != SCALING_RATIO_MENU_TYPE) {
		this->switch_to_menu(SCALING_RATIO_MENU_TYPE, this->scaling_ratio_menu, reset_data);
		this->scaling_ratio_menu->insert_data();
	}
}

void WindowScreen::setup_is_nitro_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != ISN_MENU_TYPE) {
		this->switch_to_menu(ISN_MENU_TYPE, this->is_nitro_menu, reset_data);
		this->is_nitro_menu->insert_data(&this->capture_status->device);
	}
}

void WindowScreen::setup_partner_ctr_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != PARTNER_CTR_MENU_TYPE) {
		this->switch_to_menu(PARTNER_CTR_MENU_TYPE, this->partner_ctr_menu, reset_data);
		this->partner_ctr_menu->insert_data(&this->capture_status->device);
	}
}

void WindowScreen::setup_video_effects_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != VIDEO_EFFECTS_MENU_TYPE) {
		this->switch_to_menu(VIDEO_EFFECTS_MENU_TYPE, this->video_effects_menu, reset_data);
		this->video_effects_menu->insert_data();
	}
}

void WindowScreen::setup_separator_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != SEPARATOR_MENU_TYPE) {
		this->switch_to_menu(SEPARATOR_MENU_TYPE, this->separator_menu, reset_data);
		this->separator_menu->insert_data(this->m_info.is_fullscreen);
	}
}

void WindowScreen::setup_color_correction_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != COLOR_CORRECTION_MENU_TYPE) {
		this->switch_to_menu(COLOR_CORRECTION_MENU_TYPE, this->color_correction_menu, reset_data);
		this->color_correction_menu->insert_data(&this->possible_color_profiles);
	}
}

void WindowScreen::setup_main_3d_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != MAIN_3D_MENU_TYPE) {
		this->switch_to_menu(MAIN_3D_MENU_TYPE, this->main_3d_menu, reset_data);
		this->main_3d_menu->insert_data(this->m_stype);
	}
}

void WindowScreen::setup_second_screen_3d_relpos_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != SECOND_SCREEN_RELATIVE_POS_MENU_TYPE) {
		this->switch_to_menu(SECOND_SCREEN_RELATIVE_POS_MENU_TYPE, this->second_screen_3d_relpos_menu, reset_data);
		this->second_screen_3d_relpos_menu->insert_data(this->m_stype);
	}
}

void WindowScreen::setup_usb_conflict_resolution_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != USB_CONFLICT_RESOLUTION_MENU_TYPE) {
		this->switch_to_menu(USB_CONFLICT_RESOLUTION_MENU_TYPE, this->usb_conflict_resolution_menu, reset_data);
		this->usb_conflict_resolution_menu->insert_data();
	}
}

void WindowScreen::setup_optimize_3ds_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != OPTIMIZE_3DS_MENU_TYPE) {
		this->switch_to_menu(OPTIMIZE_3DS_MENU_TYPE, this->optimize_3ds_menu, reset_data);
		this->optimize_3ds_menu->insert_data(&this->capture_status->device);
	}
}

void WindowScreen::setup_optimize_serial_key_add_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != OPTIMIZE_SERIAL_KEY_ADD_MENU_TYPE) {
		this->switch_to_menu(OPTIMIZE_SERIAL_KEY_ADD_MENU_TYPE, this->optimize_serial_key_add_menu, reset_data);
		this->optimize_serial_key_add_menu->insert_data(&this->capture_status->device);
	}
}

void WindowScreen::setup_optimize_old_fw_config_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != OPTIMIZE_OLD_FW_CONFIG_MENU) {
		this->switch_to_menu(OPTIMIZE_OLD_FW_CONFIG_MENU, this->optimize_old_fw_config_menu, reset_data);
		this->optimize_old_fw_config_menu->insert_data();
	}
}

void WindowScreen::setup_optimize_n3ds_downgradev2_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != OPTIMIZE_3DS_DOWNGRADEV2_MENU_TYPE) {
		this->switch_to_menu(OPTIMIZE_3DS_DOWNGRADEV2_MENU_TYPE, this->optimize_3ds_downgradev2_menu, reset_data);
		this->optimize_3ds_downgradev2_menu->insert_data();
	}
}

void WindowScreen::setup_output_framerate_menu(bool reset_data) {
	if(!this->can_setup_menu())
		return;
	if(this->curr_menu != OUTPUT_FRAMERATE_MENU_TYPE) {
		this->switch_to_menu(OUTPUT_FRAMERATE_MENU_TYPE, this->output_framerate_menu, reset_data);
		this->output_framerate_menu->insert_data();
	}
}

void WindowScreen::update_save_menu() {
	if(this->curr_menu == SAVE_MENU_TYPE) {
		this->curr_menu = DEFAULT_MENU_TYPE;
		this->setup_fileconfig_menu(true, false, true);
	}
}

bool WindowScreen::has_menu_textbox() {
	if(this->loaded_menu_ptr == NULL)
		return false;
	return this->loaded_menu_ptr->is_inside_textbox;
}

bool WindowScreen::no_menu_poll(SFEvent &event_data) {
	bool consumed = true;
	switch(event_data.type) {
		case EVENT_TEXT_ENTERED:
			consumed = false;
			break;
		case EVENT_KEY_PRESSED:
			switch(event_data.code) {
				case sf::Keyboard::Key::Enter:
					if(event_data.is_extra) {
						consumed = this->can_execute_cmd(this->shared_data->input_data.extra_button_shortcuts.enter_shortcut, true, false);
						if(consumed)
							this->execute_cmd(this->shared_data->input_data.extra_button_shortcuts.enter_shortcut->cmd);
					}
					else
						this->setup_main_menu();
					break;
				case sf::Keyboard::Key::PageDown:
					if(event_data.is_extra)
						this->setup_main_menu();
					else
						consumed = false;
					break;
				case sf::Keyboard::Key::PageUp:
					if(event_data.is_extra){
						consumed = this->can_execute_cmd(this->shared_data->input_data.extra_button_shortcuts.page_up_shortcut, true, false);
						if(consumed)
							this->execute_cmd(this->shared_data->input_data.extra_button_shortcuts.page_up_shortcut->cmd);
					}
					else
						consumed = false;
					break;
				default:
					consumed = false;
					break;
			}
			break;
		case EVENT_MOUSE_MOVED:
			consumed = false;
			break;
		case EVENT_MOUSE_BTN_PRESSED:
			if(event_data.mouse_button == sf::Mouse::Button::Right)
				this->setup_main_menu();
			else
				consumed = false;
			break;
		case EVENT_MOUSE_BTN_RELEASED:
			consumed = false;
			break;
		case EVENT_JOYSTICK_BTN_PRESSED:
			switch(get_joystick_action(event_data.joystickId, event_data.joy_button)) {
				case JOY_ACTION_MENU:
					this->setup_main_menu();
					break;
				default:
					consumed = false;
					break;
			}
			break;
		case EVENT_JOYSTICK_MOVED:
			consumed = false;
			break;
		default:
			consumed = false;
			break;
	}
	return consumed;
}

bool WindowScreen::main_poll(SFEvent &event_data) {
	bool consumed = true;
	switch(event_data.type) {
		case EVENT_TEXT_ENTERED:
			if(this->has_menu_textbox()) {
				consumed = false;
				break;
			}
			switch(event_data.unicode) {
				case 'c':
					this->execute_cmd(WINDOW_COMMAND_CROP);
					break;

				case 'b':
					this->execute_cmd(WINDOW_COMMAND_BLUR);
					break;

				//case 'i':
				//	this->bfi_change();
				//	break;

				case 'o':
					this->execute_cmd(WINDOW_COMMAND_CONNECT);
					break;

				case 't':
					this->execute_cmd(WINDOW_COMMAND_TRANSPOSE);
					break;

				case '6':
					this->execute_cmd(WINDOW_COMMAND_SCREEN_OFFSET);
					break;

				case '7':
					this->execute_cmd(WINDOW_COMMAND_SUB_SCREEN_DISTANCE);
					break;

				case '4':
					this->execute_cmd(WINDOW_COMMAND_CANVAS_X);
					break;

				case '5':
					this->execute_cmd(WINDOW_COMMAND_CANVAS_Y);
					break;

				case 'y':
					this->execute_cmd(WINDOW_COMMAND_RATIO_TOP);
					break;

				case 'u':
					this->execute_cmd(WINDOW_COMMAND_RATIO_BOT);
					break;

				case '8':
					this->execute_cmd(WINDOW_COMMAND_ROT_DEC);
					break;

				case '9':
					this->execute_cmd(WINDOW_COMMAND_ROT_INC);
					break;

				case 'h':
					this->execute_cmd(WINDOW_COMMAND_ROT_TOP_DEC);
					break;

				case 'j':
					this->execute_cmd(WINDOW_COMMAND_ROT_TOP_INC);
					break;

				case 'k':
					this->execute_cmd(WINDOW_COMMAND_ROT_BOT_DEC);
					break;

				case 'l':
					this->execute_cmd(WINDOW_COMMAND_ROT_BOT_INC);
					break;

				case 'r':
					this->execute_cmd(WINDOW_COMMAND_PADDING);
					break;

				case '2':
					this->execute_cmd(WINDOW_COMMAND_TOP_PAR);
					break;

				case '3':
					this->execute_cmd(WINDOW_COMMAND_BOT_PAR);
					break;

				case 'm':
					this->execute_cmd(WINDOW_COMMAND_AUDIO_MUTE);
					break;

				case ',':
					this->execute_cmd(WINDOW_COMMAND_VOLUME_DEC);
					break;

				case '.':
					this->execute_cmd(WINDOW_COMMAND_VOLUME_INC);
					break;

				case 'n':
					this->execute_cmd(WINDOW_COMMAND_AUDIO_RESTART);
					break;

				default:
					consumed = false;
					break;
			}

			break;
			
		case EVENT_KEY_PRESSED:
			switch(event_data.code) {
				case sf::Keyboard::Key::F1:
				case sf::Keyboard::Key::F2:
				case sf::Keyboard::Key::F3:
				case sf::Keyboard::Key::F4:
					this->execute_cmd(static_cast<PossibleWindowCommands>(WINDOW_COMMAND_LOAD_PROFILE_1 + ((int)event_data.code - (int)sf::Keyboard::Key::F1)));
					break;

				case sf::Keyboard::Key::F5:
				case sf::Keyboard::Key::F6:
				case sf::Keyboard::Key::F7:
				case sf::Keyboard::Key::F8:
					this->execute_cmd(static_cast<PossibleWindowCommands>(WINDOW_COMMAND_SAVE_PROFILE_1 + ((int)event_data.code - (int)sf::Keyboard::Key::F5)));
					break;
				default:
					consumed = false;
					break;
			}

			break;
		case EVENT_MOUSE_MOVED:
			consumed = false;
			break;
		case EVENT_MOUSE_BTN_PRESSED:
			consumed = false;
			break;
		case EVENT_MOUSE_BTN_RELEASED:
			consumed = false;
			break;
		case EVENT_JOYSTICK_BTN_PRESSED:
			consumed = false;
			break;
		case EVENT_JOYSTICK_MOVED:
			consumed = false;
			break;
		default:
			consumed = false;
			break;
	}
	return consumed;
}

void WindowScreen::poll(bool do_everything) {
	if(this->close_capture())
		return;
	if((this->m_info.is_fullscreen || this->display_data->mono_app_mode || this->display_data->force_disable_mouse) && this->m_info.show_mouse) {
		auto curr_time = std::chrono::high_resolution_clock::now();
		const std::chrono::duration<double> diff = curr_time - this->last_mouse_action_time;
		if(diff.count() > this->mouse_timeout)
			this->m_info.show_mouse = false;
	}
	this->poll_window(do_everything);
	bool done = false;
	while(!events_queue.empty()) {
		if(done)
			break;
		SFEvent event_data = events_queue.front();
		events_queue.pop();
		if((event_data.type == EVENT_KEY_PRESSED) && event_data.poweroff_cmd) {
			this->set_close(1);
			done = true;
			continue;
		}
		if(this->query_reset_request()) {
			this->reset_held_times();
			this->m_prepare_load = SIMPLE_RESET_DATA_INDEX;
			done = true;
			continue;
		}
		if(this->common_poll(event_data)) {
			if(this->close_capture())
				done = true;
			continue;
		}
		if((this->loaded_menu != CONNECT_MENU_TYPE) && (this->loaded_menu != RECONNECT_MENU_TYPE)) {
			if(this->main_poll(event_data))
				continue;
		}
		const bool mouse_press = (event_data.type == EVENT_MOUSE_BTN_PRESSED) || (event_data.type == EVENT_MOUSE_BTN_RELEASED);
		if((this->loaded_menu == DEFAULT_MENU_TYPE) || (this->loaded_menu_ptr == NULL)) {
			// With only the virtual mouse, a left click has to be able to open the menu
			if(this->mirror_menu && this->shared_data->ir_manager->is_mouse_mode_active() && (event_data.type == EVENT_MOUSE_BTN_PRESSED) && (event_data.mouse_button == sf::Mouse::Button::Left)) {
				this->setup_main_menu();
				continue;
			}
			if(this->loaded_menu != RECONNECT_MENU_TYPE)
				this->no_menu_poll(event_data);
			continue;
		}
		if(this->mirror_menu && (mouse_press || (event_data.type == EVENT_MOUSE_MOVED))) { // Menus are laid out on the canvas
			sf::Vector2i origin;
			int scale;
			if(this->mirror_menu_box(origin, scale)) {
				event_data.mouse_x = (event_data.mouse_x - origin.x) / scale;
				event_data.mouse_y = (event_data.mouse_y - origin.y) / scale;
			}
		}
		if(this->loaded_menu == REMAP_MENU_TYPE) {
			if((event_data.type != EVENT_MOUSE_BTN_PRESSED) || (event_data.mouse_button != sf::Mouse::Button::Left))
				continue;
			const sf::Vector2f point = this->mirror_menu ? sf::Vector2f((float)event_data.mouse_x, (float)event_data.mouse_y) : this->m_win.mapPixelToCoords({event_data.mouse_x, event_data.mouse_y}, this->m_view);
			if(!this->remap_menu->click(point))
				continue;
		}
		else if(!this->loaded_menu_ptr->poll(event_data))
			continue;

		switch(this->loaded_menu) {
			case DEFAULT_MENU_TYPE:
				break;
			case CONNECT_MENU_TYPE:
				if(this->check_connection_menu_result() != CONNECTION_MENU_NO_ACTION)
					done = true;
				break;
			case RECONNECT_MENU_TYPE:
				break;
			case MAIN_MENU_TYPE:
				switch(this->main_menu->selected_index) {
					case MAIN_MENU_OPEN:
						this->m_prepare_open = true;
						break;
					case MAIN_MENU_CLOSE_MENU:
						this->setup_no_menu();
						done = true;
						break;
					case MAIN_MENU_QUIT_APPLICATION:
						this->set_close(0);
						this->setup_no_menu();
						done = true;
						break;
					case MAIN_MENU_FULLSCREEN:
						this->fullscreen_change();
						done = true;
						break;
					case MAIN_MENU_SPLIT:
						this->split_change();
						done = true;
						break;
					case MAIN_MENU_VIDEO_SETTINGS:
						this->setup_video_menu();
						done = true;
						break;
					case MAIN_MENU_AUDIO_SETTINGS:
						this->setup_audio_menu();
						done = true;
						break;
					case MAIN_MENU_LOAD_PROFILES:
						this->setup_fileconfig_menu(false);
						done = true;
						break;
					case MAIN_MENU_SAVE_PROFILES:
						this->setup_fileconfig_menu(true);
						done = true;
						break;
					case MAIN_MENU_STATUS:
						this->setup_status_menu();
						done = true;
						break;
					case MAIN_MENU_LICENSES:
						this->setup_licenses_menu();
						done = true;
						break;
					case MAIN_MENU_EXTRA_SETTINGS:
						this->setup_extra_menu();
						done = true;
						break;
					case MAIN_MENU_INPUT_SETTINGS:
						this->setup_input_menu();
						done = true;
						break;
					case MAIN_MENU_INPUT_REDIRECTION:
						this->setup_input_redirection_menu();
						done = true;
						break;
					case MAIN_MENU_IST_SETTINGS:
					case MAIN_MENU_ISN_SETTINGS:
						this->setup_is_nitro_menu();
						done = true;
						break;
					case MAIN_MENU_OPTIMIZE_3DS_SETTINGS:
						this->setup_optimize_3ds_menu();
						done = true;
						break;
					case MAIN_MENU_PARTNER_CTR_SETTINGS:
						this->setup_partner_ctr_menu();
						done = true;
						break;
					case MAIN_MENU_SHUTDOWN:
						this->set_close(1);
						this->setup_no_menu();
						done = true;
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case AUDIO_MENU_TYPE:
				switch(this->audio_menu->selected_index) {
					case AUDIO_MENU_BACK:
						this->setup_main_menu(false);
						done = true;
						break;
					case AUDIO_MENU_NO_ACTION:
						break;
					case AUDIO_MENU_VOLUME_DEC:
						this->audio_data->change_audio_volume(false);
						break;
					case AUDIO_MENU_VOLUME_INC:
						this->audio_data->change_audio_volume(true);
						break;
					case AUDIO_MENU_MAX_LATENCY_DEC:
						this->audio_data->change_max_audio_latency(false);
						break;
					case AUDIO_MENU_MAX_LATENCY_INC:
						this->audio_data->change_max_audio_latency(true);
						break;
					case AUDIO_MENU_OUTPUT_DEC:
						this->audio_data->change_audio_output_type(false);
						break;
					case AUDIO_MENU_OUTPUT_INC:
						this->audio_data->change_audio_output_type(true);
						break;
					case AUDIO_MENU_MODE_DEC:
						this->audio_data->change_audio_mode_output(false);
						break;
					case AUDIO_MENU_MODE_INC:
						this->audio_data->change_audio_mode_output(true);
						break;
					case AUDIO_MENU_MUTE:
						this->audio_data->change_audio_mute();
						break;
					case AUDIO_MENU_RESTART:
						this->audio_data->request_audio_restart();
						break;
					case AUDIO_MENU_AUTO_SCAN:
						this->audio_data->change_auto_device_scan();
						break;
					case AUDIO_MENU_CHANGE_DEVICE:
						this->setup_audio_devices_menu();
						done = true;
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case SAVE_MENU_TYPE:
				switch(this->fileconfig_menu->selected_index) {
					case FILECONFIG_MENU_BACK:
						this->setup_main_menu(false);
						done = true;
						break;
					case FILECONFIG_MENU_NO_ACTION:
						break;
					case CREATE_NEW_FILE_INDEX:
						this->m_prepare_save = this->possible_files[this->possible_files.size() - 1].index + 1;
						done = true;
						break;
					default:
						this->m_prepare_save = this->fileconfig_menu->selected_index;
						done = true;
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case LOAD_MENU_TYPE:
				switch(this->fileconfig_menu->selected_index) {
					case FILECONFIG_MENU_BACK:
						this->setup_main_menu(false);
						done = true;
						break;
					case FILECONFIG_MENU_NO_ACTION:
						break;
					default:
						this->m_prepare_load = this->fileconfig_menu->selected_index;
						done = true;
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case VIDEO_MENU_TYPE:
				switch(this->video_menu->selected_index) {
					case VIDEO_MENU_BACK:
						this->setup_main_menu(false);
						done = true;
						break;
					case VIDEO_MENU_VSYNC:
						this->vsync_change();
						break;
					case VIDEO_MENU_ASYNC:
						this->async_change();
						break;
					case VIDEO_MENU_BLUR:
						this->blur_change();
						break;
					//case VIDEO_MENU_FAST_POLL:
					//	this->fast_poll_change();
					//	break;
					case VIDEO_MENU_PADDING:
						this->padding_change();
						break;
					case VIDEO_MENU_CROPPING:
						this->setup_crop_menu();
						done = true;
						break;
					case VIDEO_MENU_TOP_PAR:
						this->setup_par_menu(true);
						done = true;
						break;
					case VIDEO_MENU_BOT_PAR:
						this->setup_par_menu(false);
						done = true;
						break;
					case VIDEO_MENU_ONE_PAR:
						this->setup_par_menu(this->m_stype == ScreenType::TOP);
						done = true;
						break;
					case VIDEO_MENU_MENU_SCALING_DEC:
						this->menu_scaling_change(false);
						break;
					case VIDEO_MENU_MENU_SCALING_INC:
						this->menu_scaling_change(true);
						break;
					case VIDEO_MENU_WINDOW_SCALING_DEC:
						this->window_scaling_change(false);
						break;
					case VIDEO_MENU_WINDOW_SCALING_INC:
						this->window_scaling_change(true);
						break;
					case VIDEO_MENU_TOP_ROTATION_DEC:
						this->rotation_change(this->m_info.top_rotation, false);
						break;
					case VIDEO_MENU_TOP_ROTATION_INC:
						this->rotation_change(this->m_info.top_rotation, true);
						break;
					case VIDEO_MENU_BOTTOM_ROTATION_DEC:
						this->rotation_change(this->m_info.bot_rotation, false);
						break;
					case VIDEO_MENU_BOTTOM_ROTATION_INC:
						this->rotation_change(this->m_info.bot_rotation, true);
						break;
					case VIDEO_MENU_SMALL_SCREEN_OFFSET_DEC:
						this->offset_change(this->m_info.subscreen_offset, -0.1f);
						break;
					case VIDEO_MENU_SMALL_SCREEN_OFFSET_INC:
						this->offset_change(this->m_info.subscreen_offset, 0.1f);
						break;
					case VIDEO_MENU_ROTATION_SETTINGS:
						this->setup_rotation_menu();
						done = true;
						break;
					case VIDEO_MENU_OFFSET_SETTINGS:
						this->setup_offset_menu();
						done = true;
						break;
					case VIDEO_MENU_BFI_SETTINGS:
						this->setup_bfi_menu();
						done = true;
						break;
					case VIDEO_MENU_RESOLUTION_SETTINGS:
						this->setup_resolution_menu();
						done = true;
						break;
					case VIDEO_MENU_BOTTOM_SCREEN_POS:
						this->setup_relative_pos_menu();
						done = true;
						break;
					case VIDEO_MENU_GAMES_CROPPING:
						this->game_crop_enable_change();
						break;
					case VIDEO_MENU_NON_INT_SCALING:
						this->non_int_scaling_change(false);
						break;
					case VIDEO_MENU_SCALING_RATIO_SETTINGS:
						this->setup_scaling_ratio_menu();
						break;
					case VIDEO_MENU_CHANGE_TITLEBAR:
						this->titlebar_change();
						break;
					case VIDEO_MENU_VIDEO_EFFECTS_SETTINGS:
						this->setup_video_effects_menu();
						break;
					case VIDEO_MENU_SEPARATOR_SETTINGS:
						this->setup_separator_menu();
						break;
					case VIDEO_MENU_3D_SETTINGS:
						this->setup_main_3d_menu();
						break;
					case VIDEO_MENU_OUTPUT_FRAMERATE_SETTINGS:
						this->setup_output_framerate_menu();
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case CROP_MENU_TYPE:
				switch(this->crop_menu->selected_index) {
					case CROP_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case CROP_MENU_NO_ACTION:
						break;
					default:
						this->crop_value_change(this->crop_menu->selected_index);
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case TOP_PAR_MENU_TYPE:
				switch(this->par_menu->selected_index) {
					case PAR_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case PAR_MENU_NO_ACTION:
						break;
					default:
						this->par_value_change(this->par_menu->selected_index, true);
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case BOTTOM_PAR_MENU_TYPE:
				switch(this->par_menu->selected_index) {
					case PAR_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case PAR_MENU_NO_ACTION:
						break;
					default:
						this->par_value_change(this->par_menu->selected_index, false);
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case ROTATION_MENU_TYPE:
				switch(this->rotation_menu->selected_index) {
					case ROTATION_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case ROTATION_MENU_NO_ACTION:
						break;
					case ROTATION_MENU_TOP_ROTATION_DEC:
						this->rotation_change(this->m_info.top_rotation, false);
						break;
					case ROTATION_MENU_TOP_ROTATION_INC:
						this->rotation_change(this->m_info.top_rotation, true);
						break;
					case ROTATION_MENU_BOTTOM_ROTATION_DEC:
						this->rotation_change(this->m_info.bot_rotation, false);
						break;
					case ROTATION_MENU_BOTTOM_ROTATION_INC:
						this->rotation_change(this->m_info.bot_rotation, true);
						break;
					case ROTATION_MENU_BOTH_ROTATION_DEC:
						this->rotation_change(this->m_info.top_rotation, false);
						this->rotation_change(this->m_info.bot_rotation, false);
						break;
					case ROTATION_MENU_BOTH_ROTATION_INC:
						this->rotation_change(this->m_info.top_rotation, true);
						this->rotation_change(this->m_info.bot_rotation, true);
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case OFFSET_MENU_TYPE:
				switch(this->offset_menu->selected_index) {
					case OFFSET_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case OFFSET_MENU_NO_ACTION:
						break;
					case OFFSET_MENU_SMALL_OFFSET_DEC:
						this->offset_change(this->m_info.subscreen_offset, -0.1f);
						break;
					case OFFSET_MENU_SMALL_OFFSET_INC:
						this->offset_change(this->m_info.subscreen_offset, 0.1f);
						break;
					case OFFSET_MENU_SMALL_SCREEN_DISTANCE_DEC:
						this->offset_change(this->m_info.subscreen_attached_offset, -0.1f);
						break;
					case OFFSET_MENU_SMALL_SCREEN_DISTANCE_INC:
						this->offset_change(this->m_info.subscreen_attached_offset, 0.1f);
						break;
					case OFFSET_MENU_SCREENS_X_POS_DEC:
						this->offset_change(this->m_info.total_offset_x, -0.1f);
						break;
					case OFFSET_MENU_SCREENS_X_POS_INC:
						this->offset_change(this->m_info.total_offset_x, 0.1f);
						break;
					case OFFSET_MENU_SCREENS_Y_POS_DEC:
						this->offset_change(this->m_info.total_offset_y, -0.1f);
						break;
					case OFFSET_MENU_SCREENS_Y_POS_INC:
						this->offset_change(this->m_info.total_offset_y, 0.1f);
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case BFI_MENU_TYPE:
				switch(this->bfi_menu->selected_index) {
					case BFI_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case BFI_MENU_NO_ACTION:
						break;
					case BFI_MENU_TOGGLE:
						this->bfi_change();
						break;
					case BFI_MENU_DIVIDER_DEC:
						this->m_info.bfi_divider -= 1;
						if(this->m_info.bfi_divider < 2)
							this->m_info.bfi_divider = 2;
						if(this->m_info.bfi_amount > (this->m_info.bfi_divider - 1))
							this->m_info.bfi_amount = this->m_info.bfi_divider - 1;
						break;
					case BFI_MENU_DIVIDER_INC:
						this->m_info.bfi_divider += 1;
						if(this->m_info.bfi_divider > 10)
							this->m_info.bfi_divider = 10;
						break;
					case BFI_MENU_AMOUNT_DEC:
						this->m_info.bfi_amount -= 1;
						if(this->m_info.bfi_amount < 1)
							this->m_info.bfi_amount = 1;
						break;
					case BFI_MENU_AMOUNT_INC:
						this->m_info.bfi_amount += 1;
						if(this->m_info.bfi_amount > (this->m_info.bfi_divider - 1))
							this->m_info.bfi_amount = this->m_info.bfi_divider - 1;
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case RELATIVE_POS_MENU_TYPE:
				switch(this->relpos_menu->selected_index) {
					case REL_POS_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case REL_POS_MENU_NO_ACTION:
						break;
					case REL_POS_MENU_CONFIRM:
						this->bottom_pos_change(this->relpos_menu->selected_confirm_value);
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case RESOLUTION_MENU_TYPE:
				switch(this->resolution_menu->selected_index) {
					case RESOLUTION_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case RESOLUTION_MENU_NO_ACTION:
						break;
					default:
						this->m_info.fullscreen_mode_width = possible_resolutions[this->resolution_menu->selected_index].size.x;
						this->m_info.fullscreen_mode_height = possible_resolutions[this->resolution_menu->selected_index].size.y;
						this->m_info.fullscreen_mode_bpp = possible_resolutions[this->resolution_menu->selected_index].bitsPerPixel;
						this->create_window(true);
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case EXTRA_MENU_TYPE:
				switch(this->extra_menu->selected_index) {
					case EXTRA_SETTINGS_MENU_BACK:
						this->setup_main_menu(false);
						done = true;
						break;
					case EXTRA_SETTINGS_MENU_NO_ACTION:
						break;
					case EXTRA_SETTINGS_MENU_RESET_SETTINGS:
						this->m_prepare_load = SIMPLE_RESET_DATA_INDEX;
						this->setup_no_menu();
						done = true;
						break;
					case EXTRA_SETTINGS_MENU_QUIT_APPLICATION:
						this->set_close(0);
						this->setup_no_menu();
						done = true;
						break;
					case EXTRA_SETTINGS_MENU_FULLSCREEN:
						this->fullscreen_change();
						done = true;
						break;
					case EXTRA_SETTINGS_MENU_SPLIT:
						this->split_change();
						done = true;
						break;
					case EXTRA_SETTINGS_MENU_USB_CONFLICT_RESOLUTION:
						this->setup_usb_conflict_resolution_menu();
						done = true;
						break;
					case EXTRA_SETTINGS_MENU_CHANGE_PERIODIC_CONNECTION_TRY:
						this->shared_data->periodic_connection_try = !this->shared_data->periodic_connection_try;
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case REMAP_MENU_TYPE:
				if((this->remap_menu->selected_action == RemapMenu::ACTION_CHANGED) && this->remap_menu->is_touch())
					this->shared_data->ir_manager->set_touch_keys(this->remap_menu->get_touch());
				else if(this->remap_menu->selected_action == RemapMenu::ACTION_CHANGED) {
					ir::Config ir_config = this->shared_data->ir_manager->get_config();
					ir_config.remap = this->remap_menu->get_table();
					this->input_redirection_apply(ir_config);
				}
				else if(this->remap_menu->selected_action == RemapMenu::ACTION_BACK) {
					this->setup_input_redirection_menu();
					done = true;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case INPUT_REDIRECTION_MENU_TYPE:
				switch(this->input_redirection_menu->selected_index) {
					case IR_MENU_BACK:
						this->setup_main_menu(false);
						done = true;
						break;
					case IR_MENU_NO_ACTION:
						break;
					case IR_MENU_TOGGLE_ENABLED:
						this->input_redirection_enabled_change();
						break;
					case IR_MENU_IP_ADDRESS:
						this->ir_ip_menu_for_mirror = false;
						this->setup_input_redirection_ip_menu();
						done = true;
						break;
					case IR_MENU_MIRROR_IP:
						this->ir_ip_menu_for_mirror = true;
						this->setup_input_redirection_ip_menu();
						done = true;
						break;
					case IR_MENU_SERIAL_HOME:
						this->input_redirection_serial_toggle(&ir::Config::serial_home);
						break;
					case IR_MENU_SERIAL_DS_MODE:
						this->input_redirection_serial_toggle(&ir::Config::serial_ds_mode);
						break;
					case IR_MENU_REMAP:
						this->setup_remap_menu();
						done = true;
						break;
					case IR_MENU_TOUCH_KEYS:
						this->setup_remap_menu(true);
						done = true;
						break;
					case IR_MENU_MIRROR_AUTO_IP:
						this->input_redirection_mirror_auto_ip_change();
						break;
					case IR_MENU_MIRROR_INTERVAL_DEC:
						this->input_redirection_mirror_interval_change(-1);
						break;
					case IR_MENU_MIRROR_INTERVAL_INC:
						this->input_redirection_mirror_interval_change(1);
						break;
					case IR_MENU_MIC_GAIN_DEC:
						this->input_redirection_mic_gain_change(-2);
						break;
					case IR_MENU_MIC_GAIN_INC:
						this->input_redirection_mic_gain_change(2);
						break;
					case IR_MENU_MIC_DEVICE_DEC:
						this->input_redirection_mic_device_change(-1);
						break;
					case IR_MENU_MIC_DEVICE_INC:
						this->input_redirection_mic_device_change(1);
						break;
					case IR_MENU_MOUSE_SPEED_DEC:
						this->input_redirection_mouse_speed_change(-1);
						break;
					case IR_MENU_MOUSE_SPEED_INC:
						this->input_redirection_mouse_speed_change(1);
						break;
					case IR_MENU_MOUSE_RIGHT_CLICK:
						this->input_redirection_mouse_right_click_change();
						break;
					default:
						if((this->input_redirection_menu->selected_index >= IR_MENU_AXIS_FIRST) && (this->input_redirection_menu->selected_index <= IR_MENU_AXIS_LAST))
							this->input_redirection_axis_change(this->input_redirection_menu->selected_index - IR_MENU_AXIS_FIRST);
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case INPUT_REDIRECTION_IP_MENU_TYPE:
				switch(this->input_redirection_ip_menu->selected_index) {
					case IR_IP_MENU_BACK:
						this->setup_input_redirection_menu(false);
						done = true;
						break;
					case IR_IP_MENU_NO_ACTION:
						break;
					case IR_IP_MENU_OCTET_CHANGE:
						this->input_redirection_ip_octet_change(this->input_redirection_ip_menu->selected_octet, this->input_redirection_ip_menu->selected_delta);
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case SHORTCUTS_MENU_TYPE:
				switch(this->shortcut_menu->selected_index) {
					case SHORTCUT_MENU_BACK:
						this->setup_input_menu(false);
						done = true;
						break;
					case SHORTCUT_MENU_NO_ACTION:
						break;
					default:
						this->chosen_button = this->shortcut_menu->selected_index;
						this->setup_action_selection_menu();
						done = true;
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case ACTION_SELECTION_MENU_TYPE:
				switch(this->action_selection_menu->selected_index) {
					case ACTION_SELECTION_MENU_BACK:
						this->setup_shortcuts_menu(false);
						done = true;
						break;
					case ACTION_SELECTION_MENU_NO_ACTION:
						break;
					default:
						(*this->possible_buttons_ptrs[this->chosen_button]) = this->possible_actions[this->action_selection_menu->selected_index];
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case STATUS_MENU_TYPE:
				switch(this->status_menu->selected_index) {
					case STATUS_MENU_BACK:
						this->setup_main_menu(false);
						done = true;
						break;
					case STATUS_MENU_NO_ACTION:
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case LICENSES_MENU_TYPE:
				switch(this->license_menu->selected_index) {
					case LICENSE_MENU_BACK:
						this->setup_main_menu(false);
						done = true;
						break;
					case LICENSE_MENU_NO_ACTION:
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case SCALING_RATIO_MENU_TYPE:
				switch(this->scaling_ratio_menu->selected_index) {
					case SCALING_RATIO_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case SCALING_RATIO_MENU_NO_ACTION:
						break;
					case SCALING_RATIO_MENU_FULLSCREEN_SCALING_TOP:
						this->ratio_change(true);
						break;
					case SCALING_RATIO_MENU_FULLSCREEN_SCALING_BOTTOM:
						this->ratio_change(false);
						break;
					case SCALING_RATIO_MENU_NON_INT_SCALING_TOP:
						this->non_int_scaling_change(true);
						break;
					case SCALING_RATIO_MENU_NON_INT_SCALING_BOTTOM:
						this->non_int_scaling_change(false);
						break;
					case SCALING_RATIO_MENU_ALGO_DEC:
						this->non_int_mode_change(false);
						break;
					case SCALING_RATIO_MENU_ALGO_INC:
						this->non_int_mode_change(true);
						break;
					case SCALING_RATIO_MENU_FORCE_SAME_SCALING:
						this->force_same_scaling_change();
						break;
					case SCALING_RATIO_MENU_CHANGE_RATIO_CYCLING:
						this->change_ratio_cycle();
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case ISN_MENU_TYPE:
				switch(this->is_nitro_menu->selected_index) {
					case ISN_MENU_BACK:
						this->setup_main_menu(false);
						done = true;
						break;
					case ISN_MENU_NO_ACTION:
						break;
					case ISN_MENU_DELAY:
						break;
					case ISN_MENU_TYPE_DEC:
						this->is_nitro_capture_type_change(false);
						break;
					case ISN_MENU_TYPE_INC:
						this->is_nitro_capture_type_change(true);
						break;
					case ISN_MENU_SPEED_DEC:
						this->is_nitro_capture_speed_change(false);
						break;
					case ISN_MENU_SPEED_INC:
						this->is_nitro_capture_speed_change(true);
						break;
					case ISN_MENU_RESET:
						this->is_nitro_capture_reset_hw();
						break;
					case ISN_MENU_BATTERY_DEC:
						this->is_nitro_battery_change(false);
						break;
					case ISN_MENU_BATTERY_INC:
						this->is_nitro_battery_change(true);
						break;
					case ISN_MENU_AC_ADAPTER_TOGGLE:
						this->is_nitro_ac_adapter_change();
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case PARTNER_CTR_MENU_TYPE:
				switch(this->partner_ctr_menu->selected_index) {
					case PCTR_MENU_BACK:
						this->setup_main_menu(false);
						done = true;
						break;
					case PCTR_MENU_NO_ACTION:
						break;
					case PCTR_MENU_RESET:
						this->partner_ctr_reset_hw();
						break;
					case PCTR_MENU_BATTERY_DEC:
						this->partner_ctr_battery_change(false);
						break;
					case PCTR_MENU_BATTERY_INC:
						this->partner_ctr_battery_change(true);
						break;
					case PCTR_MENU_AC_ADAPTER_CONNECTED_TOGGLE:
						this->partner_ctr_ac_adapter_connected_change();
						break;
					case PCTR_MENU_AC_ADAPTER_CHARGING_TOGGLE:
						this->partner_ctr_ac_adapter_charging_change();
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case VIDEO_EFFECTS_MENU_TYPE:
				switch(this->video_effects_menu->selected_index) {
					case VIDEO_EFFECTS_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case VIDEO_EFFECTS_MENU_NO_ACTION:
						break;
					case VIDEO_EFFECTS_MENU_INPUT_COLORSPACE_INC:
						this->input_colorspace_mode_change(true);
						break;
					case VIDEO_EFFECTS_MENU_INPUT_COLORSPACE_DEC:
						this->input_colorspace_mode_change(false);
						break;
					case VIDEO_EFFECTS_MENU_FRAME_BLENDING_INC:
						this->frame_blending_mode_change(true);
						break;
					case VIDEO_EFFECTS_MENU_FRAME_BLENDING_DEC:
						this->frame_blending_mode_change(false);
						break;
					case VIDEO_EFFECTS_MENU_COLOR_CORRECTION_MENU:
						this->setup_color_correction_menu();
						done = true;
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case INPUT_MENU_TYPE:
				switch(this->input_menu->selected_index) {
					case INPUT_MENU_BACK:
						this->setup_main_menu(false);
						done = true;
						break;
					case INPUT_MENU_NO_ACTION:
						break;
					case INPUT_MENU_SHORTCUT_SETTINGS:
						this->setup_shortcuts_menu();
						done = true;
						break;
					case INPUT_MENU_TOGGLE_BUTTONS:
						this->input_toggle_change(this->shared_data->input_data.enable_buttons_input);
						break;
					case INPUT_MENU_TOGGLE_JOYSTICK:
						this->input_toggle_change(this->shared_data->input_data.enable_controller_input);
						break;
					case INPUT_MENU_TOGGLE_KEYBOARD:
						this->input_toggle_change(this->shared_data->input_data.enable_keyboard_input);
						break;
					case INPUT_MENU_TOGGLE_MOUSE:
						this->input_toggle_change(this->shared_data->input_data.enable_mouse_input);
						break;
					case INPUT_MENU_TOGGLE_FAST_POLL:
						this->fast_poll_change();
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case AUDIO_DEVICE_MENU_TYPE:
				switch(this->audio_device_menu->selected_index) {
					case AUDIODEVICE_MENU_BACK:
						this->setup_audio_menu(false);
						done = true;
						break;
					case AUDIODEVICE_MENU_NO_ACTION:
						break;
					default:
						audio_output_device_data tmp_out_device;
						int output_device_index = this->audio_device_menu->selected_index - 1;
						if((output_device_index >= 0) && (output_device_index < ((int)this->possible_audio_devices.size()))) {
							tmp_out_device.preference_requested = true;
							tmp_out_device.preferred = this->possible_audio_devices[output_device_index];
						}
						this->audio_device_change(tmp_out_device);
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case SEPARATOR_MENU_TYPE:
				switch(this->separator_menu->selected_index) {
					case SEPARATOR_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case SEPARATOR_MENU_NO_ACTION:
						break;
					case SEPARATOR_MENU_SIZE_DEC_1:
						this->separator_size_change(-1);
						break;
					case SEPARATOR_MENU_SIZE_INC_1:
						this->separator_size_change(1);
						break;
					case SEPARATOR_MENU_SIZE_DEC_10:
						this->separator_size_change(-10);
						break;
					case SEPARATOR_MENU_SIZE_INC_10:
						this->separator_size_change(10);
						break;
					case SEPARATOR_MENU_WINDOW_MUL_DEC:
						this->separator_windowed_multiplier_change(false);
						break;
					case SEPARATOR_MENU_WINDOW_MUL_INC:
						this->separator_windowed_multiplier_change(true);
						break;
					case SEPARATOR_MENU_FULLSCREEN_MUL_DEC:
						this->separator_fullscreen_multiplier_change(false);
						break;
					case SEPARATOR_MENU_FULLSCREEN_MUL_INC:
						this->separator_fullscreen_multiplier_change(true);
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case COLOR_CORRECTION_MENU_TYPE:
				switch(this->color_correction_menu->selected_index) {
					case COLORCORRECTION_MENU_BACK:
						this->setup_video_effects_menu(false);
						done = true;
						break;
					case COLORCORRECTION_MENU_NO_ACTION:
						break;
					default:
						this->color_correction_value_change(this->color_correction_menu->selected_index);
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case MAIN_3D_MENU_TYPE:
				switch(this->main_3d_menu->selected_index) {
					case MAIN_3D_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case MAIN_3D_MENU_NO_ACTION:
						break;
					case MAIN_3D_MENU_REQUEST_3D_TOGGLE:
						this->request_3d_change();
						break;
					case MAIN_3D_MENU_INTERLEAVED_TOGGLE:
						this->interleaved_3d_change();
						break;
					case MAIN_3D_MENU_SQUISH_TOP_TOGGLE:
						this->squish_3d_change(true);
						break;
					case MAIN_3D_MENU_SQUISH_BOTTOM_TOGGLE:
						this->squish_3d_change(false);
						break;
					case MAIN_3D_MENU_SECOND_SCREEN_POSITION_SETTINGS:
						this->setup_second_screen_3d_relpos_menu();
						done = true;
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case SECOND_SCREEN_RELATIVE_POS_MENU_TYPE:
				switch(this->second_screen_3d_relpos_menu->selected_index) {
					case SECOND_SCREEN_3D_REL_POS_MENU_BACK:
						this->setup_main_3d_menu(false);
						done = true;
						break;
					case SECOND_SCREEN_3D_REL_POS_MENU_NO_ACTION:
						break;
					case SECOND_SCREEN_3D_REL_POS_MENU_CONFIRM:
						this->second_screen_3d_pos_change(this->second_screen_3d_relpos_menu->selected_confirm_value);
						break;
					case SECOND_SCREEN_3D_REL_POS_MENU_TOGGLE_MATCH:
						this->second_screen_3d_match_bottom_pos_change();
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case USB_CONFLICT_RESOLUTION_MENU_TYPE:
				switch(this->usb_conflict_resolution_menu->selected_index) {
					case USBCONRESO_MENU_BACK:
						this->setup_extra_menu(false);
						done = true;
						break;
					case USBCONRESO_MENU_NO_ACTION:
						break;
					case USBCONRESO_MENU_NISE_DS:
						this->devices_allowed_change(CC_NISETRO_DS);
						break;
					case USBCONRESO_MENU_OPTI_O3DS:
						this->devices_allowed_change(CC_OPTIMIZE_O3DS);
						break;
					case USBCONRESO_MENU_OPTI_N3DSV2:
						this->devices_allowed_change(CC_OPTIMIZE_N3DSV2);
						break;
					case USBCONRESO_MENU_OPTI_O2DS:
						this->devices_allowed_change(CC_OPTIMIZE_O_O2DS);
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case OPTIMIZE_3DS_MENU_TYPE:
				switch(this->optimize_3ds_menu->selected_index) {
					case OPTIMIZE3DS_MENU_BACK:
						this->setup_main_menu(false);
						done = true;
						break;
					case OPTIMIZE3DS_MENU_NO_ACTION:
						break;
					case OPTIMIZE3DS_MENU_INFO_DEVICE_ID:
						break;
					case OPTIMIZE3DS_MENU_COPY_DEVICE_ID:
						sf::Clipboard::setString(get_device_id_string(this->capture_status));
						this->print_notification("Device ID copied!");
						break;
					case OPTIMIZE3DS_MENU_OPTIMIZE_SERIAL_KEY:
						break;
					case OPTIMIZE3DS_MENU_OPTIMIZE_SERIAL_KEY_MENU:
						this->setup_optimize_serial_key_add_menu();
						break;
					case OPTIMIZE3DS_MENU_OLD_FW_SETTINGS_MENU:
						this->setup_optimize_old_fw_config_menu();
						break;
					case OPTIMIZE3DS_MENU_INPUT_VIDEO_FORMAT_INC:
						this->input_video_data_format_request_change(true, this->capture_status->device_specific_status.optimize_status.request_low_bw_format);
						break;
					case OPTIMIZE3DS_MENU_INPUT_VIDEO_FORMAT_DEC:
						this->input_video_data_format_request_change(false, this->capture_status->device_specific_status.optimize_status.request_low_bw_format);
						break;
					case OPTIMIZE2DS_MENU_INPUT_VIDEO_FORMAT_INC:
						this->input_video_data_format_request_change(true, this->capture_status->device_specific_status.optimize_status.request_low_bw_format_old_2ds);
						break;
					case OPTIMIZE2DS_MENU_INPUT_VIDEO_FORMAT_DEC:
						this->input_video_data_format_request_change(false, this->capture_status->device_specific_status.optimize_status.request_low_bw_format_old_2ds);
						break;
					case OPTIMIZE3DS_MENU_N3DS_DOWNGRADEV2_MENU:
						this->setup_optimize_n3ds_downgradev2_menu();
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case OPTIMIZE_SERIAL_KEY_ADD_MENU_TYPE:
				switch(this->optimize_serial_key_add_menu->selected_index) {
					case OPTIMIZE_SERIAL_KEY_ADD_MENU_BACK:
						this->setup_optimize_3ds_menu(false);
						done = true;
						break;
					case OPTIMIZE_SERIAL_KEY_ADD_MENU_NO_ACTION:
						break;
					case OPTIMIZE_SERIAL_KEY_ADD_MENU_CONFIRM:
						if(add_new_cc_key(this->optimize_serial_key_add_menu->get_key(), CAPTURE_CONN_CYPRESS_OPTIMIZE, this->optimize_serial_key_add_menu->key_for_new)) {
							check_device_serial_key_update(this->capture_status, this->optimize_serial_key_add_menu->key_for_new, this->optimize_serial_key_add_menu->get_key());
							this->setup_optimize_3ds_menu(false);
							done = true;
						}
						break;
					case OPTIMIZE_SERIAL_KEY_ADD_MENU_TARGET_DEC:
						this->optimize_serial_key_add_menu->key_for_new = !this->optimize_serial_key_add_menu->key_for_new;
						break;
					case OPTIMIZE_SERIAL_KEY_ADD_MENU_TARGET_INC:
						this->optimize_serial_key_add_menu->key_for_new = !this->optimize_serial_key_add_menu->key_for_new;
						break;
					case OPTIMIZE_SERIAL_KEY_ADD_MENU_TARGET_INFO:
						break;
					case OPTIMIZE_SERIAL_KEY_ADD_MENU_SELECT_TEXTBOX:
						break;
					case OPTIMIZE_SERIAL_KEY_ADD_MENU_KEY_PRINT:
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case OPTIMIZE_OLD_FW_CONFIG_MENU:
				switch(this->optimize_old_fw_config_menu->selected_index) {
					case OPTIMIZEOLDFWCONFIG_MENU_BACK:
						this->setup_optimize_3ds_menu(false);
						done = true;
						break;
					case OPTIMIZEOLDFWCONFIG_MENU_NO_ACTION:
						break;
					case OPTIMIZEOLDFWCONFIG_MENU_CHANGE_INC:
						optimize_old_fw_menu_change_param(true);
						break;
					case OPTIMIZEOLDFWCONFIG_MENU_CHANGE_DEC:
						optimize_old_fw_menu_change_param(false);
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case OPTIMIZE_3DS_DOWNGRADEV2_MENU_TYPE:
				switch(this->optimize_3ds_downgradev2_menu->selected_index) {
					case OPTIMIZE3DS_DOWNGRADEV2_MENU_BACK:
						this->setup_optimize_3ds_menu(false);
						done = true;
						break;
					case OPTIMIZE3DS_DOWNGRADEV2_MENU_NO_ACTION:
						break;
					case OPTIMIZE3DS_DOWNGRADEV2_MENU_CONFIRM:
						this->capture_status->device_specific_status.optimize_status.request_optimize_n3ds_downgradev2 = true;
						this->setup_no_menu();
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			case OUTPUT_FRAMERATE_MENU_TYPE:
				switch(this->output_framerate_menu->selected_index) {
					case OUTPUT_FRAMERATE_MENU_BACK:
						this->setup_video_menu(false);
						done = true;
						break;
					case OUTPUT_FRAMERATE_MENU_NO_ACTION:
						break;
					case OUTPUT_FRAMERATE_MENU_MODE_INC:
					case OUTPUT_FRAMERATE_MENU_MODE_DEC:
						this->display_data->fixed_output_framerate = !this->display_data->fixed_output_framerate;
						break;
					case OUTPUT_FRAMERATE_MENU_RATE_001_INC:
						change_display_data_fixed_framerate(this->display_data, 0.01);
						break;
					case OUTPUT_FRAMERATE_MENU_RATE_001_DEC:
						change_display_data_fixed_framerate(this->display_data, -0.01);
						break;
					case OUTPUT_FRAMERATE_MENU_RATE_01_INC:
						change_display_data_fixed_framerate(this->display_data, 0.1);
						break;
					case OUTPUT_FRAMERATE_MENU_RATE_01_DEC:
						change_display_data_fixed_framerate(this->display_data, -0.1);
						break;
					case OUTPUT_FRAMERATE_MENU_RATE_1_INC:
						change_display_data_fixed_framerate(this->display_data, 1);
						break;
					case OUTPUT_FRAMERATE_MENU_RATE_1_DEC:
						change_display_data_fixed_framerate(this->display_data, -1);
						break;
					case OUTPUT_FRAMERATE_MENU_RATE_10_INC:
						change_display_data_fixed_framerate(this->display_data, 10);
						break;
					case OUTPUT_FRAMERATE_MENU_RATE_10_DEC:
						change_display_data_fixed_framerate(this->display_data, -10);
						break;
					default:
						break;
				}
				this->loaded_menu_ptr->reset_output_option();
				break;
			default:
				break;
		}
	}
}

int WindowScreen::check_connection_menu_result() {
	return this->connection_menu->selected_index;
}

void WindowScreen::end_connection_menu() {
	this->setup_no_menu();
}

void WindowScreen::end_reconnection_menu() {
	this->setup_no_menu();
}

void WindowScreen::update_ds_3ds_connection(bool changed_type) {
	if(changed_type && (this->curr_menu == CROP_MENU_TYPE))
		this->setup_no_menu();
	if(changed_type)
		this->prepare_size_ratios(false, false);
	else
		this->prepare_size_ratios(true, true);
	this->future_operations.call_crop = true;
}

void WindowScreen::update_capture_specific_settings() {
	if(this->curr_menu == MAIN_MENU_TYPE) {
		this->setup_no_menu();
		this->setup_main_menu(true, true);
	}
	if(this->curr_menu == ISN_MENU_TYPE)
		this->setup_no_menu();
	if(this->curr_menu == PARTNER_CTR_MENU_TYPE)
		this->setup_no_menu();
	if(this->curr_menu == OPTIMIZE_3DS_MENU_TYPE)
		this->setup_no_menu();
	if(this->curr_menu == OPTIMIZE_SERIAL_KEY_ADD_MENU_TYPE)
		this->setup_no_menu();
	if(this->curr_menu == OPTIMIZE_OLD_FW_CONFIG_MENU)
		this->setup_no_menu();
	if(this->curr_menu == OPTIMIZE_3DS_DOWNGRADEV2_MENU_TYPE)
		this->setup_no_menu();
}

int WindowScreen::load_data() {
	int ret_val = this->m_prepare_load;
	this->m_prepare_load = 0;
	return ret_val;
}

int WindowScreen::save_data() {
	int ret_val = this->m_prepare_save;
	this->m_prepare_save = 0;
	return ret_val;
}

bool WindowScreen::open_capture() {
	bool ret_val = this->m_prepare_open;
	this->m_prepare_open = false;
	return ret_val;
}

bool WindowScreen::close_capture() {
	return this->m_prepare_quit;
}

bool WindowScreen::scheduled_split() {
	bool ret_val = this->m_scheduled_split;
	this->m_scheduled_split = false;
	return ret_val;
}

int WindowScreen::get_ret_val() {
	if(!this->m_prepare_quit)
		return -1;
	return this->ret_val;
}

bool WindowScreen::query_reset_request() {
	this->reset_held_times(false);
	std::chrono::time_point<std::chrono::high_resolution_clock> curr_time = std::chrono::high_resolution_clock::now();
	if(check_held_diff(curr_time, this->right_click_action) > this->bad_resolution_timeout)
		return true;
	if(check_held_diff(curr_time, this->enter_action) > this->bad_resolution_timeout)
		return true;
	if(check_held_diff(curr_time, this->pgdown_action) > this->bad_resolution_timeout)
		return true;
	if(check_held_diff(curr_time, this->extra_enter_action) > this->bad_resolution_timeout)
		return true;
	if(check_held_diff(curr_time, this->extra_pgdown_action) > this->bad_resolution_timeout)
		return true;
	if(check_held_diff(curr_time, this->controller_button_action) > this->bad_resolution_timeout)
		return true;
	if(check_held_diff(curr_time, this->touch_action) > this->bad_resolution_timeout)
		return true;
	return false;
}

void WindowScreen::reset_held_times(bool force) {
	if(force || (!this->shared_data->input_data.enable_mouse_input))
		check_held_reset(false, this->right_click_action);
	if(force || (!this->shared_data->input_data.enable_keyboard_input))
		check_held_reset(false, this->enter_action);
	if(force || (!this->shared_data->input_data.enable_keyboard_input))
		check_held_reset(false, this->pgdown_action);
	if(force || (!this->shared_data->input_data.enable_buttons_input))
		check_held_reset(false, this->extra_enter_action);
	if(force || (!this->shared_data->input_data.enable_buttons_input))
		check_held_reset(false, this->extra_pgdown_action);
	if(force || (!this->shared_data->input_data.enable_controller_input))
		check_held_reset(false, this->controller_button_action);
	if(force)
		check_held_reset(false, this->touch_action);
}

void WindowScreen::poll_window(bool do_everything) {
	// Closed windows too: they have to say that they don't show the bottom screen any more
	if(do_everything && (this->shared_data->ir_manager != NULL))
		this->update_mirror_menu();
	if(this->m_win.isOpen()) {
		if(do_everything) {
			auto curr_time = std::chrono::high_resolution_clock::now();
			const std::chrono::duration<double> diff = curr_time - this->last_poll_time;
			FPSArrayInsertElement(&poll_fps, diff.count());
			this->last_poll_time = curr_time;
			if(this->shared_data->ir_manager != NULL) {
				this->shared_data->ir_manager->update_joystick(ir::take_joystick_snapshot());
				this->ir_publish_menu_state();
				this->ir_publish_mouse_state();
				// A menu may have been opened (keyboard/controller) while the pointer was held on the bottom screen
				if((this->ir_mouse_down || this->ir_finger_redirected) && (!this->ir_active()))
					this->ir_release();
			}
			while(const std::optional event = this->m_win.pollEvent()) {
				if(event->is<sf::Event::Closed>())
					events_queue.emplace(EVENT_CLOSED);
				else if(const auto* keyPressed = event->getIf<sf::Event::KeyPressed>()) {
					if(this->shared_data->input_data.enable_keyboard_input)
						events_queue.emplace(true, keyPressed->code, keyPressed->alt, keyPressed->control, keyPressed->shift, keyPressed->system);
				}
				else if(const auto* keyReleased = event->getIf<sf::Event::KeyReleased>()) {
					if(this->shared_data->input_data.enable_keyboard_input)
						events_queue.emplace(false, keyReleased->code, keyReleased->alt, keyReleased->control, keyReleased->shift, keyReleased->system);
				}
				else if(const auto* textEntered = event->getIf<sf::Event::TextEntered>()) {
					if(this->shared_data->input_data.enable_keyboard_input)
						events_queue.emplace(textEntered->unicode);
				}
				else if(const auto* joystick_press = event->getIf<sf::Event::JoystickButtonPressed>()) {
					if(this->shared_data->input_data.enable_controller_input)
						events_queue.emplace(true, joystick_press->joystickId, joystick_press->button);
				}
				else if(const auto* joystick_release = event->getIf<sf::Event::JoystickButtonReleased>()) {
					if(this->shared_data->input_data.enable_controller_input)
						events_queue.emplace(false, joystick_release->joystickId, joystick_release->button);
				}
				else if(const auto* joystick_movement = event->getIf<sf::Event::JoystickMoved>()) {
					if(this->shared_data->input_data.enable_controller_input)
						events_queue.emplace(joystick_movement->joystickId, joystick_movement->axis, joystick_movement->position);
				}
				else if(const auto* mouse_pressed = event->getIf<sf::Event::MouseButtonPressed>()) {
					if(this->shared_data->input_data.enable_mouse_input) {
						if(!this->ir_mouse_press(mouse_pressed->button, mouse_pressed->position))
							events_queue.emplace(true, mouse_pressed->button, mouse_pressed->position);
					}
				}
				else if(const auto* mouse_released = event->getIf<sf::Event::MouseButtonReleased>()) {
					if(this->shared_data->input_data.enable_mouse_input) {
						if(!this->ir_mouse_release(mouse_released->button))
							events_queue.emplace(false, mouse_released->button, mouse_released->position);
					}
				}
				else if(const auto* mouse_movement = event->getIf<sf::Event::MouseMoved>()) {
					if(this->shared_data->input_data.enable_mouse_input) {
						if(!this->ir_mouse_move(mouse_movement->position))
							events_queue.emplace(mouse_movement->position);
					}
				}
				else if(event->is<sf::Event::FocusLost>()) {
					this->ir_release();
				}
				else if(const auto* touch_began = event->getIf<sf::Event::TouchBegan>()) {
					if(this->ir_finger_begin(touch_began->finger, touch_began->position)) {
						// Forwarded to the 3DS instead of driving the GUI
					}
					else if(touch_began->finger < NUM_FINGERS_SUPPORTED) {
						this->is_touch_currently_active[touch_began->finger] = true;
						this->touch_position[touch_began->finger] = touch_began->position;
					}
				}
				else if(const auto* touch_moved = event->getIf<sf::Event::TouchMoved>()) {
					if(this->ir_finger_move(touch_moved->finger, touch_moved->position)) {
						// Same as above
					}
					else if(touch_moved->finger < NUM_FINGERS_SUPPORTED)
						this->touch_position[touch_moved->finger] = touch_moved->position;
				}
				else if(const auto* touch_ended = event->getIf<sf::Event::TouchEnded>()) {
					if(this->ir_finger_end(touch_ended->finger)) {
						// Same as above
					}
					else if(touch_ended->finger < NUM_FINGERS_SUPPORTED)
						this->is_touch_currently_active[touch_ended->finger] = false;
				}
				else if(const auto* resized = event->getIf<sf::Event::Resized>()) {
					events_queue.emplace(resized->size);
				}
			}
		}
		if(this->m_win.hasFocus()) {
			if(do_everything) {
				check_held_reset(sf::Mouse::isButtonPressed(sf::Mouse::Button::Right), this->right_click_action);
				bool found = false;
				for(unsigned int i = 0; i < sf::Joystick::Count; i++) {
					if(!sf::Joystick::isConnected(i))
						continue;
					if(sf::Joystick::getButtonCount(i) <= 0)
						continue;
					found = true;
					check_held_reset(sf::Joystick::isButtonPressed(i, 0), this->controller_button_action);
					break;
				}
				if(!found)
					check_held_reset(false, this->controller_button_action);
				bool touch_active = this->is_touch_currently_active[0];
				check_held_reset(touch_active, this->touch_action);
				check_held_reset(touch_active, this->touch_right_click_action);
				if(touch_active) {
					sf::Vector2i touch_pos = this->touch_position[0];
					auto curr_time = std::chrono::high_resolution_clock::now();
					const std::chrono::duration<double> diff = curr_time - this->touch_right_click_action.start_time;
					if(diff.count() > this->touch_long_press_timer) {
						events_queue.emplace(true, sf::Mouse::Button::Right, touch_pos);
						this->touch_right_click_action.start_time = std::chrono::high_resolution_clock::now();
						if(this->curr_menu == DEFAULT_MENU_TYPE)
							this->can_create_small_touches = false;
					}
					if(this->can_create_small_touches) {
						const std::chrono::duration<double> difftouch = curr_time - this->last_touch_left_time;
						if(difftouch.count() > this->touch_short_press_timer) {
							events_queue.emplace(true, sf::Mouse::Button::Left, touch_pos);
							this->last_touch_left_time = std::chrono::high_resolution_clock::now();
						}
					}
				}
				else
					this->can_create_small_touches = true;
				if(this->shared_data->input_data.enable_controller_input)
					joystick_axis_poll(this->events_queue);
			}
			if(this->shared_data->input_data.enable_buttons_input)
				extra_buttons_poll(this->events_queue);
		}
		else {
			this->can_create_small_touches = true;
			this->reset_held_times();
			check_held_reset(false, this->touch_right_click_action);
		}
	}
	else {
		for(int i = 0; i < NUM_FINGERS_SUPPORTED; i++)
			this->is_touch_currently_active[i] = false;
		this->can_create_small_touches = true;
		this->reset_held_times();
		check_held_reset(false, this->touch_right_click_action);
	}
}

void WindowScreen::prepare_menu_draws(int view_size_x, int view_size_y) {
	float menu_scaling_factor = this->mirror_menu ? 1.0f : (float)this->loaded_info.menu_scaling_factor;
	switch(this->loaded_menu) {
		case CONNECT_MENU_TYPE:
			this->connection_menu->prepare(menu_scaling_factor, view_size_x, view_size_y);
			break;
		case MAIN_MENU_TYPE:
			this->main_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->capture_status->connected);
			break;
		case VIDEO_MENU_TYPE:
			this->video_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, &this->loaded_info, this->m_stype);
			break;
		case CROP_MENU_TYPE:
			this->crop_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, *this->get_crop_index_ptr(&this->loaded_info));
			break;
		case TOP_PAR_MENU_TYPE:
			this->par_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->loaded_info.top_par);
			break;
		case BOTTOM_PAR_MENU_TYPE:
			this->par_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->loaded_info.bot_par);
			break;
		case ROTATION_MENU_TYPE:
			this->rotation_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, &this->loaded_info);
			break;
		case OFFSET_MENU_TYPE:
			this->offset_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, &this->loaded_info);
			break;
		case AUDIO_MENU_TYPE:
			this->audio_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->audio_data);
			break;
		case BFI_MENU_TYPE:
			this->bfi_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, &this->loaded_info);
			break;
		case RELATIVE_POS_MENU_TYPE:
			this->relpos_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->loaded_info.bottom_pos);
			break;
		case RESOLUTION_MENU_TYPE:
			this->resolution_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->loaded_info.fullscreen_mode_width, this->loaded_info.fullscreen_mode_height);
			break;
		case SAVE_MENU_TYPE:
			this->fileconfig_menu->prepare(menu_scaling_factor, view_size_x, view_size_y);
			break;
		case LOAD_MENU_TYPE:
			this->fileconfig_menu->prepare(menu_scaling_factor, view_size_x, view_size_y);
			break;
		case EXTRA_MENU_TYPE:
			this->extra_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->shared_data->periodic_connection_try);
			break;
		case INPUT_REDIRECTION_MENU_TYPE:
			{
				ir::Config ir_config = (this->shared_data->ir_manager != NULL) ? this->shared_data->ir_manager->get_config() : ir::Config();
				this->input_redirection_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, ir_config.enabled, ir_config.ip, ir_config.virtual_mouse_speed, ir_config.virtual_mouse_right_click, ir_config.mirror_ip, ir_config.mirror_auto_ip, ir_config.mirror_interval_ms, ir_config.mic_output_device, ir_config.accel_map, ir_config.gyro_map, ir_config.serial_home, ir_config.serial_ds_mode, ir_config.mic_gain_db);
			}
			break;
		case REMAP_MENU_TYPE:
			{
				int x, y, width, height, window_width, window_height;
				if(this->mirror_menu)
					this->remap_menu->set_area(sf::FloatRect({0, 0}, {(float)view_size_x, (float)view_size_y}));
				else if(this->ir_bottom_screen_local_area(x, y, width, height, window_width, window_height)) {
					const sf::Vector2f from = this->m_win.mapPixelToCoords({x, y}, this->m_view);
					const sf::Vector2f to = this->m_win.mapPixelToCoords({x + width, y + height}, this->m_view);
					this->remap_menu->set_area(sf::FloatRect(from, to - from));
				}
			}
			break;
		case INPUT_REDIRECTION_IP_MENU_TYPE:
			{
				ir::Config ir_config = (this->shared_data->ir_manager != NULL) ? this->shared_data->ir_manager->get_config() : ir::Config();
				this->input_redirection_ip_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->ir_ip_menu_for_mirror ? ir_config.mirror_ip : ir_config.ip);
			}
			break;
		case SHORTCUTS_MENU_TYPE:
			this->shortcut_menu->prepare(menu_scaling_factor, view_size_x, view_size_y);
			break;
		case ACTION_SELECTION_MENU_TYPE:
			this->action_selection_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, (*this->possible_buttons_ptrs[this->chosen_button])->cmd);
			break;
		case STATUS_MENU_TYPE:
			this->status_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, FPSArrayGetAverage(&in_fps), FPSArrayGetAverage(&poll_fps), FPSArrayGetAverage(&draw_fps), this->capture_status);
			break;
		case LICENSES_MENU_TYPE:
			this->license_menu->prepare(menu_scaling_factor, view_size_x, view_size_y);
			break;
		case SCALING_RATIO_MENU_TYPE:
			this->scaling_ratio_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, &this->loaded_info, this->display_data->do_ratio_cycling);
			break;
		case ISN_MENU_TYPE:
			this->is_nitro_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->capture_status);
			break;
		case PARTNER_CTR_MENU_TYPE:
			this->partner_ctr_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->capture_status);
			break;
		case VIDEO_EFFECTS_MENU_TYPE:
			this->video_effects_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, &this->loaded_info);
			break;
		case INPUT_MENU_TYPE:
			this->input_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, &this->shared_data->input_data);
			break;
		case AUDIO_DEVICE_MENU_TYPE:
			this->audio_device_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->audio_data->get_audio_output_device_data());
			break;
		case SEPARATOR_MENU_TYPE:
			this->separator_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, &this->loaded_info);
			break;
		case COLOR_CORRECTION_MENU_TYPE:
			this->color_correction_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->loaded_info.top_color_correction);
			break;
		case MAIN_3D_MENU_TYPE:
			this->main_3d_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, &this->loaded_info, this->display_data, this->capture_status);
			break;
		case SECOND_SCREEN_RELATIVE_POS_MENU_TYPE:
			this->second_screen_3d_relpos_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, &this->loaded_info);
			break;
		case USB_CONFLICT_RESOLUTION_MENU_TYPE:
			this->usb_conflict_resolution_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->capture_status);
			break;
		case OPTIMIZE_3DS_MENU_TYPE:
			this->optimize_3ds_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->capture_status);
			break;
		case OPTIMIZE_SERIAL_KEY_ADD_MENU_TYPE:
			this->optimize_serial_key_add_menu->prepare(menu_scaling_factor, view_size_x, view_size_y);
			break;
		case OPTIMIZE_OLD_FW_CONFIG_MENU:
			this->optimize_old_fw_config_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->capture_status);
			break;
		case OPTIMIZE_3DS_DOWNGRADEV2_MENU_TYPE:
			this->optimize_3ds_downgradev2_menu->prepare(menu_scaling_factor, view_size_x, view_size_y);
			break;
		case OUTPUT_FRAMERATE_MENU_TYPE:
			this->output_framerate_menu->prepare(menu_scaling_factor, view_size_x, view_size_y, this->display_data);
			break;
		default:
			break;
	}
}

void WindowScreen::execute_menu_draws() {
	float menu_scaling_factor = (float)this->loaded_info.menu_scaling_factor;
	if(this->mirror_menu) {
		this->draw_mirror_menu(1.0f);
		return;
	}
	if((this->loaded_menu != DEFAULT_MENU_TYPE) && (this->loaded_menu_ptr != NULL))
		this->loaded_menu_ptr->draw(menu_scaling_factor, this->m_win);
}
