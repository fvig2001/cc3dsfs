#include "InputRedirectionMenu.hpp"

#define NUM_TOTAL_MENU_OPTIONS (sizeof(pollable_options)/sizeof(pollable_options[0]))

struct InputRedirectionMenuOptionInfo {
	const std::string base_name;
	const std::string false_name;
	const bool is_selectable;
	const InputRedirectionMenuOutAction out_action;
	const bool is_inc;
	const std::string dec_str;
	const std::string inc_str;
	const InputRedirectionMenuOutAction inc_out_action;
};

// Shows the action that will happen when selected, like the other on/off options do
// (base_name is used while it is on, false_name while it is off).
static const InputRedirectionMenuOptionInfo toggle_enabled_option = {
.base_name = "Disable Input Redirection", .false_name = "Enable Input Redirection", .is_selectable = true,
.out_action = IR_MENU_TOGGLE_ENABLED,
.is_inc = false, .dec_str = "", .inc_str = "", .inc_out_action = IR_MENU_NO_ACTION};

// The current address is appended to this name when drawing it
static const InputRedirectionMenuOptionInfo ip_address_option = {
.base_name = "IP Address", .false_name = "", .is_selectable = true,
.out_action = IR_MENU_IP_ADDRESS,
.is_inc = false, .dec_str = "", .inc_str = "", .inc_out_action = IR_MENU_NO_ACTION};

static const InputRedirectionMenuOptionInfo serial_home_option = {
.base_name = "Disable Serial Home Button", .false_name = "Enable Serial Home Button", .is_selectable = true,
.out_action = IR_MENU_SERIAL_HOME,
.is_inc = false, .dec_str = "", .inc_str = "", .inc_out_action = IR_MENU_NO_ACTION};

static const InputRedirectionMenuOptionInfo serial_ds_mode_option = {
.base_name = "Disable Serial DS Mode", .false_name = "Enable Serial DS Mode", .is_selectable = true,
.out_action = IR_MENU_SERIAL_DS_MODE,
.is_inc = false, .dec_str = "", .inc_str = "", .inc_out_action = IR_MENU_NO_ACTION};

static const InputRedirectionMenuOptionInfo remap_option = {
.base_name = "Button Remap (Android)", .false_name = "", .is_selectable = true,
.out_action = IR_MENU_REMAP,
.is_inc = false, .dec_str = "", .inc_str = "", .inc_out_action = IR_MENU_NO_ACTION};

static const InputRedirectionMenuOptionInfo touch_keys_option = {
.base_name = "Touch Keys (L3/R3)", .false_name = "", .is_selectable = true,
.out_action = IR_MENU_TOUCH_KEYS,
.is_inc = false, .dec_str = "", .inc_str = "", .inc_out_action = IR_MENU_NO_ACTION};

// Speed of the virtual mouse cursor (widths of the bottom screen per second at full tilt of the right stick)
static const InputRedirectionMenuOptionInfo mouse_speed_option = {
.base_name = "Virtual Mouse Speed", .false_name = "", .is_selectable = true,
.out_action = IR_MENU_MOUSE_SPEED_DEC,
.is_inc = true, .dec_str = "-", .inc_str = "+", .inc_out_action = IR_MENU_MOUSE_SPEED_INC};

// Right click of the virtual mouse (L3)
static const InputRedirectionMenuOptionInfo mouse_right_click_option = {
.base_name = "Disable Virtual Mouse Right Click", .false_name = "Enable Virtual Mouse Right Click", .is_selectable = true,
.out_action = IR_MENU_MOUSE_RIGHT_CLICK,
.is_inc = false, .dec_str = "", .inc_str = "", .inc_out_action = IR_MENU_NO_ACTION};

// Bottom screen mirror: sends the picture of the bottom screen to a second 3DS (the "slave"). There is no switch here: it is
// on while that 3DS is connected, and the input redirection of this program pauses meanwhile.
// The address of the slave 3DS is appended to this name when drawing it
static const InputRedirectionMenuOptionInfo mirror_ip_option = {
.base_name = "3DS Slave IP Address", .false_name = "", .is_selectable = true,
.out_action = IR_MENU_MIRROR_IP,
.is_inc = false, .dec_str = "", .inc_str = "", .inc_out_action = IR_MENU_NO_ACTION};

// The first 3DS that connects while there is no slave becomes the slave: its address is written to the setting above
static const InputRedirectionMenuOptionInfo mirror_auto_ip_option = {
.base_name = "Disable Auto Slave IP", .false_name = "Enable Auto Slave IP", .is_selectable = true,
.out_action = IR_MENU_MIRROR_AUTO_IP,
.is_inc = false, .dec_str = "", .inc_str = "", .inc_out_action = IR_MENU_NO_ACTION};

