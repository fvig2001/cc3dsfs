#ifndef __REMAPUI_HPP
#define __REMAPUI_HPP

// What the button reassignment screen shows and what a click does, without any drawing.
// Positions are fractions (0 to 1) of the bottom screen.

#include "Remap.hpp"
#include <cctype>
#include <vector>

namespace ir {

struct UiButton {
	std::string label;
	float x, y, w, h;
	int id; // UI_LABEL: text only
};

class RemapUI {
public:
	enum Page { PAGE_MAIN, PAGE_KEYBOARD, PAGE_LOAD, PAGE_DELETE, PAGE_CONFIRM };
	enum Id { UI_LABEL = -1, UI_BACK = 0, UI_SAVE, UI_LOAD, UI_DELETE, UI_RESET, UI_SHIFT, UI_SPACE, UI_ERASE, UI_OK,
		UI_PREV, UI_NEXT, UI_YES, UI_CLEAR_L3, UI_CLEAR_R3, UI_DEC = 100, UI_INC = 120, UI_NAME = 200, UI_KEY = 1000 };
	enum Result { NOTHING, CHANGED, CLOSE };
	static constexpr size_t MAX_NAME = 20;
	static constexpr int PER_PAGE = 5;

	void open(const RemapTable &current, const std::string &profiles_path) {
		this->table = current;
		this->touch = false;
		this->start(profiles_path);
	}
	// The same screen for the L3/R3 touch keys
	void open_touch(const TouchSet &current, const std::string &profiles_path) {
		this->keys = current;
		this->touch = true;
		this->start(profiles_path);
	}
	bool is_touch() const { return this->touch; }
	const TouchSet &get_touch() const { return this->keys; }
private:
	void start(const std::string &profiles_path) {
		this->profiles = RemapProfiles(profiles_path);
		this->page = PAGE_MAIN;
		this->message.clear();
	}
public:
	const RemapTable &get_table() const { return this->table; }
	Page get_page() const { return this->page; }

	std::vector<UiButton> buttons() const {
		std::vector<UiButton> out;
		auto add = [&](const std::string &label, float x, float y, float w, float h, int id) { out.push_back({label, x, y, w, h, id}); };
		const float row = 1.0f / 8;
		if(this->page == PAGE_MAIN) {
			add(!this->message.empty() ? this->message : (this->touch ? "Touch Keys" : "Button Remap"), 0, 0, 1, row, UI_LABEL);
			for(int i = 0; this->touch && (i < 2); i++) {
				const float y = row * (i * 3 + 1);
				std::string what = "Not set";
				if(this->keys.set[i])
					what = (this->keys.dir[i] ? "Slide " + dir_name(this->keys.dir[i]) : std::string("Tap")) + " at " + std::to_string(this->keys.x[i]) + ", " + std::to_string(this->keys.y[i]);
				add(std::string(i ? "R3: " : "L3: ") + what, 0, y, 1, row, UI_LABEL);
				add(i ? "Clear R3" : "Clear L3", 0.3f, y + row, 0.4f, row, i ? UI_CLEAR_R3 : UI_CLEAR_L3);
			}
			for(int i = 0; (!this->touch) && (i < REMAP_SOURCES); i++) {
				const float y = row * (i + 1);
				add(remap_source_name(i), 0, y, 0.38f, row, UI_LABEL);
				add("<", 0.38f, y, 0.12f, row, UI_DEC + i);
				add(remap_target_name(this->table[i]), 0.50f, y, 0.38f, row, UI_LABEL);
				add(">", 0.88f, y, 0.12f, row, UI_INC + i);
			}
			const char *names[5] = {"Save", "Load", "Delete", "Reset", "Back"};
			const int ids[5] = {UI_SAVE, UI_LOAD, UI_DELETE, UI_RESET, UI_BACK};
			for(int i = 0; i < 5; i++)
				add(names[i], 0.2f * i, row * 7, 0.2f, row, ids[i]);
		}
		else if(this->page == PAGE_KEYBOARD) {
			add("Profile name", 0, 0, 1, row, UI_LABEL);
			add(this->name + "_", 0, row, 1, row, UI_LABEL);
			const char *rows[4] = {"1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm_.()"};
			for(int r = 0; r < 4; r++) {
				const std::string keys = rows[r];
				const float w = 1.0f / keys.size();
				for(size_t i = 0; i < keys.size(); i++) {
					const char c = this->shift ? (char)std::toupper((unsigned char)keys[i]) : keys[i];
					add(std::string(1, c), w * i, row * (r + 2), w, row, UI_KEY + (unsigned char)c);
				}
			}
			add("Shift", 0, row * 6, 0.25f, row, UI_SHIFT);
			add("Space", 0.25f, row * 6, 0.5f, row, UI_SPACE);
			add("Erase", 0.75f, row * 6, 0.25f, row, UI_ERASE);
			add("Cancel", 0, row * 7, 0.5f, row, UI_BACK);
			add("Save", 0.5f, row * 7, 0.5f, row, UI_OK);
		}
		else if(this->page == PAGE_CONFIRM) {
			add((this->deleting ? "Delete " : "Overwrite ") + this->name + "?", 0, row * 2, 1, row, UI_LABEL);
			add("Yes", 0.1f, row * 4, 0.35f, row * 1.5f, UI_YES);
			add("No", 0.55f, row * 4, 0.35f, row * 1.5f, UI_BACK);
		}
		else {
			add(this->page == PAGE_LOAD ? "Load profile" : "Delete profile", 0, 0, 1, row, UI_LABEL);
			const auto all = this->profiles.load();
			if(all.empty())
				add("No saved profiles", 0, row * 3, 1, row, UI_LABEL);
			int index = 0;
			for(const auto &entry : all) {
				const int slot = index - this->list_page * PER_PAGE;
				if((slot >= 0) && (slot < PER_PAGE))
					add(entry.first, 0.05f, row * (slot + 1), 0.9f, row, UI_NAME + slot);
				index++;
			}
			if(this->list_page > 0)
				add("< Prev", 0, row * 7, 0.33f, row, UI_PREV);
			add("Back", 0.33f, row * 7, 0.34f, row, UI_BACK);
			if((this->list_page + 1) * PER_PAGE < (int)all.size())
				add("Next >", 0.67f, row * 7, 0.33f, row, UI_NEXT);
		}
		return out;
	}

