#pragma once

#include <unordered_map>
#include <functional>
#include <thread>
#include <deque>
#include <atomic>
#include "json.h"
#include "EnumNet.h"
#include "GameInstance.h"

class Room {
public:	
	int rid;
	int host;
	RoomState state;
	std::unordered_map<int, ClientState> clients;
	TableInstance instance;
	// Only the ENet thread owns clients, room state and network handles.
	void poll();
	void stop();

	void launch();

	Room(int, int, const std::function<void(int, const json&)>);
	Room(const Room&) = delete;
	Room(Room&&) = delete;
	Room& operator=(const Room&) = delete;
	Room& operator=(Room&&) = delete;
	~Room();

private:
	std::thread worker;
	std::atomic<bool> finished{false};
	std::deque<std::pair<int, json>> outgoing;
	void runInstance();
	void quitInstance();
	const std::function<void(int, const json&)> send;
};