// Milliseconds between two pictures (1 to 5000)
static const InputRedirectionMenuOptionInfo mirror_interval_option = {
.base_name = "Sending Time", .false_name = "", .is_selectable = true,
.out_action = IR_MENU_MIRROR_INTERVAL_DEC,
.is_inc = true, .dec_str = "-", .inc_str = "+", .inc_out_action = IR_MENU_MIRROR_INTERVAL_INC};

// Audio output for the microphone of the Android client
static const InputRedirectionMenuOptionInfo mic_device_option = {
.base_name = "Mic Output", .false_name = "", .is_selectable = true,
.out_action = IR_MENU_MIC_DEVICE_DEC,
.is_inc = true, .dec_str = "<", .inc_str = ">", .inc_out_action = IR_MENU_MIC_DEVICE_INC};

static const InputRedirectionMenuOptionInfo mic_gain_option = {
.base_name = "Mic Gain (dB)", .false_name = "", .is_selectable = true,
.out_action = IR_MENU_MIC_GAIN_DEC,
.is_inc = true, .dec_str = "-", .inc_str = "+", .inc_out_action = IR_MENU_MIC_GAIN_INC};

// Which controller axis (and direction) feeds each 3DS motion axis
#define AXIS_OPTION(var, label, n) static const InputRedirectionMenuOptionInfo var = { \
.base_name = label, .false_name = "", .is_selectable = true, \
.out_action = (InputRedirectionMenuOutAction)(IR_MENU_AXIS_FIRST + 2 * n), \
.is_inc = true, .dec_str = "<", .inc_str = ">", .inc_out_action = (InputRedirectionMenuOutAction)(IR_MENU_AXIS_FIRST + 2 * n + 1)};
AXIS_OPTION(axis_option_0, "Accel X", 0)
AXIS_OPTION(axis_option_1, "Accel Y", 1)
AXIS_OPTION(axis_option_2, "Accel Z", 2)
AXIS_OPTION(axis_option_3, "Gyro X (Roll)", 3)
AXIS_OPTION(axis_option_4, "Gyro Y (Pitch)", 4)
AXIS_OPTION(axis_option_5, "Gyro Z (Yaw)", 5)

static const InputRedirectionMenuOptionInfo* pollable_options[] = {
&toggle_enabled_option,
&ip_address_option,
&serial_home_option,
&serial_ds_mode_option,
&remap_option,
&touch_keys_option,
&mouse_speed_option,
&mouse_right_click_option,
&mirror_ip_option,
&mirror_auto_ip_option,
&mirror_interval_option,
&mic_device_option,
&mic_gain_option,
&axis_option_0,
&axis_option_1,
&axis_option_2,
&axis_option_3,
&axis_option_4,
&axis_option_5,
};

InputRedirectionMenu::InputRedirectionMenu(TextRectanglePool* text_rectangle_pool) : OptionSelectionMenu(){
	this->options_indexes = new int[NUM_TOTAL_MENU_OPTIONS];
	this->initialize(text_rectangle_pool);
	this->num_enabled_options = 0;
}

InputRedirectionMenu::~InputRedirectionMenu() {
	delete []this->options_indexes;
}

void InputRedirectionMenu::class_setup() {
	this->num_options_per_screen = 5;
	this->min_elements_text_scaling_factor = num_options_per_screen + 2;
	this->width_factor_menu = 16;
	this->width_divisor_menu = 9;
	this->base_height_factor_menu = 12;
	this->base_height_divisor_menu = 6;
	this->min_text_size = 0.3f;
	this->max_width_slack = 1.1f;
	this->menu_color = sf::Color(30, 30, 60, 192);
	this->title = "Input Redirection";
	this->show_back_x = true;
	this->show_x = false;
	this->show_title = true;
}

void InputRedirectionMenu::insert_data(bool show_remap) {
	this->num_enabled_options = 0;
	for(size_t i = 0; i < NUM_TOTAL_MENU_OPTIONS; i++) {
		if(((pollable_options[i] == &remap_option) || (pollable_options[i] == &touch_keys_option)) && (!show_remap))
			continue;
		this->options_indexes[this->num_enabled_options] = (int)i;
		this->num_enabled_options++;
	}
	this->prepare_options();
}

void InputRedirectionMenu::reset_output_option() {
	this->selected_index = InputRedirectionMenuOutAction::IR_MENU_NO_ACTION;
}

void InputRedirectionMenu::set_output_option(int index, int action) {
	if(index == BACK_X_OUTPUT_OPTION)
		this->selected_index = IR_MENU_BACK;
	else if((action == INC_ACTION) && this->is_option_inc_dec(index))
		this->selected_index = pollable_options[this->options_indexes[index]]->inc_out_action;
	else
		this->selected_index = pollable_options[this->options_indexes[index]]->out_action;
}

