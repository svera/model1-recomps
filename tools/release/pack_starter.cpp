#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <cstdio>
#include <string>
#include <vector>

#ifdef __APPLE__
#import <Cocoa/Cocoa.h>
#endif

struct game {
	const char *id;
	const char *name;
	const char *program;
};

#if defined(_WIN32)
static const game games[] = {
	{"vr", "Virtua Racing", "games/vr/VirtuaRacingRefueled.exe"},
	{"swa", "Star Wars Arcade", "games/swa/StarWarsArcade.exe"},
	{"wingwar", "Wing War", "games/wingwar/WingWar.exe"},
};
#elif defined(__APPLE__)
static const game games[] = {
	{"vr", "Virtua Racing", "games/vr/Virtua Racing Refueled.app/Contents/MacOS/Virtua Racing Refueled"},
	{"swa", "Star Wars Arcade", "games/swa/Star Wars Arcade Recomp.app/Contents/MacOS/Star Wars Arcade Recomp"},
	{"wingwar", "Wing War", "games/wingwar/Wing War Recomp.app/Contents/MacOS/Wing War Recomp"},
};
#else
static const game games[] = {
	{"vr", "Virtua Racing", "games/vr/vr"},
	{"swa", "Star Wars Arcade", "games/swa/swa"},
	{"wingwar", "Wing War", "games/wingwar/wingwar"},
};
#endif

static int fail(const std::string &message)
{
	std::fprintf(stderr, "%s\n", message.c_str());
	if (SDL_Init(SDL_INIT_VIDEO))
		SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Model 1 Recomp", message.c_str(), nullptr);
	return 1;
}

int main(int argc, char **argv)
{
	const game *selected = nullptr;
	std::vector<const char *> forwarded;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if (arg.rfind("--game=", 0) == 0) {
			if (selected) return fail("Choose only one game.");
			for (const game &g : games) if (arg.substr(7) == g.id) selected = &g;
			if (!selected) return fail("Unknown game: " + arg.substr(7));
		} else if (arg.rfind("-psn_", 0) != 0) {
			forwarded.push_back(argv[i]);
		}
	}
	if (!selected) {
		if (!SDL_Init(SDL_INIT_VIDEO)) return fail(SDL_GetError());
		int choice = -1;
#ifdef __APPLE__
		@autoreleasepool {
			NSAlert *alert = [[NSAlert alloc] init];
			[alert setMessageText:@"Model 1 Recomp"];
			[alert setInformativeText:@"Choose a game:"];
			[alert addButtonWithTitle:@"Virtua Racing"];
			[alert addButtonWithTitle:@"Star Wars Arcade"];
			[alert addButtonWithTitle:@"Wing War"];
			NSButton *cancel = [alert addButtonWithTitle:@"Cancel"];
			[cancel setKeyEquivalent:@"\033"];
			NSInteger response = [alert runModal];
			[[alert window] close];
			if (response >= NSAlertFirstButtonReturn && response < NSAlertFirstButtonReturn + 3)
				choice = static_cast<int>(response - NSAlertFirstButtonReturn);
			else if (response != NSAlertFirstButtonReturn + 3 && response != NSModalResponseCancel) {
				[alert release];
				return fail("Could not read the game selection.");
			}
			[alert release];
		}
#else
		const SDL_MessageBoxButtonData buttons[] = {
			{SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, -1, "Cancel"},
			{0, 0, "Virtua Racing"}, {0, 1, "Star Wars Arcade"}, {0, 2, "Wing War"},
		};
		const SDL_MessageBoxData dialog = {SDL_MESSAGEBOX_INFORMATION, nullptr, "Model 1 Recomp",
			"Choose a game:", 4, buttons, nullptr};
		if (!SDL_ShowMessageBox(&dialog, &choice)) return fail(SDL_GetError());
#endif
		SDL_QuitSubSystem(SDL_INIT_VIDEO);
		if (choice < 0) return 0;
		if (choice >= 3) return fail("Invalid game selection.");
		selected = &games[choice];
	}
	const char *base = SDL_GetBasePath();
	if (!base) return fail("Cannot find the pack's folder.");
	std::string program = base;
#if defined(__APPLE__)
	program += "../../../";
#endif
	program += selected->program;
	std::vector<const char *> args{program.c_str()};
	args.insert(args.end(), forwarded.begin(), forwarded.end());
	args.push_back(nullptr);
	const std::string working_directory = program.substr(0, program.find_last_of('/'));
	const SDL_PropertiesID properties = SDL_CreateProperties();
	if (!properties) return fail(SDL_GetError());
	if (!SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, args.data()) ||
		!SDL_SetStringProperty(properties, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, working_directory.c_str())) {
		const std::string error = SDL_GetError();
		SDL_DestroyProperties(properties);
		return fail(error);
	}
	SDL_Process *process = SDL_CreateProcessWithProperties(properties);
	const std::string error = process ? "" : SDL_GetError();
	SDL_DestroyProperties(properties);
	if (!process) return fail("Cannot start " + std::string(selected->name) + ": " + error);
	int exit_code = 1;
	const bool waited = SDL_WaitProcess(process, true, &exit_code);
	if (!waited) {
		const std::string error = SDL_GetError();
		SDL_DestroyProcess(process);
		return fail("Cannot wait for the game: " + error);
	}
	SDL_DestroyProcess(process);
	SDL_Quit();
	return exit_code;
}
