#include "STDInclude.hpp"
#include "Controller/Engine/Key.hpp"
#include "Controller/Engine/Engine.hpp"
#include "Components/Modules/Command.hpp"
#include "Components/Modules/UIFeeder.hpp"

#include <iostream>

namespace
{
	using Controller::Button;
	using Controller::CanonicalSample;
	using Controller::Mapping::EngineKey;
	unsigned int now = 1000;
	int catcher = Game::KEYCATCH_UI;
	int waiting = 0;
	int stanceNotifies = 0;
	Game::PlayerKeyState keyState{};
	Game::AimAssistGlobals aimState{};
	Game::UiContext ui{};
	struct Event { int key; int down; };
	std::vector<Event> events;
	std::vector<int> bindings;
	std::vector<int> notifies;

	void Require(bool value, const char* message)
	{
		if (!value) throw std::runtime_error(message);
	}

	int Binding(const char* name)
	{
		if (std::strcmp(name, "+stance") == 0) return 13;
		if (std::strcmp(name, "+breath_sprint") == 0) return 15;
		if (std::strcmp(name, "+sprint") == 0) return 17;
		if (std::strcmp(name, "togglecrouch") == 0) return 20;
		if (std::strcmp(name, "+actionslot 4") == 0) return 21;
		if (std::strcmp(name, "+attack") == 0) return 23;
		if (std::strcmp(name, "+usereload") == 0) return 25;
		if (std::strcmp(name, "+activate") == 0) return 27;
		if (std::strcmp(name, "+reload") == 0) return 29;
		if (std::strcmp(name, "+speed_throw") == 0) return 31;
		if (std::strcmp(name, "+toggleads_throw") == 0) return 33;
		if (std::strcmp(name, "+forward") == 0) return 35;
		if (std::strcmp(name, "+back") == 0) return 37;
		if (std::strcmp(name, "+moveleft") == 0) return 39;
		if (std::strcmp(name, "+moveright") == 0) return 41;
		return 0;
	}

	struct Sink final : Controller::DiagnosticSink
	{
		void Consume(const Controller::Diagnostic&) override {}
	};

	struct Fixture
	{
		Sink sink;
		Controller::Context context{sink};
		Controller::Engine::Dvars dvars;
		Controller::Engine::KeyDispatcher keys{context, dvars};
		Fixture()
		{
			now = 1000;
			catcher = Game::KEYCATCH_UI;
			waiting = stanceNotifies = 0;
			keyState = {};
			ui = {};
			events.clear();
			bindings.clear();
			notifies.clear();
		}
		void ButtonEvent(Button button, bool down)
		{
			CanonicalSample sample{};
			sample.buttons.Set(button, down);
			keys.Dispatch(sample);
		}
		void Stick(float x, float y)
		{
			CanonicalSample sample{};
			sample.sticks[static_cast<std::size_t>(Controller::Stick::Left)].calibrated = {x, y};
			keys.Dispatch(sample);
		}
	};
}

namespace Game
{
	PlayerKeyState* playerKeys = &keyState;
	AimAssistGlobals* aaGlobArray = &aimState;
	UiContext* uiContext = &ui;
	int* g_waitingForKey = &waiting;
	Sys_Milliseconds_t Sys_Milliseconds = [] { return static_cast<int>(now); };
	Key_IsCatcherActive_t Key_IsCatcherActive = [](int, int mask) { return (catcher & mask) != 0; };
	UI_GetActiveMenu_t UI_GetActiveMenu = [](int) { return 0; };
	UI_KeyEvent_t UI_KeyEvent = [](int, int key, int down) { events.push_back({key, down}); };
	Scoreboard_HandleInput_t Scoreboard_HandleInput = [](int, int key) { events.push_back({key, 1}); return true; };
	Key_GetBindingForCmd_t Key_GetBindingForCmd = Binding;
	Item_GetListBoxDef_t Item_GetListBoxDef = [](itemDef_s* item) { return item->typeData.listBox; };
	Dvar_SetBool_t Dvar_SetBool = [](const dvar_t* dvar, bool value) { const_cast<dvar_t*>(dvar)->current.enabled = value; };
}

namespace Controller::Engine
{
	int SnapPing(int) noexcept { return 0; }
	bool IsSprintButtonUpRequired(int) noexcept { return false; }
	void NotifyBinding(int, int binding)
	{
		if (binding == 20) ++stanceNotifies;
		notifies.push_back(binding);
	}
}

namespace Components
{
	void Command::ExecBinding(int, int binding, int) { bindings.push_back(binding); }
	int UIFeeder::FeederCount(int, float) { return 3; }
}

