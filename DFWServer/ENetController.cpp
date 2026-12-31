#include "ENetController.h"
#include <cstdio>
#include <memory>
#include <algorithm>

using namespace std;
constexpr int ID_MAX = 65535;

void ENetController::send(int pid, const json& message) {
	auto it = reverseConnectMap.find(pid);
	if (it == reverseConnectMap.end()) return;
	string str = message.serialize();
	ENetPacket* packet = enet_packet_create(str.c_str(), str.length() + 1, ENET_PACKET_FLAG_RELIABLE);
	if (packet && enet_peer_send(it->second, 0, packet) < 0) enet_packet_destroy(packet);
}

void ENetController::hint(int pid, const string& code) {
	send(pid, unordered_map<string, json>{{"PT", (int)PacketTypeServer::SystemHint}, {"D", code}});
}

int ENetController::availableId(bool roomId) {
	static mt19937 rng(random_device{}());
	int start = rng() % ID_MAX;
	for (int i = 0; i < ID_MAX; ++i) {
		int id = (start + i) % ID_MAX + 1;
		if (roomId ? !roomMap.count(id) : (!sessions.count(id) && !clientRoomMap.count(id)))
			return id;
	}
	throw runtime_error("No free IDs");
}

void ENetController::connected(ENetPeer* peer, uint32_t requested) {
	int pid = 0;
	if (requested > ID_MAX) {
		for (const auto& session : sessions) {
			if (session.second == requested) {
				pid = session.first;
				break;
			}
		}
		if (pid == 0) {
			enet_peer_disconnect(peer, 2);
			return;
		}
		if (reverseConnectMap.count(pid)) {
			auto old = reverseConnectMap.at(pid);
			connectMap.erase(old);
			enet_peer_disconnect(old, 1);
		}
	} else {
		pid = requested && !sessions.count(requested) && !clientRoomMap.count(requested)
			? (int)requested : availableId(false);
		random_device rd;
		uint32_t key;
		do {
			key = rd() | 0x80000000u;
		} while (any_of(sessions.begin(), sessions.end(), [key](const auto& pair) { return pair.second == key; }));
		sessions[pid] = key;
	}
	offline.erase(pid);
	connectMap[peer] = pid;
	reverseConnectMap[pid] = peer;
	confirmConnect(pid);
}

void ENetController::disconnected(ENetPeer* peer) {
	auto it = connectMap.find(peer);
	if (it == connectMap.end()) return;
	int pid = it->second;
	connectMap.erase(it);
	reverseConnectMap.erase(pid);
	offline[pid] = chrono::steady_clock::now();
	if (clientRoomMap.count(pid)) sendRoomInfo(roomMap.at(clientRoomMap.at(pid)));
}

void ENetController::tick() {
	for (auto& entry : roomMap) entry.second.poll();
	auto now = chrono::steady_clock::now();
	for (auto it = offline.begin(); it != offline.end();) {
		if (now - it->second < chrono::seconds(60)) { ++it; continue; }
		int pid = it->first;
		if (clientRoomMap.count(pid)) {
			Room& room = roomMap.at(clientRoomMap.at(pid));
			if (room.state == RoomState::InGame) {
				bool online = any_of(room.clients.begin(), room.clients.end(),
					[this](const auto& p) { return reverseConnectMap.count(p.first); });
				if (online) { ++it; continue; }
				// Keep the room while any other member still has a grace period.
				bool recent = any_of(room.clients.begin(), room.clients.end(), [&](const auto& p) {
					return offline.count(p.first) && now - offline.at(p.first) < chrono::seconds(60);
				});
				if (recent) { ++it; continue; }
				room.stop();
			}
			roomExit(pid, {});
		}
		sessions.erase(pid);
		it = offline.erase(it);
	}
}