	// x, y: fractions of the bottom screen
	Result click_at(float x, float y) {
		for(const UiButton &b : this->buttons())
			if((b.id != UI_LABEL) && (x >= b.x) && (x < b.x + b.w) && (y >= b.y) && (y < b.y + b.h))
				return this->click(b.id);
		return NOTHING;
	}

	Result click(int id) {
		if(this->page == PAGE_MAIN) {
			this->message.clear();
			for(int i = 0; i < REMAP_SOURCES; i++) {
				if((id == UI_DEC + i) || (id == UI_INC + i)) {
					const int step = (id == UI_INC + i) ? 1 : REMAP_TARGETS - 1;
					this->table[i] = (uint8_t)((this->table[i] + step) % REMAP_TARGETS);
					return CHANGED;
				}
			}
			if(id == UI_SAVE) {
				this->page = PAGE_KEYBOARD;
				this->name.clear();
				this->shift = false;
			}
			if((id == UI_LOAD) || (id == UI_DELETE)) {
				this->page = (id == UI_LOAD) ? PAGE_LOAD : PAGE_DELETE;
				this->list_page = 0;
			}
			if(this->touch && ((id == UI_CLEAR_L3) || (id == UI_CLEAR_R3))) {
				this->keys.set[id - UI_CLEAR_L3] = false;
				return CHANGED;
			}
			if(id == UI_RESET) {
				this->table = RemapTable{};
				this->keys = TouchSet{};
				return CHANGED;
			}
			return (id == UI_BACK) ? CLOSE : NOTHING;
		}
		if(this->page == PAGE_KEYBOARD) {
			if((id >= UI_KEY) && (this->name.size() < MAX_NAME))
				this->name += (char)(id - UI_KEY);
			if((id == UI_SPACE) && (this->name.size() < MAX_NAME) && (!this->name.empty()))
				this->name += ' ';
			if((id == UI_ERASE) && (!this->name.empty()))
				this->name.pop_back();
			if(id == UI_SHIFT)
				this->shift = !this->shift;
			if(id == UI_BACK)
				this->page = PAGE_MAIN;
			if((id == UI_OK) && (!this->name.empty())) {
				this->deleting = false;
				if(this->profiles.load().count(this->name))
					this->page = PAGE_CONFIRM;
				else
					this->save();
			}
			return NOTHING;
		}
		if(this->page == PAGE_CONFIRM) {
			if(id == UI_YES) {
				if(this->deleting) {
					this->message = this->profiles.remove(this->name) ? "Deleted " + this->name : "Delete failed";
					this->page = PAGE_MAIN;
				}
				else
					this->save();
			}
			if(id == UI_BACK)
				this->page = this->deleting ? PAGE_DELETE : PAGE_KEYBOARD;
			return NOTHING;
		}
		if(id == UI_BACK)
			this->page = PAGE_MAIN;
		if((id == UI_PREV) && (this->list_page > 0))
			this->list_page--;
		if(id == UI_NEXT)
			this->list_page++;
		if((id >= UI_NAME) && (id < UI_NAME + PER_PAGE)) {
			const auto all = this->profiles.load();
			int index = this->list_page * PER_PAGE + (id - UI_NAME);
			for(const auto &entry : all) {
				if(index-- != 0)
					continue;
				this->name = entry.first;
				if(this->page == PAGE_DELETE) {
					this->deleting = true;
					this->page = PAGE_CONFIRM;
					return NOTHING;
				}
				const bool good = this->touch ? parse_touch(entry.second, this->keys) : parse_remap(entry.second, this->table);
				this->message = (good ? "Loaded " : "Bad profile ") + entry.first;
				this->page = PAGE_MAIN;
				return good ? CHANGED : NOTHING;
			}
		}
		return NOTHING;
	}

private:
	void save() {
		this->message = this->profiles.save(this->name, this->touch ? format_touch(this->keys) : format_remap(this->table)) ? "Saved " + this->name : "Save failed";
		this->page = PAGE_MAIN;
	}
	RemapTable table{};
	TouchSet keys;
	bool touch = false;
	RemapProfiles profiles;
	Page page = PAGE_MAIN;
	std::string name, message;
	bool shift = false, deleting = false;
	int list_page = 0;
};

}

#endif
