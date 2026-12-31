#include "Room.h"
#include "MapHelper.h"
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace std;
void check(bool ok, const char* why) {
	if (!ok) throw runtime_error(why);
}

struct TableTest {
	static void decisions() {
		int timeouts = 0;
		TableInstance table([&](int, const json& msg) {
			if (msg["PT"].get_int() == (int)PacketTypeServer::PlayerTimeout) ++timeouts;
		});
		table.rng.seed(42);
		unordered_map<int, ClientState> bots{{1, ClientState::Robot}, {2, ClientState::Robot},
			{3, ClientState::Robot}, {4, ClientState::Robot}};
		table.init(bots);
		int mask = 0;
		for (auto& entry : table.players) mask |= 1 << (int)entry.second.persona;
		check(mask == 30, "a personality was duplicated or missing");
		table.active = 1;
		table.moveIntervalInMilliseconds = 0;
		auto& p = table.players.at(1);
		auto before = table.rng;
		p.money = 99000;
		p.position = MapHelper::getPoint(5);
		table.exCardMap.at(0) = 1;
		table.oneTimeRequestRobot(1, 0);
		check(table.event[0] == 3 && table.event[1] == 0 && table.rng == before, "missed winning payday or peeked at dice");
		table.handleEvents(0);
		check(p.cardsPlayed == 1 && p.capture()["USED"].get_int() == 1, "card use not recorded");
		p.money = 8000;
		p.position = MapHelper::getPoint(34);
		p.reputation = 35;
		table.exCardMap.at(1) = 1;
		table.oneTimeRequestRobot(1, 0);
		check(table.event[0] == 1, "spent a card to lose all reputation");
		p.persona = Persona::Merchant;
		table.oneTimeRequestRobot(1, 45);
		check(table.event[0] == (int)DegreeType::Normal, "merchant ignored salary");
		p.persona = Persona::Scholar;
		table.oneTimeRequestRobot(1, 45);
		check(table.event[0] == (int)DegreeType::Science, "scholar ignored specialization");
		table.init(bots);
		check(table.round == 0 && !table.players.at(1).cardsPlayed, "stale results after rematch");
		table.active = 1;
		table.players.at(1).state = PlayerState::Human;
		table.maximumWaitingTimeInMilliseconds = 40;
		table.moveIntervalInMilliseconds = 0;
		{
			lock_guard<mutex> lock(table.turnMutex);
			table.request(0);
		}
		check(table.players.at(1).state == PlayerState::HumanLeft && timeouts == 1 && table.remainingMs() == 0 && table.pendingEvent < 0, "deadline did not expire");
	}

	// Reproduce the same opening position and seeds for each route. Include
	// entrance fees, forced stops and the exit landing, keep pay and cards separate.
	static void simulate(unsigned offset) {
		constexpr int samples = 1000;
		TableInstance table(nullptr);
		unordered_map<int,ClientState> bots{{1, ClientState::Robot}, {2, ClientState::Robot},
			{3, ClientState::Robot}, {4, ClientState::Robot}};
		cout << "route net_score turns raise dividend cards_left\n";
		for (int tile : {6, 9, 14, 17, 22, 25, 27, 30}) {
			double score = 0, turns = 0, salary = 0, dividend = 0, cards = 0;
			for (int seed = 0; seed < samples; ++seed) {
				table.rng.seed(offset + 7000 + seed);
				table.init(bots);
				table.active = 1;
				table.moveIntervalInMilliseconds = 0;
				auto& p = table.players.at(1);
				p.position = MapHelper::getPoint(tile);
				p.money = 8000;
				int before = table.playerScore(p), pay = p.salary;
				table.event.eventSet(vector<int>{1});
				table.handleEvents(ActionType::DefaultEnd);
				for (int t = 0; p.careerSelect || p.position->pointType == PointType::Career; ++t) {
					check(t < 100, "career failed to finish");
					++turns;
					if (p.cantMove) p.cant_move_modifier(false);
					else table.action();
					table.checkBankruptcy();
				}
				score += table.playerScore(p) - before;
				salary += p.salary - pay;
				dividend += p.dividend();
				cards += table.collect(true, 1).size() + table.collect(false, 1).size();
			}
			cout << tile << ' ' << score/samples << ' ' << turns/samples << ' ' << salary/samples
				<< ' ' << dividend/samples << ' ' << cards/samples << '\n';
		}
		double wins[5]{}, rounds = 0, played = 0;
		for (int seed = 0; seed < samples; ++seed) {
			table.rng.seed(offset + 9000 + seed);
			table.init(bots);
			table.moveIntervalInMilliseconds = 0;
			table.start();
			check(table.round > 0 && table.checkGameOver(), "incomplete simulation");
			rounds += table.round;
			int best = 0, tied = 0;
			for (const auto& entry : table.players) {
				int score = table.playerScore(entry.second);
				if (score > best) { best = score; tied = 0; }
				if (score == best) ++tied;
				played += entry.second.cardsPlayed;
			}
			for (const auto& entry : table.players)
				if (table.playerScore(entry.second) == best) wins[(int)entry.second.persona] += 1.0/tied;
		}
		cout << samples << " games, mean rounds " << rounds/samples << ", cards/game " << played/samples
			<< ", shared wins merchant/adventurer/scholar/rival";
		for (int i = 1; i <= 4; ++i) cout << ' ' << wins[i];
		cout << '\n';
	}