void ENetController::start(bool (*keepRunning)()) {
	while (!keepRunning || keepRunning()) {
		tick();
		ENetEvent event{};
		if (enet_host_service(server, &event, 10) <= 0) continue;
		try {
			switch (event.type) {
			case ENET_EVENT_TYPE_CONNECT:
				connected(event.peer, event.data);
				break;
			case ENET_EVENT_TYPE_RECEIVE: {
				unique_ptr<ENetPacket, decltype(&enet_packet_destroy)> packet(event.packet, enet_packet_destroy);
				auto peer = connectMap.find(event.peer);
				if (peer == connectMap.end() || !packet->dataLength || packet->dataLength > 65536) break;
				string body(reinterpret_cast<const char*>(packet->data), packet->dataLength);
				if (body.back() == '\0') body.pop_back();
				handleEvent(peer->second, json::create(body));
				break;
			}
			case ENET_EVENT_TYPE_DISCONNECT:
			case ENET_EVENT_TYPE_DISCONNECT_TIMEOUT:
				disconnected(event.peer);
				break;
			default: break;
			}
		} catch (const exception&) {
			if (connectMap.count(event.peer)) hint(connectMap.at(event.peer), "invalid");
		}
	}
}

void ENetController::confirmConnect(int pid) {
	send(pid, { unordered_map<string, json> {
		{ "PT", { (int)PacketTypeServer::SystemConnect } },
		{ "D", { unordered_map<string, json> { { "PID", { pid } }, { "SESSION", sessions.at(pid) } } } }
	} });
	printf("Player %d Connected to Server\n", pid);
	if (!clientRoomMap.count(pid)) return;
	Room& rRoom = roomMap.at(clientRoomMap.at(pid));
	send(pid, { unordered_map<string, json> {
		{ "PT", { (int)PacketTypeServer::RoomJoin } },
		{ "D", captureRoom(rRoom) }
	} });
	sendRoomSettings(rRoom);
	if (rRoom.state == RoomState::InGame) {
		lock_guard<mutex> guard(rRoom.instance.turnMutex);
		send(pid, { unordered_map<string, json> {
			{ "PT", { (int)PacketTypeServer::TableStart } },
			{ "D", rRoom.instance.capture() }
		} });
		if (rRoom.instance.active == pid && rRoom.instance.pendingEvent >= 0 && !rRoom.instance.event)
			send(pid, unordered_map<string, json>{{"PT", (int)PacketTypeServer::PlayerRequest},
				{"D", unordered_map<string, json>{{"E", rRoom.instance.pendingEvent}, {"Q", rRoom.instance.decisionId}}}});
	}
}

void ENetController::handleEvent(int pid, const json& data) {
	switch ((PacketTypeClient)data["PT"].get_int())
	{
	case PacketTypeClient::PlayerResponse:
		playerResponse(pid, data); break;
	case PacketTypeClient::PlayerSetAuto:
		playerSetAuto(pid, data); break;
	case PacketTypeClient::RoomCreate:
		roomCreate(pid, data); break;
	case PacketTypeClient::RoomJoin:
		roomJoin(pid, data); break;
	case PacketTypeClient::RoomRandomJoin:
		roomRandomJoin(pid, data); break;
	case PacketTypeClient::RoomExit:
		roomExit(pid, data); break;
	case PacketTypeClient::RoomSettings:
		roomSettings(pid, data); break;
	case PacketTypeClient::RoomPrepare:
		roomPrepare(pid, data); break;
	case PacketTypeClient::RoomRobot:
		roomRobot(pid, data); break;
	case PacketTypeClient::RoomKick:
		roomKick(pid, data); break;
	case PacketTypeClient::RoomChat:
		roomChat(pid, data); break;
	case PacketTypeClient::RoomHost:
		roomHost(pid, data); break;
	case PacketTypeClient::RoomSyncRequest:
		roomSync(pid, data); break;
	case PacketTypeClient::SystemHeartbeat:
		systemHeartbeat(pid, data); break;
	default: break;
	}
}

