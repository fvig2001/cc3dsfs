#ifndef __REMAPMENU_HPP
#define __REMAPMENU_HPP

// Draws RemapUI inside the bottom screen of a window and passes it the clicks. Mouse/touch only, so the
// virtual mouse can do everything, including typing, while staying on the bottom screen.

#include <SFML/Graphics.hpp>
#include <chrono>
#include <mutex>

#include "GenericMenu.hpp"
#include "RemapUI.hpp"

class RemapMenu : public GenericMenu {
public:
	explicit RemapMenu(const sf::Font *font) : font(font) {}
	enum Action { ACTION_NONE, ACTION_CHANGED, ACTION_BACK };
	Action selected_action = ACTION_NONE;

	void open(const ir::RemapTable &table, const std::string &profiles_path) {
		std::lock_guard<std::mutex> lock(this->mtx);
		this->ui.open(table, profiles_path);
		this->area = sf::FloatRect({0, 0}, {0, 0});
	}
	void open_touch(const ir::TouchSet &keys, const std::string &profiles_path) {
		std::lock_guard<std::mutex> lock(this->mtx);
		this->ui.open_touch(keys, profiles_path);
		this->area = sf::FloatRect({0, 0}, {0, 0});
	}
	bool is_touch() {
		std::lock_guard<std::mutex> lock(this->mtx);
		return this->ui.is_touch();
	}
	ir::TouchSet get_touch() {
		std::lock_guard<std::mutex> lock(this->mtx);
		return this->ui.get_touch();
	}
	ir::RemapTable get_table() {
		std::lock_guard<std::mutex> lock(this->mtx);
		return this->ui.get_table();
	}
	// Where the bottom screen is, in view coordinates
	void set_area(sf::FloatRect new_area) {
		std::lock_guard<std::mutex> lock(this->mtx);
		this->area = new_area;
	}
	// The press position, already converted to view coordinates
	bool click(sf::Vector2f point) {
		std::lock_guard<std::mutex> lock(this->mtx);
		if((this->area.size.x <= 0) || (this->area.size.y <= 0))
			return false;
		// A held finger repeats its press every 0.2 s: it must count once
		const auto now = std::chrono::steady_clock::now();
		const bool repeat = (point == this->last_point) && (now - this->last_press < std::chrono::milliseconds(250));
		this->last_point = point;
		this->last_press = now;
		if(repeat)
			return false;
		const auto result = this->ui.click_at((point.x - this->area.position.x) / this->area.size.x, (point.y - this->area.position.y) / this->area.size.y);
		if(result == ir::RemapUI::CHANGED)
			this->selected_action = ACTION_CHANGED;
		if(result == ir::RemapUI::CLOSE)
			this->selected_action = ACTION_BACK;
		return result != ir::RemapUI::NOTHING;
	}
	bool poll(SFEvent &) override { return false; } // Clicks arrive through click(), which needs the window's view
	void reset_data(bool) override { this->reset_output_option(); }
	void reset_output_option() override { this->selected_action = ACTION_NONE; }

	void draw(float, sf::RenderTarget &window) override {
		std::lock_guard<std::mutex> lock(this->mtx);
		if((this->area.size.x <= 0) || (this->area.size.y <= 0))
			return;
		sf::RectangleShape background(this->area.size);
		background.setPosition(this->area.position);
		background.setFillColor(sf::Color(30, 30, 60, 235));
		window.draw(background);
		for(const ir::UiButton &b : this->ui.buttons()) {
			const sf::Vector2f pos(this->area.position.x + b.x * this->area.size.x, this->area.position.y + b.y * this->area.size.y);
			const sf::Vector2f size(b.w * this->area.size.x, b.h * this->area.size.y);
			if(b.id != ir::RemapUI::UI_LABEL) {
				sf::RectangleShape box(sf::Vector2f(size.x - 2, size.y - 2));
				box.setPosition(pos + sf::Vector2f(1, 1));
				box.setFillColor(sf::Color(70, 70, 130));
				window.draw(box);
			}
			sf::Text text(*this->font, b.label, (unsigned int)std::max(size.y * 0.55f, 6.0f));
			const sf::FloatRect bounds = text.getLocalBounds();
			// Long names are shrunk to fit their box
			const float scale = std::min(1.0f, (size.x - 4) / std::max(bounds.size.x, 1.0f));
			text.setScale({scale, scale});
			text.setPosition({pos.x + (size.x - bounds.size.x * scale) / 2 - bounds.position.x * scale, pos.y + size.y * 0.18f});
			window.draw(text);
		}
	}

private:
	const sf::Font *font;
	ir::RemapUI ui;
	sf::FloatRect area{{0, 0}, {0, 0}};
	std::mutex mtx;
	sf::Vector2f last_point{-1, -1};
	std::chrono::steady_clock::time_point last_press{};
};

#endif