int main()
{
	try
	{
		{
			Fixture f;
			f.Stick(0.0f, 1.0f);
			Require(events.size() == 1 && events.back().key == Game::K_UPARROW, "stick press must navigate immediately");
			now += 419; f.keys.Tick();
			Require(events.size() == 1, "stick hold repeated before its initial delay");
			now += 1; f.keys.Tick();
			Require(events.size() == 2, "unchanged XInput stick packets must keep repeating at the deadline");
			now += 210; f.keys.Tick();
			Require(events.size() == 3, "unchanged stick stopped repeating");
			f.Stick(0.0f, -1.0f);
			Require(keyState.keys[static_cast<int>(EngineKey::ApadUp)].down == 0
				&& keyState.keys[static_cast<int>(EngineKey::ApadDown)].down == 1, "crossing center left the old direction held");
			Require(events[3].key == Game::K_UPARROW && events[3].down == 0
				&& events[4].key == Game::K_DOWNARROW && events[4].down == 1, "direction reversal must release before pressing");
			f.Stick(0.0f, 0.0f);
			Require(keyState.anyKeyDown == 0, "neutral stick left a navigation key down");
		}
		{
			Fixture f;
			f.Stick(1.0f, 1.0f);
			Require(events.size() == 1 && events[0].key == Game::K_UPARROW, "diagonal menu input must choose one direction");
		}
		{
			Fixture f;
			f.ButtonEvent(Button::DpadDown, true);
			now += 420; f.keys.Tick();
			Require(events.size() == 2, "D-pad repeat deadline was reset while held");
			f.ButtonEvent(Button::DpadDown, false);
			Require(events.back().down == 0, "D-pad release must reach the UI immediately");
		}
		{
			Fixture f;
			f.ButtonEvent(Button::Start, true);
			Require(events.size() == 1 && events[0].key == Game::K_ESCAPE, "pause button must back out, not activate a menu item");
			f.ButtonEvent(Button::Start, false);
			f.ButtonEvent(Button::L1, true);
			Require(events.back().key == Game::K_PGUP, "left shoulder must page upward");
			f.ButtonEvent(Button::L1, false);
			f.ButtonEvent(Button::R1, true);
			Require(events.back().key == Game::K_PGDN, "right shoulder must page downward");
		}
		{
			Fixture f;
			Game::menuDef_t title{};
			title.window.name = "main_text";
			title.window.dynamicFlags[0] = Game::WINDOW_DYNAMIC_VISIBLE;
			ui.menuStack[0] = &title; ui.openMenuCount = 1;
			f.ButtonEvent(Button::Start, true);
			Require(events.back().key == Game::K_ENTER, "start must still activate the title screen");
			f.ButtonEvent(Button::Start, false);
			Game::ItemKeyHandler shortcut{};
			shortcut.key = static_cast<int>(EngineKey::ButtonX);
			title.onKey = &shortcut;
			f.ButtonEvent(Button::FaceWest, true);
			Require(events.back().key == shortcut.key && events.back().down == 1, "explicit controller menu shortcuts must receive raw keys");
			title.onKey = nullptr;
			catcher = 0;
			f.ButtonEvent(Button::FaceWest, false);
			Require(events.back().key == shortcut.key && events.back().down == 0, "key release lost its route after the menu closed");
		}
		{
			Fixture f;
			Game::listBoxDef_s listBox{};
			Game::itemDef_s list{};
			list.type = Game::ITEM_TYPE_LISTBOX;
			list.typeData.listBox = &listBox;
			Game::itemDef_s* items[] = { &list };
			Game::menuDef_t menu{};
			menu.window.dynamicFlags[0] = Game::WINDOW_DYNAMIC_VISIBLE;
			menu.items = items;
			menu.itemCount = 1;
			ui.menuStack[0] = &menu; ui.openMenuCount = 1;

			const auto press = [&f](Button button)
			{
				f.ButtonEvent(button, true);
				const int key = events.back().key;
				f.ButtonEvent(button, false);
				Require(events.back().key == key && events.back().down == 0, "leaving a list lost the release of its key");
				return key;
			};

			list.cursorPos[0] = 1;
			Require(press(Button::DpadUp) == Game::K_UPARROW && press(Button::DpadDown) == Game::K_DOWNARROW, "a row inside a list must scroll");
			list.cursorPos[0] = 0;
			Require(press(Button::DpadUp) == Game::K_LEFTARROW && press(Button::DpadDown) == Game::K_DOWNARROW, "up on the first row must leave the list");
			list.cursorPos[0] = 2;
			Require(press(Button::DpadDown) == Game::K_RIGHTARROW && press(Button::DpadUp) == Game::K_UPARROW, "down on the last row must leave the list");

			list.cursorPos[0] = 1;
			f.ButtonEvent(Button::DpadDown, true);
			list.cursorPos[0] = 2;
			now += 420; f.keys.Tick();
			Require(events.back().key == Game::K_DOWNARROW, "holding down must not leave the list");
			f.ButtonEvent(Button::DpadDown, false);

			listBox.notselectable = 1;
			listBox.elementHeight = 10.0f;
			list.window.rect.h = 20.0f;
			list.cursorPos[0] = 0;
			Require(press(Button::DpadUp) == Game::K_LEFTARROW && press(Button::DpadDown) == Game::K_DOWNARROW, "a text list must scroll until its last line shows");
			listBox.startPos[0] = 1;
			Require(press(Button::DpadUp) == Game::K_UPARROW && press(Button::DpadDown) == Game::K_RIGHTARROW, "a fully scrolled text list must be left downwards");
		}
		{
			Fixture f;
			waiting = 1;
			f.ButtonEvent(Button::FaceSouth, true);
			Require(events.back().key == static_cast<int>(EngineKey::ButtonA), "rebind capture must receive the physical controller key");
			waiting = 0;
			f.ButtonEvent(Button::FaceSouth, false);
			Require(events.back().key == static_cast<int>(EngineKey::ButtonA) && events.back().down == 0, "capture changed the release route");
		}
		{
			Fixture f;
			catcher = 0;
			keyState.keys[static_cast<int>(EngineKey::ButtonB)].binding = Binding("+stance");
			f.ButtonEvent(Button::FaceEast, true);
			Require(stanceNotifies == 1 && bindings == std::vector<int>{13}, "stance must notify sliding while still executing native +stance once");
			now += 1000; f.keys.Tick();
			Require(stanceNotifies == 1 && bindings.size() == 1, "holding stance repeated the slide request");
			f.ButtonEvent(Button::FaceEast, false);
			Require(bindings == std::vector<int>({13, 14}), "tap/hold stance must retain its matching native release");
			catcher = Game::KEYCATCH_UI;
			f.ButtonEvent(Button::FaceEast, true);
			Require(stanceNotifies == 1 && events.back().key == Game::K_ESCAPE, "menu back must not request a slide");
		}
		{
			Fixture f;
			catcher = 0;
			keyState.keys[static_cast<int>(EngineKey::ButtonRStick)].binding = Binding("+stance");
			f.ButtonEvent(Button::R3, true);
			Require(stanceNotifies == 1, "tactical and custom layouts must slide from their bound stance button");
			f.keys.NoteOtherInput();
			f.ButtonEvent(Button::R3, false);
			Require(!f.keys.IsInUse(), "a controller release stole keyboard/mouse prompt ownership");
		}
		{
			Fixture f;
			catcher = Game::KEYCATCH_CONSOLE;
			keyState.keys[static_cast<int>(EngineKey::ButtonB)].binding = Binding("+stance");
			f.ButtonEvent(Button::FaceEast, true);
			Require(stanceNotifies == 0 && bindings.empty() && events.empty(), "controller gameplay input leaked through the console");
		}
		{
			Fixture f;
			catcher = 0;
			f.Stick(0.0f, 1.0f);
			f.keys.Tick();
			Require(notifies == std::vector<int>{35}, "pushing the move stick must tell scripts +forward once");
			f.Stick(0.0f, -1.0f);
			Require(notifies.size() == 3 && std::count(notifies.begin(), notifies.end(), 36) == 1
				&& std::count(notifies.begin(), notifies.end(), 37) == 1, "reversing the stick must release +forward and press +back");
			catcher = Game::KEYCATCH_UI;
			f.keys.Tick();
			Require(notifies.back() == 38, "opening a menu must release the movement for scripts");
			catcher = 0;
			f.Stick(1.0f, 0.0f);
			Require(notifies.back() == 41, "the stick must tell scripts +moveright");
			f.keys.ReleaseAll();
			Require(notifies.back() == 42 && notifies.size() == 6, "a lost controller must release the movement for scripts");
			Require(bindings.empty(), "movement notifications must not execute keyboard movement");
		}
		{
			Fixture f;
			catcher = 0;
			Game::dvar_t layout{};
			layout.current.string = "thumbstick_legacy";
			f.dvars.sticksConfig = &layout;
			f.Stick(1.0f, 0.0f);
			Require(notifies.empty(), "a turning stick must not tell scripts to move sideways");
			f.Stick(0.0f, 1.0f);
			Require(notifies == std::vector<int>{35}, "the legacy layout still moves forward on the left stick");
		}
		{
			Fixture f;
			catcher = 0;
			keyState.keys[static_cast<int>(EngineKey::ButtonX)].binding = Binding("+usereload");
			keyState.keys[static_cast<int>(EngineKey::ButtonLShoulder)].binding = Binding("+speed_throw");
			f.ButtonEvent(Button::FaceWest, true);
			f.ButtonEvent(Button::FaceWest, false);
			Require(notifies == std::vector<int>({27, 29, 28, 30}) && bindings == std::vector<int>({25, 26}),
				"use/reload must tell scripts +activate and +reload while executing once");
			notifies.clear();
			f.ButtonEvent(Button::L1, true);
			now += 10; f.keys.Tick();
			f.ButtonEvent(Button::L1, false);
			Require(notifies == std::vector<int>({33, 34}), "aiming must tell scripts +toggleads_throw once per press");
		}
		{
			Fixture f;
			now = 0xFFFFFF00u;
			f.Stick(0.0f, 1.0f);
			now += 420u; f.keys.Tick();
			Require(events.size() == 2, "navigation repeat failed across the millisecond counter wrap");
			f.keys.ReleaseAll();
			Require(keyState.anyKeyDown == 0, "disconnect cleanup left a key held");
		}
		std::cout << "Controller input: held sticks, repeats, reversals, diagonals, menu routes, rebinds, stance/slide, script commands and prompt ownership passed\n";
		return 0;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << '\n';
		return 1;
	}
}
