#ifndef __INPUTREDIRECTIONMENU_HPP
#define __INPUTREDIRECTIONMENU_HPP

#include "OptionSelectionMenu.hpp"
#include <chrono>
#include <string>

#include "TextRectangle.hpp"
#include "sfml_gfx_structs.hpp"
#include "display_structs.hpp"
#include "InputRedirection.hpp"

enum InputRedirectionMenuOutAction{
	IR_MENU_NO_ACTION,
	IR_MENU_BACK,
	IR_MENU_TOGGLE_ENABLED,
	IR_MENU_IP_ADDRESS,
	IR_MENU_MOUSE_SPEED_DEC,
	IR_MENU_MOUSE_SPEED_INC,
	IR_MENU_MOUSE_RIGHT_CLICK,
	IR_MENU_MIRROR_IP,
	IR_MENU_MIRROR_AUTO_IP,
	IR_MENU_MIRROR_INTERVAL_DEC,
	IR_MENU_MIRROR_INTERVAL_INC,
	IR_MENU_MIC_DEVICE_DEC,
	IR_MENU_MIC_DEVICE_INC,
	IR_MENU_MIC_GAIN_DEC,
	IR_MENU_MIC_GAIN_INC,
	IR_MENU_SERIAL_HOME,
	IR_MENU_SERIAL_DS_MODE,
	IR_MENU_REMAP,
	IR_MENU_TOUCH_KEYS,
	// One DEC/INC pair per axis, in this order: accel X, Y, Z, gyro X, Y, Z
	IR_MENU_AXIS_FIRST,
	IR_MENU_AXIS_LAST = IR_MENU_AXIS_FIRST + 11,
};

// Main Input Redirection menu: turn it on/off, open the IP address editor and the bottom screen mirror settings.
class InputRedirectionMenu : public OptionSelectionMenu {
public:
	InputRedirectionMenu(TextRectanglePool* text_pool);
	~InputRedirectionMenu();
	void prepare(float scaling_factor, int view_size_x, int view_size_y, bool enabled, const std::string &ip, float mouse_speed, bool mouse_right_click, const std::string &mirror_ip, bool mirror_auto_ip, int mirror_interval_ms, const std::string &mic_device, const ir::AxisMap &accel_map, const ir::AxisMap &gyro_map, bool serial_home, bool serial_ds_mode, int mic_gain_db);
	void insert_data(bool show_remap);
	InputRedirectionMenuOutAction selected_index = InputRedirectionMenuOutAction::IR_MENU_NO_ACTION;
	void reset_output_option();
protected:
	void set_output_option(int index, int action);
	bool is_option_selectable(int index, int action);
	size_t get_num_options();
	std::string get_string_option(int index, int action);
	bool is_option_inc_dec(int index);
	void class_setup();
private:
	int *options_indexes;
	size_t num_enabled_options;
};
#endif