void ENetController::playerResponse(int pid, const json& packet) {
	if (!clientRoomMap.count(pid)) return;

	Room& rRoom = roomMap.at(clientRoomMap.at(pid));

	lock_guard<mutex> guard(rRoom.instance.turnMutex);
	if (rRoom.state == RoomState::InGame && rRoom.instance.active == pid && rRoom.instance.pendingEvent >= 0) {
		const auto& fields = *packet.convert_object();
		if (fields.count("Q") && packet["Q"].get_int() != rRoom.instance.decisionId) return;
		rRoom.instance.event.eventSet(packet["R"].get_vector());
	}
}

void ENetController::playerSetAuto(int pid, const json& packet) {
	if (!clientRoomMap.count(pid)) return;
	
	Room& rRoom = roomMap.at(clientRoomMap.at(pid));

	if (rRoom.state == RoomState::InGame) {
		lock_guard<mutex> guard(rRoom.instance.turnMutex);
		if (rRoom.instance.players.at(pid).state == PlayerState::Human) {
			rRoom.instance.players.at(pid).state = PlayerState::HumanLeft;

			send(pid, { unordered_map<string, json> {
				{ "PT", { (int)PacketTypeServer::PlayerSetAutoAcknowledge } },
				{ "AUTO", { true } }
			} });
		}
		else if (rRoom.instance.players.at(pid).state == PlayerState::HumanLeft) {
			rRoom.instance.players.at(pid).state = PlayerState::Human;
			
			send(pid, { unordered_map<string, json> {
				{ "PT", { (int)PacketTypeServer::PlayerSetAutoAcknowledge } },
				{ "AUTO", { false } }
			} });
		}
	}
}

void ENetController::roomCreate(int pid, const json& packet) {
	if (clientRoomMap.count(pid)) return hint(pid, "already");
	int rid = availableId(true);
	roomMap.emplace(
		std::piecewise_construct,
		std::forward_as_tuple(rid),
		std::forward_as_tuple(rid, pid,
			[this](int pid, const json& data) { send(pid, data); }));
	Room& nRoom = roomMap.at(rid);
	clientRoomMap[pid] = rid;

	send(pid, { unordered_map<string, json> {
		{ "PT", { (int)PacketTypeServer::RoomCreate } },
		{ "D", captureRoom(nRoom) }
	} });

	sendRoomInfo(nRoom);

	sendRoomSettings(nRoom);
}

void ENetController::roomJoin(int pid, const json& packet) {
	if (clientRoomMap.count(pid)) return hint(pid, "already");
	auto rid = packet["RID"].get_int();
	if (rid < 1 || rid > ID_MAX || !roomMap.count((int)rid)) return hint(pid, "missing");
	Room& room = roomMap.at((int)rid);
	if (room.state != RoomState::InRoom || !reverseConnectMap.count(room.host)) return hint(pid, "busy");
	if (room.clients.size() >= 4) return hint(pid, "full");
	clientRoomMap[pid] = room.rid;
	room.clients.emplace(pid, ClientState::NotReady);
	send(pid, unordered_map<string, json>{{"PT", (int)PacketTypeServer::RoomJoin}, {"D", captureRoom(room)}});
	sendRoomInfo(room);
	sendRoomSettings(room);
}

void ENetController::roomRandomJoin(int pid, const json&) {
	if (clientRoomMap.count(pid)) return hint(pid, "already");
	vector<int> available;
	for (const auto& entry : roomMap) {
		const auto& room = entry.second;
		if (room.state == RoomState::InRoom && room.clients.size() < 4 && reverseConnectMap.count(room.host))
			available.push_back(room.rid);
	}
	if (available.empty()) return hint(pid, "empty");
	static mt19937 rng(random_device{}());
	roomJoin(pid, unordered_map<string, json>{{"RID", available[rng() % available.size()]}});
}