	static void balance() {
		TableInstance table([](int, const json&) {});
		unordered_map<int,ClientState> bots{{1, ClientState::Robot}, {2, ClientState::Robot}};
		table.init(bots);
		table.active = 1;
		table.moveIntervalInMilliseconds = 0;
		auto& p = table.players.at(1);
		auto& other = table.players.at(2);
		auto choose = [&](int eid, vector<int> choice) {
			table.event.eventReset();
			table.event.eventSet(move(choice));
			return table.checkEvents(eid);
		};
		auto land = [&](int tile, vector<int> choice) {
			p.position = MapHelper::getPoint(tile);
			int eid = p.position->eid_end;
			check(choose(eid, move(choice)), "legal tile response rejected");
			table.handleEvents(ActionType::DefaultEnd);
		};

		p.position = other.position = MapHelper::getPoint(25);
		table.crash();
		check(other.position == p.position && table.capture()["OPEN"].get_bool(), "opening protection");
		table.openingRound = false;
		table.crash();
		check(other.position == MapPoint::getHospital(), "collision protection lasted too long");

		table.chCardMap.at(10) = 1;
		table.chCardMap.at(11) = 1;
		for (int cid : {10,11})
			table.currentChList.erase(find(table.currentChList.begin(), table.currentChList.end(), cid));
		p.money = 1490;
		check(!choose(17, {1}) && !choose(0, {2, 10}), "cheap university entry");
		p.money = 1500;
		check(choose(0, {2, 10}), "valid tuition");
		land(25, {1});
		check(!p.money && p.careerSelect, "tuition charge");
		p.careerSelect = false;
		int salary = p.salary;
		check(choose(45, {4}), "science availability");
		table.handleEvents(45);
		check(p.salary == salary + 1000 && p.degree == DegreeType::Science, "specialist pay");
		p.money = 2990;
		check(!choose(8, {1}) && !choose(0, {2, 11}), "cheap mining entry");
		p.money = 3000;
		check(choose(0, {2, 11}), "valid mining card");
		table.handleEvents(0);
		check(!p.money && p.position->pid == 9, "mining fee");
		p.careerSelect = false;

		p.money = 12000;
		land(5, {3});
		check(p.reputationGuard == 8 && p.capture()["RG"].get_int() == 8, "guard snapshot");
		p.reputation_modifier(-10);
		check(!p.reputationGuard && p.reputation == 10, "partial reputation protection");
		p.reputation_modifier(-3);
		check(p.reputation == 7, "guard reused");
		p.money = 16000;
		land(7, {3});
		check(!p.money && p.happiness == 14 && table.collect(true, 1).size() == 2, "yacht benefits");
		p.money = p.salary;
		land(24, {1});
		check(!p.money && table.collect(true, 1).size() == 3, "car benefit");
		for (int i=0; i<3; ++i) p.career_increment(CareerType::Company);
		p.position = MapHelper::getPoint(5);
		table.playerMove(p, false, 1);
		table.handleEvents(ActionType::DefaultEnd);
		check(p.money == 2*p.salary + 2000, "payday dividend should be capped and paid once");

		for (int eid : {48,49}) {
			check(!choose(eid,{2}) && !choose(eid,{2,1}) && !choose(eid,{2,999}) &&
				!choose(eid,{1,2}) && choose(eid,{2,2}), "invalid career target");
		}
		int money = p.money, fame = p.reputation;
		land(60, {2,2});
		check(p.money == money + 4000 && p.reputation == fame + 4 && other.reputation == 2, "film collaboration");
		other.reputation = 10;
		land(70, {2,2});
		check((p.reputation == fame + 12 && other.reputation == 7) ||
			(p.reputation == fame + 4 && other.reputation == 12), "debate settlement");
		salary = p.salary;
		land(38, {1});
		land(90, {2});
		check(p.salary == salary + 3000, "career salary choices");
		money = p.money;
		land(50, {1});
		land(107, {1});
		land(81, {2});
		check(p.money == money + 6000 && table.collect(true, 1).size() == 4 && table.collect(false, 1).size() == 3,
			"prospecting, harvest or treasure choice");
		fame = p.reputation;
		land(74, {1});
		check(p.money == money + 16000 && p.reputation == fame + 4, "memoir reward");
		table.init(bots);
		check(table.openingRound && !table.players.at(1).dividend() && !table.players.at(1).reputationGuard, "rematch reset");
	}

