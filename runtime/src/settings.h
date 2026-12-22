#pragma once
// User settings: ssx.ini (key = value) in the working directory, overridden by CLI flags.
#include <map>
#include <string>

struct Settings {
	int fps = 30;              // 30 = original pacing, 60 / 120 = raised game rate (time-based engine)
	int width = 960;           // window size (output resolution)
	int height = 544;
	int renderScale = 0;
	std::string renderer = "gl";   // gl (GPU) or software       // internal resolution = 480x272 * scale; 0 = match the window height
	bool fullscreen = false;   // borderless desktop fullscreen, or exclusive with refresh > 0
	int refresh = 0;           // exclusive fullscreen at resolution @ refresh Hz; 0 = keep the desktop mode
	bool linear = true;        // scaling filter: linear (smooth) or nearest (sharp pixels)
	std::string upscaler = "off";  // off (standard filter) or fsr1 (AMD EASU + RCAS, OpenGL only)
	double fsrSharpness = 0.5; // RCAS sharpening reduction in stops (0 = maximum, 2 = quarter strength)
	bool vsync = false;        // host vsync on present
	int deadzone = 8000;       // gamepad stick deadzone (0..32767)
	bool rightStickAsDpad = false;
	std::string padMapping;    // optional SDL_GameControllerDB line
	std::string isoPath;       // UMD image (ssx.ini 'iso'; --iso on the command line)
	// Input bindings: "key_cross" -> "Z" (SDL scancode names), "pad_cross" -> "a" (SDL
	// game controller button names, plus lefttrigger/righttrigger). Comma = several.
	std::map<std::string, std::string> bindings;
};

extern Settings g_settings;
int settings_render_scale();   // resolved scale (1..6)
void settings_load(const char *path);
// Returns false on an unknown option; i is advanced past consumed arguments.
bool settings_parse_arg(int argc, char **argv, int &i);
const char *settings_usage();