void ENetController::roomExit(int pid, const json& packet) {
	if (!clientRoomMap.count(pid)) return;

	Room& rRoom = roomMap.at(clientRoomMap.at(pid));
	if (rRoom.state != RoomState::InRoom) return hint(pid, "busy");
	if (rRoom.host == pid) {
		json data(unordered_map<string, json> {
			{ "PT", { (int)PacketTypeServer::RoomExit } },
			{ "CC", { true } },
			{ "KK", { false } },
			{ "D", captureRoom(rRoom) }
		});

		for (auto it = rRoom.clients.cbegin(); it != rRoom.clients.cend(); ++it) {
			clientRoomMap.erase(it->first);

			if (it->second != ClientState::Robot) {
				send(it->first, data);
			}
		}

		roomMap.erase(rRoom.rid);
	}
	else {
		if (rRoom.clients.count(pid)) {
			clientRoomMap.erase(pid);
			rRoom.clients.erase(pid);

			send(pid, { unordered_map<string, json> {
				{ "PT", { (int)PacketTypeServer::RoomExit } },
				{ "CC", { false } },
				{ "KK", { false } },
				{ "D", captureRoom(rRoom) }
			} });

			sendRoomInfo(rRoom);
		}
	}
}

void ENetController::roomSettings(int pid, const json& packet) {
	if (!clientRoomMap.count(pid)) return;

	Room& rRoom = roomMap.at(clientRoomMap.at(pid));
	if (rRoom.host != pid) return;
	const auto key = (EnumSettings)packet["S"].get_int();
	if (key == EnumSettings::Speed && packet.convert_object()->count("GS")) {
		const auto level = packet["GS"].get_int();
		if (level < 1 || level > 4) return;
		lock_guard<mutex> guard(rRoom.instance.turnMutex);
		rRoom.instance.setSpeed((int)level);
	} else if (rRoom.state == RoomState::InRoom) {
		rRoom.instance.settings.update(key, packet["V"].get_bool());
	} else return;
	sendRoomSettings(rRoom);
}

void ENetController::roomPrepare(int pid, const json& packet) {
	if (!clientRoomMap.count(pid)) return;

	Room& rRoom = roomMap.at(clientRoomMap.at(pid));
	if (rRoom.state != RoomState::InRoom) return;
	if (rRoom.host == pid) {
		bool couldStart = true;

		for (auto it = rRoom.clients.cbegin(); it != rRoom.clients.cend(); ++it) {
			if (it->second == ClientState::NotReady || (it->second != ClientState::Robot && !reverseConnectMap.count(it->first))) {
				couldStart = false;
			}
		}

		if (!couldStart) return hint(pid, "ready");
		rRoom.launch();
	}
	else {
		if (rRoom.clients.count(pid)) {
			if (rRoom.clients.at(pid) == ClientState::Ready) {
				rRoom.clients.at(pid) = ClientState::NotReady;
				sendRoomInfo(rRoom);
			}
			else if (rRoom.clients.at(pid) == ClientState::NotReady) {
				rRoom.clients.at(pid) = ClientState::Ready;
				sendRoomInfo(rRoom);
			}
		}
	}
}

void ENetController::roomRobot(int pid, const json& packet) {
	if (!clientRoomMap.count(pid)) return;

	Room& rRoom = roomMap.at(clientRoomMap.at(pid));
	if (rRoom.state == RoomState::InRoom && rRoom.host == pid) {
		if (rRoom.clients.size() >= 4) return hint(pid, "full");
		// Robot IDs are outside the human range and unique within this room.
		int bot = ID_MAX + 1;
		while (rRoom.clients.count(bot)) ++bot;
		rRoom.clients.emplace(bot, ClientState::Robot);
		sendRoomInfo(rRoom);
	}
}

void ENetController::roomKick(int pid, const json& packet) {
	if (!clientRoomMap.count(pid)) return;

	Room& rRoom = roomMap.at(clientRoomMap.at(pid));
	if (rRoom.state == RoomState::InRoom && rRoom.host == pid) {
		int kid = packet["KID"].get_int();

		if (kid != rRoom.host) {
			if (rRoom.clients.count(kid)) {
				clientRoomMap.erase(kid);
				rRoom.clients.erase(kid);
				send(kid, { unordered_map<string, json> {
					{ "PT", { (int)PacketTypeServer::RoomExit } },
					{ "CC", { false } },
					{ "KK", { true } },
					{ "D", captureRoom(rRoom) }
				} });
				sendRoomInfo(rRoom);
			}
		}
	}
}

