#include "ENetController.h"
#include "MapHelper.h"
#include <cstdio>
#include <string>
#ifdef DFW_LOCAL_ONLY
#include <windows.h>

// Unity holds the write end for the lifetime of this game, even during a reconnect.
static bool clientAlive() {
	return PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE), nullptr, 0, nullptr, nullptr, nullptr) != FALSE;
}
#endif

int main(int argc, char** argv) {
	if (enet_initialize() != 0) return 1;
	int status = 0;
	try {
		MapHelper::mapSetup();
#ifdef DFW_LOCAL_ONLY
		if (!clientAlive()) throw std::runtime_error("Expected a pipe from the game client");
		ENetController controller(true, 0);
		if (!controller.port()) throw std::runtime_error("Could not determine local port");
		printf("DFW_READY %u\n", static_cast<unsigned>(controller.port()));
		fflush(stdout);
		controller.start(clientAlive);
#else
		ENetController controller(argc == 2 && std::string(argv[1]) == "--local");
		controller.start();
#endif
	} catch (const std::exception& error) {
		fprintf(stderr, "%s\n", error.what());
		status = 1;
	}
	MapHelper::mapCleanup();
	enet_deinitialize();
	return status;
}