	static void play() {
		int wins = 0;
		vector<int> landings;
		vector<int> chance;
		TableInstance table([&](int pid, const json& msg) {
			if (pid == 1 && msg["PT"].get_int() == (int)PacketTypeServer::TableEnd) ++wins;
			if (pid != 1 || msg["PT"].get_int() != (int)PacketTypeServer::RoomHint) return;
			const auto& data = msg["D"];
			auto type = (HintType)data["HT"].get_int();
			if (type == HintType::Land) landings.push_back((int)data["LI"][1].get_int());
			if (type == HintType::UseChCard) {
				chance.clear();
				for (const auto& n : data["LI"].get_vector()) chance.push_back((int)n.get_int());
			}
		});
		unordered_map<int,ClientState> bots{{1, ClientState::Robot}, {2, ClientState::Robot},
			{3, ClientState::Robot}, {4, ClientState::Robot}};
		table.init(bots);
		table.chCardMap.at(0) = 1;
		table.exCardMap.at(1) = 2;
		table.active = 3;
		table.init(bots);
		check(!table.active && !table.chCardMap.at(0) && !table.exCardMap.at(1), "rematch retained state");
		table.currentExList.clear();
		table.discardExList = {3};
		table.drawCard(true, 1);
		check(table.exCardMap.at(3) == 1 && table.discardExList.empty(), "discard recycling");
		table.active = 1;
		table.event.eventSet(vector<int>{2});
		check(!table.checkEvents(0), "incomplete card response");
		table.event.eventReset();
		table.event.eventSet(vector<int>{3, 9999});
		check(!table.checkEvents(0), "unknown card");
		table.event.eventReset();
		table.chCardMap.at(16) = 1;
		table.event.eventSet(vector<int>{2, 16});
		check(!table.checkEvents(0), "missing wildcard destination");
		table.event.eventReset();
		table.event.eventSet(vector<int>{2, 16, (int)ChCardType::NormalMoon});
		check(!table.checkEvents(0), "unaffordable wildcard route");
		table.event.eventReset();
		table.event.eventSet(vector<int>{2, 16, (int)ChCardType::NormalSea});
		check(table.checkEvents(0), "affordable wildcard route");
		table.moveIntervalInMilliseconds = 0;
		int cash = table.players.at(1).money;
		table.handleEvents(0);
		check(chance == vector<int>({1, 16, 17, 100}) && table.players.at(1).money == cash - 100,
			"incorrect card destination or charge");
		check(landings == vector<int>({17}), "leap should highlight only destination");
		table.event.eventReset();
		table.exCardMap.at(10) = 1;
		table.event.eventSet(vector<int>{3, 10});
		table.handleEvents(0);
		check(landings == vector<int>({17, 79}), "experience card failed to enter career route");
		table.init(bots);
		table.moveIntervalInMilliseconds = 0;
		table.active = 1;
		table.settings.setScorePerHappiness(3);
		table.oneTimeRequestRobot(1, 16);
		check(table.event[0] == 1, "AI ignored high happiness weight");
		table.players.at(1).money = 0;
		table.oneTimeRequestRobot(1, 16);
		check(table.event[0] == 2, "AI overspent");
		table.init(bots);
		table.active = 1;
		auto& player = table.players.at(1);
		player.degree = DegreeType::Medicine;
		table.moveIntervalInMilliseconds = 0;
		table.chCardMap.at(10) = 1;
		table.oneTimeRequestRobot(1, 0);
		check(table.event[0] == 1, "AI stuck recycling study cards");
		table.setSpeed(3);
		check(table.moveIntervalInMilliseconds == 175, "wrong speed");
		player.state = PlayerState::Human;
		int before = player.money;
		table.request(1);
		check(player.money == before + player.salary && player.state == PlayerState::Human, "automatic payday");
		table.moveIntervalInMilliseconds = 0;
		table.chCardMap.at(0) = 1;
		table.event.eventReset();
		table.event.eventSet(vector<int>{2, 0});
		table.handleEvents(0);
		table.exCardMap.at(1) = 1;
		table.event.eventReset();
		table.event.eventSet(vector<int>{3, 1});
		table.handleEvents(0);
		check(landings.back() == 33, "moon first tile");
		int happiness = player.happiness;
		table.request(ActionType::DefaultEnd);
		check(player.happiness == happiness + 10, "moon reward not settled at high speed");
		for (int weight : {1, 3, 5}) {
			table.settings.setScorePerHappiness(weight);
			table.settings.setScorePerKMoney(6 - weight);
			table.init(bots);
			table.moveIntervalInMilliseconds = 0;
			table.start();
		}
		check(wins == 3, "AI games did not end");
	}
};