void ENetController::roomChat(int pid, const json& packet) {
	if (!clientRoomMap.count(pid)) return;

	Room& rRoom = roomMap.at(clientRoomMap.at(pid));
	if (rRoom.state == RoomState::InRoom || rRoom.state == RoomState::InGame) {
		json data(unordered_map<string, json> {
			{ "PT", { (int)PacketTypeServer::RoomChat } },
			{ "D", { unordered_map<string, json>{ { "P", { pid } }, { "MSG", packet["MSG"] } } } }
		});

		for (auto it = rRoom.clients.cbegin(); it != rRoom.clients.cend(); ++it) {
			if (it->second != ClientState::Robot) {
				send(it->first, data);
			}
		}
	}
}

void ENetController::roomHost(int pid, const json& packet) {
	if (!clientRoomMap.count(pid)) return;

	Room& rRoom = roomMap.at(clientRoomMap.at(pid));
	if (rRoom.state == RoomState::InRoom && rRoom.host == pid) {
		int hid = packet["HID"].get_int();

		if (hid != rRoom.host) {
			if (rRoom.clients.count(hid) && !(rRoom.clients[hid] == ClientState::Robot)) {
				rRoom.clients[rRoom.host] = ClientState::NotReady;
				rRoom.clients[hid] = ClientState::Host;
				rRoom.host = hid;
				sendRoomInfo(rRoom);
			}
		}
	}
}

void ENetController::roomSync(int pid, const json& packet) {
	if (!clientRoomMap.count(pid)) return;

	Room& rRoom = roomMap.at(clientRoomMap.at(pid));
	send(pid, unordered_map<string, json> {
		{ "PT", { (int)PacketTypeServer::RoomInfo } },
		{ "D", captureRoom(rRoom) }
	});
}

void ENetController::systemHeartbeat(int pid, const json& packet) {

}

void ENetController::sendRoomInfo(const Room& rRoom) {
	json data(unordered_map<string, json> {
		{ "PT", { (int)PacketTypeServer::RoomInfo } },
		{ "D", captureRoom(rRoom) }
	});

	for (auto it = rRoom.clients.cbegin(); it != rRoom.clients.cend(); ++it) {
		if (it->second != ClientState::Robot) {
			send(it->first, data);
		}
	}
}

void ENetController::sendRoomSettings(const Room& rRoom) {
	json data(unordered_map<string, json> {
		{ "PT", { (int)PacketTypeServer::RoomSettings } },
		{ "D", rRoom.instance.settings.capture() }
	});

	for (auto it = rRoom.clients.cbegin(); it != rRoom.clients.cend(); ++it) {
		if (it->second != ClientState::Robot) {
			send(it->first, data);
		}
	}
}

json ENetController::captureRoom(const Room& rRoom) {
	unordered_map<string, json> players;
	for (auto it = rRoom.clients.cbegin(); it != rRoom.clients.cend(); ++it) {
		players[to_string(it->first)] = { unordered_map<string, json> {
			{ "STT", { (int)it->second } },
			{ "PNG", { it->second == ClientState::Robot ? 0 : (reverseConnectMap.count(it->first) ? (int)reverseConnectMap.at(it->first)->roundTripTime : -1) } }
		} };
	}

	return {
		unordered_map<string, json> {
			{ "RID", { rRoom.rid } },
			{ "H", { rRoom.host } },
			{ "C", { move(players) } }
		}
	};
}

ENetController::ENetController(bool local, uint16_t localPort) : address{} {
	address.ipv6 = ENET_HOST_ANY;
	if (local && enet_address_set_ip(&address, "127.0.0.1") != 0) throw runtime_error("Loopback address unavailable");
	address.port = local ? localPort : 58889;

	server = enet_host_create(&address, 32, 2, 0, 0, ENET_HOST_BUFFER_SIZE_MAX);

	if (server == nullptr) {
		throw runtime_error("Could not bind server port");
	}
}

ENetController::~ENetController() {
	roomMap.clear();
	enet_host_destroy(server);
	server = nullptr;
}