bool InputRedirectionMenu::is_option_selectable(int index, int action) {
	return pollable_options[this->options_indexes[index]]->is_selectable;
}

size_t InputRedirectionMenu::get_num_options() {
	return this->num_enabled_options;
}

bool InputRedirectionMenu::is_option_inc_dec(int index) {
	return pollable_options[this->options_indexes[index]]->is_inc;
}

std::string InputRedirectionMenu::get_string_option(int index, int action) {
	if((action == INC_ACTION) && this->is_option_inc_dec(index))
		return pollable_options[this->options_indexes[index]]->inc_str;
	if((action == DEC_ACTION) && this->is_option_inc_dec(index))
		return pollable_options[this->options_indexes[index]]->dec_str;
	if(action == FALSE_ACTION)
		return pollable_options[this->options_indexes[index]]->false_name;
	return pollable_options[this->options_indexes[index]]->base_name;
}

void InputRedirectionMenu::prepare(float menu_scaling_factor, int view_size_x, int view_size_y, bool enabled, const std::string &ip, float mouse_speed, bool mouse_right_click, const std::string &mirror_ip, bool mirror_auto_ip, int mirror_interval_ms, const std::string &mic_device, const ir::AxisMap &accel_map, const ir::AxisMap &gyro_map, bool serial_home, bool serial_ds_mode, int mic_gain_db) {
	int num_pages = this->get_num_pages();
	if(this->future_data.page >= num_pages)
		this->future_data.page = num_pages - 1;
	int start = this->future_data.page * this->num_options_per_screen;
	for(int i = 0; i < this->num_options_per_screen + 1; i++) {
		int index = (i * this->single_option_multiplier) + this->elements_start_id;
		if(!this->future_enabled_labels[index])
			continue;
		int real_index = start + i;
		int option_index = this->options_indexes[real_index];
		switch(pollable_options[option_index]->out_action) {
			case IR_MENU_TOGGLE_ENABLED:
				this->labels[index]->setText(this->setTextOptionBool(real_index, enabled));
				break;
			case IR_MENU_IP_ADDRESS:
				this->labels[index]->setText(this->setTextOptionString(real_index, ip.empty() ? "Not set" : ip));
				break;
			case IR_MENU_SERIAL_HOME:
				this->labels[index]->setText(this->setTextOptionBool(real_index, serial_home));
				break;
			case IR_MENU_SERIAL_DS_MODE:
				this->labels[index]->setText(this->setTextOptionBool(real_index, serial_ds_mode));
				break;
			case IR_MENU_MOUSE_SPEED_DEC:
				this->labels[index]->setText(this->setTextOptionFloat(real_index, mouse_speed, 2));
				break;
			case IR_MENU_MOUSE_RIGHT_CLICK:
				this->labels[index]->setText(this->setTextOptionBool(real_index, mouse_right_click));
				break;
			case IR_MENU_MIRROR_IP:
				this->labels[index]->setText(this->setTextOptionString(real_index, mirror_ip.empty() ? "Not set" : mirror_ip));
				break;
			case IR_MENU_MIRROR_AUTO_IP:
				this->labels[index]->setText(this->setTextOptionBool(real_index, mirror_auto_ip));
				break;
			case IR_MENU_MIRROR_INTERVAL_DEC:
				this->labels[index]->setText(this->setTextOptionInt(real_index, mirror_interval_ms));
				break;
			case IR_MENU_MIC_GAIN_DEC:
				this->labels[index]->setText(this->setTextOptionInt(real_index, mic_gain_db));
				break;
			case IR_MENU_MIC_DEVICE_DEC: {
				std::string shown = mic_device.empty() ? "System Default" : mic_device;
				if(shown.size() > 28)
					shown = shown.substr(0, 26) + "..";
				this->labels[index]->setText(this->setTextOptionString(real_index, shown));
				break;
			}
			case IR_MENU_REMAP:
			case IR_MENU_TOUCH_KEYS:
				this->labels[index]->setText(this->get_string_option(real_index, DEFAULT_ACTION));
				break;
			default: {
				const int axis = (pollable_options[option_index]->out_action - IR_MENU_AXIS_FIRST) / 2;
				if((pollable_options[option_index]->out_action < IR_MENU_AXIS_FIRST) || (axis >= 6))
					break;
				const ir::AxisMap &map = (axis < 3) ? accel_map : gyro_map;
				const std::string value = std::string(map.sign[axis % 3] < 0 ? "-" : "+") + (char)('X' + map.src[axis % 3]);
				this->labels[index]->setText(this->setTextOptionString(real_index, value));
				break;
			}
		}
	}

	this->base_prepare(menu_scaling_factor, view_size_x, view_size_y);
}