int main(int argc, char** argv) {
	try {
		MapHelper::mapSetup();
		if ((argc == 2 || argc == 3) && string(argv[1]) == "--simulate") {
			TableTest::simulate(argc == 3 ? static_cast<unsigned>(stoul(argv[2])) : 0);
			MapHelper::mapCleanup();
			return 0;
		}
		for (auto input : {"", "[", "123x", "{", "[true,]", "9223372036854775808", "\"abc"}) {
			bool rejected = false;
			try { json::create(input); } catch (const exception&) { rejected = true; }
			check(rejected, "invalid packet accepted");
		}
		auto packet = json::create(R"({"PT":101,"R":[2,4,1]})");
		check(packet["R"][1].get_int() == 4, "decision decoding");
		Event event;
		check(!event.eventSet(vector<json>{}), "empty event");
		check(event.eventSet(vector<int>{1}) && !event.eventSet(vector<int>{2}), "duplicate response");
		TableTest::balance();
		TableTest::decisions();
		TableTest::play();
		int starts = 0;
		Room room(1, 2, [&](int, const json& msg) {
			if (msg["PT"].get_int() == (int)PacketTypeServer::TableStart) ++starts;
		});
		for (int i = 0; i < 5; ++i) {
			room.launch();
			room.launch();
			this_thread::sleep_for(chrono::milliseconds(5));
			room.poll();
			room.stop();
			check(room.state == RoomState::InRoom && starts == i + 1, "duplicate or abandoned game");
		}
		MapHelper::mapCleanup();
		cout << "Game regression tests passed\n";
	} catch (const exception& e) {
		cerr << e.what() << '\n';
		return 1;
	}
}
