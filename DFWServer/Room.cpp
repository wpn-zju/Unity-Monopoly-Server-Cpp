#include "Room.h"
#include <cstdio>

using namespace std;

Room::Room(int rid, int host, function<void(int, const json&)> send) :
	rid(rid), host(host), state(RoomState::InRoom),
	instance([this](int id, const json& message) {
		if (clients.at(id) != ClientState::Robot)
			outgoing.emplace_back(id, message);
	}), send(send) {
	clients.emplace(host, ClientState::Host);
}

void Room::launch() {
	if (state != RoomState::InRoom) return;
	instance.init(clients);
	state = RoomState::InGame;
	json start(unordered_map<string, json>{
		{ "PT", (int)PacketTypeServer::TableStart }, { "D", instance.capture() }
	});
	for (const auto& client : clients)
		if (client.second != ClientState::Robot) send(client.first, start);
	finished = false;
	worker = thread(&Room::runInstance, this);
}

void Room::runInstance() {
	try {
		instance.start();
	} catch (const exception& error) {
		fprintf(stderr, "Room %d: %s\n", rid, error.what());
		lock_guard<mutex> guard(instance.turnMutex);
		instance.terminate();
	}
	finished = true;
}

void Room::poll() {
	if (state != RoomState::InGame) return;
	deque<pair<int, json>> ready;
	bool done;
	{
		lock_guard<mutex> guard(instance.turnMutex);
		done = finished;
		ready.swap(outgoing);
	}
	for (const auto& item : ready) send(item.first, item.second);
	if (done) {
		worker.join();
		quitInstance();
	}
}

void Room::quitInstance() {
	state = RoomState::InRoom;
	for (auto& client : clients)
		if (client.second == ClientState::Ready) client.second = ClientState::NotReady;
}

void Room::stop() {
	if (!worker.joinable()) return;
	instance.stop();
	worker.join();
	outgoing.clear();
	quitInstance();
}

Room::~Room() {
	stop();
}
