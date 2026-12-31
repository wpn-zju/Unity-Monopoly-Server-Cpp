#include "GameInstance.h"

#include <chrono>
#include <thread>
#include <algorithm>
#include "json.h"
#include "MapHelper.h"

constexpr auto EVENT_GRADUATE = 45;
constexpr int TUITION = 1500;
constexpr int MINING_FEE = 3000;
enum CareerDecision { LunarMission = 46, Prospect, Film, Debate, Treasure, Harvest, Investment };

using namespace std;

void TableInstance::setSpeed(int level) {
	static constexpr int intervals[] = {700, 350, 175, 88};
	settings.setSpeed(level);
	moveIntervalInMilliseconds = intervals[settings.getSpeed() - 1];
}

void TableInstance::init(const unordered_map<int, ClientState>& clients) {
	waitingIntervalInMilliseconds = 25;
	setSpeed(settings.getSpeed());
	maximumWaitingTimeInMilliseconds = 1000 * settings.getWaitTime();

	stopping = false;
	openingRound = true;
	active = 0;
	pendingEvent = -1;
	event.eventReset();
	players.clear();
	for (auto it = clients.cbegin(); it != clients.cend(); ++it) {
		players.emplace(
			std::piecewise_construct,
			std::forward_as_tuple(it->first),
			std::forward_as_tuple(it->first, it->second == ClientState::Robot,
				[this]() { sendState(); },
				[this](HintType hintType, std::initializer_list<int64_t> param) { sendHint(hintType, param); }));
	}
	for (auto it = players.begin(); it != players.end(); ++it) playerInit(it->second);

	cardListInit();
}

namespace { struct StopGame {}; }

void TableInstance::start() {
	lock_guard<mutex> guard(turnMutex);
	try {
		if (!stopping) cycle();
	} catch (const StopGame&) {
		// Owner is shutting down and will join this worker.
	}
}

void TableInstance::stop() {
	stopping = true;
	wake.notify_all();
}

void TableInstance::pauseFor(int milliseconds) {
	if (milliseconds == 0) return;
	// start() owns turnMutex. Release it while waiting for the network thread.
	if (wake.wait_for(turnMutex, chrono::milliseconds(milliseconds), [this] { return stopping.load(); }))
		throw StopGame{};
}

void TableInstance::checkBankruptcy() {
	for (auto it = players.begin(); it != players.end(); ++it) {
		if (it->second.money < 0) {
			sendHint(HintType::Bankruptcy, { it->first });
			playerBankrupt(it->second);
		}
	}
}

void TableInstance::cycle() {
	while (!checkGameOver()) {
		for (auto it = players.begin(); it != players.end(); ++it) {
			setActivePlayer(it->first);
			sendHint(HintType::StartRound, { active });
			Player& p = players.at(active);
			if (p.cantMove) {
				p.cant_move_modifier(false);
				continue;
			}
			action();
		}
		openingRound = false;
		checkBankruptcy();
	}
	terminate();
}

void TableInstance::setActivePlayer(int pid) {
	active = pid;
	sendState();
}

void TableInstance::action() {
	Action step(ActionType::DefaultStart);

	do {
		step = request(step);
		crash();
	} while (step);
}

static bool confirmationOnly(int eid) {
	return (eid >= 1 && eid <= 4) || eid == 10 || eid == 14 || eid == 19 ||
		(eid >= 21 && eid <= 25) || (eid >= 27 && eid <= 41) || eid == 100;
}

Action TableInstance::request(Action current) {
	Player& p = players.at(active);
	int pid = active;
	int eid = getEventId(current, p.position);
	if (settings.getSpeed() >= 3 && confirmationOnly(eid)) return handleEvents(current);
	while (true) {
		p.state == PlayerState::Robot ? oneTimeRequestRobot(pid, eid) : oneTimeRequest(pid, eid);
		if (checkEvents(current)) return handleEvents(current);
		sendHint(HintType::ResponseError, { pid });
	}
}

void TableInstance::terminate() {
	json data(unordered_map<string, json> {
		{ "PT", { (int)PacketTypeServer::TableEnd } },
		{ "D", capture() }
	});

	for (auto it = players.cbegin(); it != players.cend(); ++it) {
		send(it->first, data);
	}
}

bool TableInstance::checkGameOver() const {
	for (auto it = players.cbegin(); it != players.cend(); ++it) {
		if (playerScore(it->second) >= settings.getScoreTarget()) {
			return true;
		}
	}
	return false;
}

void TableInstance::crash() {
	if (openingRound) return;
	Player& p = players.at(active);

	if (p.position->pointType == PointType::Corner) return;

	for (auto it = players.begin(); it != players.end(); ++it) {
		if (it->first != p.pid && it->second.position == p.position) {
			sendHint(HintType::Crash, { p.pid, it->first });
			playerMove(it->second, true, 2);
		}
	}
}

int TableInstance::roll(int num) const {
	static thread_local mt19937 rng(random_device{}());
	uniform_int_distribution<int> die(1, 6);
	int first = die(rng);
	int result = first;
	for (int i = 1; i < num; ++i) result += die(rng);
	sendHint(HintType::Roll, { active, num, result, first });
	return result;
}

int TableInstance::getEventId(Action action, const MapPoint* position) const {
	switch (action.actionType)
	{
	case ActionType::DefaultStart:
		return position->eid_start;
	case ActionType::DefaultEnd:
		return position->eid_end;
	case ActionType::Extra:
		return action.specialEventId;
	case ActionType::None:
		return 0;
	}
	return 0;
}

json TableInstance::capture() const {
	unordered_map<string, json> playerMap;
	for (auto it = players.cbegin(); it != players.cend(); ++it) {
		playerMap[to_string(it->first)] = it->second.capture();
		playerMap[to_string(it->first)]["EC"] = { collect(true, it->first) };
		playerMap[to_string(it->first)]["CC"] = { collect(false, it->first) };
	}
	return { unordered_map<string, json> {
		{ "PM", { move(playerMap) } },
		{ "PIA", { active } },
		{ "OPEN", { openingRound } } } };
}

TableInstance::TableInstance(const function<void(int, const json&)> send) :
	active(0),
	maximumWaitingTimeInMillisecondsForAutoPlayer(350),
	maximumWaitingTimeInMilliseconds(30000),
	waitingIntervalInMilliseconds(1000),
	moveIntervalInMilliseconds(1000),
	send(send) {
} 

TableInstance::~TableInstance() {

}

namespace {
int cardFee(const Player& player, ChCardType type) {
	switch (type) {
	case ChCardType::NormalCompany:
		return player.degree != DegreeType::None || player[CareerType::Company] ? 0 : 500;
	case ChCardType::NormalMoon:
		return player.degree == DegreeType::Science || player[CareerType::Moon] ? 0 : 5000;
	case ChCardType::NormalPolitic:
		return player.degree == DegreeType::Law || player[CareerType::Politic] ? 0 : 3000;
	case ChCardType::NormalMovie: return player[CareerType::Movie] ? 0 : 1000;
	case ChCardType::NormalMiner:
		return player.degree == DegreeType::Engineering || player[CareerType::Miner] ? 0 : MINING_FEE;
	case ChCardType::NormalFarmer: return player[CareerType::Farmer] ? 0 : 1000;
	case ChCardType::SpecialSea2X:
	case ChCardType::NormalSea: return player[CareerType::Sea] ? 0 : 100;
	case ChCardType::NormalStudy: return player.degree == DegreeType::None ? TUITION : 0;
	default: return 0;
	}
}
}

bool TableInstance::checkEvents(Action action) const {
	const Player& p = players.at(active);
	int eid = getEventId(action, p.position);
	switch (eid)
	{
	case 0:
		if (event[0] == 1) return true;
		if (event[0] == 4) return p.retireTimes > 0;
		if (event.size() < 2) return false;
		if (event[0] == 3)
			return exCardMap.count(event[1]) && exCardMap.at(event[1]) == p.pid;
		if (event[0] != 2 || !chCardMap.count(event[1]) || chCardMap.at(event[1]) != p.pid)
			return false;
		{
			auto type = CardDesk::chCards.at(event[1]).chCardType;
			if (type == ChCardType::NormalAny) {
				if (event.size() != 3 || event[2] < 0 || event[2] >= (int)ChCardType::NormalAny) return false;
				type = (ChCardType)event[2];
			}
			return p.money >= cardFee(p, type);
		}
	case 5:
		return 
			(event[0] == 1 && p.money >= 4000) ||
			(event[0] == 2 && p.money >= 8000) ||
			(event[0] == 3 && p.money >= 12000) ||
			(event[0] == 4);
	case 6:
		return
			(event[0] == 1 && (
				p.degree == DegreeType::Science ||
				p[CareerType::Moon] > 0 ||
				p.money >= 5000)) ||
			(event[0] == 2);
	case 7:
		return
			(event[0] == 1 && p.money >= 2000) ||
			(event[0] == 2 && p.money >= 8000) ||
			(event[0] == 3 && p.money >= 16000) ||
			(event[0] == 4);
	case 8:
		return
			(event[0] == 1 && (
				p.degree == DegreeType::Engineering ||
				p[CareerType::Miner] > 0 ||
				p.money >= MINING_FEE)) ||
			(event[0] == 2);
	case 9:
		return
			(event[0] == 1 && p.money >= 3000) ||
			(event[0] == 2);
	case 11:
		return
			(event[0] == 1 && (
				!(p.degree == DegreeType::None) ||
				p[CareerType::Company] > 0 ||
				p.money >= 500)) ||
			(event[0] == 2);
	case 12:
		return
			(event[0] == 1 && p.money >= 3000) ||
			(event[0] == 2 && p.money >= 6000) ||
			(event[0] == 3);
	case 13:
		return
			(event[0] == 1 && (
				p[CareerType::Sea] > 0 ||
				p.money >= 100)) ||
			(event[0] == 2);
	case 15:
		return
			(event[0] == 1 && (
				p[CareerType::Farmer] > 0 ||
				p.money >= 1000)) ||
			(event[0] == 2);
	case 16:
		return
			(event[0] == 1 && p.money >= p.salary) ||
			(event[0] == 2);
	case 17:
		return
			(event[0] == 1 && (
				!(p.degree == DegreeType::None) ||
				p.money >= TUITION)) ||
			(event[0] == 2);
	case 18:
		return
			(event[0] == 1 && (
				p[CareerType::Movie] > 0 ||
				p.money >= 1000)) ||
			(event[0] == 2);
	case 20:
		return
			(event[0] == 1 && (
				p.degree == DegreeType::Law ||
				p[CareerType::Politic] > 0 ||
				p.money >= 3000)) ||
			(event[0] == 2);
	case 26:
		return
			(event[0] == 1 && p.money >= 5000) ||
			(event[0] == 2);
	case 42:
		return
			(event[0] == 1 && (p.degree == DegreeType::Medicine || p.money >= p.salary / 2)) ||
			(event[0] == 2);
	case 45:
		return event[0] == (int)DegreeType::Normal ||
			(event[0] >= 1 && event[0] <= 4 && !playerWithDegree((DegreeType)event[0]));
	case Film:
	case Debate:
		return (event.size() == 1 && event[0] == 1) ||
			(event.size() == 2 && event[0] == 2 && event[1] != active && players.count(event[1]));
	case LunarMission:
	case Prospect:
	case Treasure:
	case Harvest:
	case Investment:
		return event.size() == 1 && (event[0] == 1 || event[0] == 2);
	case 43:
	case 44:
		return event[0] == 1 || event[0] == 2;
	default:
		return confirmationOnly(eid);
	}
}

Action TableInstance::handleEvents(Action action) {
	Player& p = players.at(active);
	int eid = getEventId(action, p.position);
	if (eid >= LunarMission && eid <= Investment) {
		careerChoice(p, eid);
		return {ActionType::None};
	}
	switch (eid)
	{
	case 0: {
		if (event[0] == 1) {
			if (p.position->pointType == PointType::Career || p.careerSelect)
				playerMove(p, false, roll(1));
			else
				playerMove(p, false, roll(2));
			return { ActionType::DefaultEnd };
		}
		else if (event[0] == 2) {
			int step = 0;
			const ChCard& card = CardDesk::chCards[event[1]];
			ChCardType cardType = card.chCardType == ChCardType::NormalAny ? (ChCardType)event[2] : card.chCardType;

			if (cardType == ChCardType::NormalStudy && !(p.degree == DegreeType::None)) {
				drawCard(false, p.pid);
				chCardMap[card.cid] = 0u;
				discardChList.push_back(card.cid);
				sendState();
				sendHint(HintType::UseChCard, { p.pid, card.cid, 0, 0 });
				return { 0 };
			}

			const int fee = cardFee(p, cardType);
			if (fee) p.money_modifier(-fee);
			switch (cardType)
			{
			case ChCardType::NormalCompany:
				step = 14;
				break;
			case ChCardType::NormalMoon:
				step = 6;
				break;
			case ChCardType::NormalPolitic:
				step = 30;
				break;
			case ChCardType::NormalMovie:
				step = 27;
				break;
			case ChCardType::NormalMiner:
				step = 9;
				break;
			case ChCardType::NormalFarmer:
				step = 22;
				break;
			case ChCardType::NormalSea:
				step = 17;
				break;
			case ChCardType::NormalStudy:
				step = 25;
				break;
			case ChCardType::Holiday:
				step = 3;
				break;
			case ChCardType::SpecialMiner:
				step = 9;
				break;
			case ChCardType::SpecialMovie:
				step = 27;
				break;
			case ChCardType::SpecialMoon:
				step = 6;
				break;
			case ChCardType::SpecialPolitic:
				step = 30;
				break;
			case ChCardType::SpecialSea2X:
				p.double_happiness_modifier(true);
				step = 17;
				break;
			case ChCardType::NormalAny:
				return { ActionType::None };
			default:
				return { ActionType::None };
			}
			chCardMap[card.cid] = 0u;
			discardChList.push_back(card.cid);
			sendState();
			sendHint(HintType::UseChCard, { p.pid, card.cid, step, fee });
			playerMove(p, true, step);
			p.career_select_modifier(!(card.chCardType == ChCardType::Holiday));
			return { ActionType::None };
		}
		else if (event[0] == 4) {
			p.retire_time_modifier(-1);
			playerMove(p, true, 3);
			return { ActionType::DefaultEnd };
		}
		else if (event[0] == 3) {
			const ExCard& card = CardDesk::exCards[event[1]];
			exCardMap[card.cid] = 0u;
			discardExList.push_back(card.cid);
			sendState();
			sendHint(HintType::UseExCard, { p.pid, card.cid });
			playerMove(p, false, card.step);
			return { ActionType::DefaultEnd };
		}
	}	
	case 42: {
		// 医生直接出院
		if (p.degree == DegreeType::Medicine) {
			return { 0 };
		}
		else if (event[0] == 1) {
			p.money_modifier(-p.salary / 2);
			int doctor = playerWithDegree(DegreeType::Medicine);
			if (doctor) players.at(doctor).money_modifier(p.salary / 2);
			return { 0 };
		}
		else if (event[0] == 2) {
			int rollNum = roll(2);
			playerMove(p, false, rollNum <= 5 ? rollNum : 0);
			return { ActionType::DefaultEnd };
		}
	}
	case 43: {
		if (event[0] == 1) {
			int rollNum = roll(2);
			if (rollNum <= 7)
				p.happiness_modifier(2);
			else
				playerMove(p, false, rollNum);
			return { ActionType::DefaultEnd };
		}
		else if (event[0] == 2) {
			return { 0 };
		}
	}
	case 44: {
		if (event[0] == 1) {
			p.money_modifier(-p.money / 2);
			return { 0 };
		}
		else if (event[0] == 2) {
			int rollNum = roll(2);
			playerMove(p, false, rollNum == 5 || rollNum == 7 || rollNum % 2 == 0 ? rollNum : 0);
			return { ActionType::DefaultEnd };
		}
	}
	case 100: {
		p.money_modifier(p.position->params[0]);
		p.salary_modifier(p.position->params[1]);
		p.happiness_modifier(p.position->params[2] * (p.doubleHappiness ? 2 : 1));
		p.reputation_modifier(p.position->params[3]);
		for (int i = 0; i < p.position->params[4]; ++i) drawCard(true, p.pid);
		for (int i = 0; i < p.position->params[5]; ++i) drawCard(false, p.pid);
		return { ActionType::None };
	}
	case 1:
		p.money_modifier(p.salary);
		return { ActionType::None };
	case 2:
		return { ActionType::None };
	case 3:
		return { ActionType::None };
	case 4:
		return { ActionType::None };
	case 5:
		if (event[0] == 1) {
			p.money_modifier(-4000);
			p.reputation_modifier(4);
		}
		else if (event[0] == 2) {
			p.money_modifier(-8000);
			p.reputationGuard = (std::max)(4, p.reputationGuard);
			p.reputation_modifier(8);
		}
		else if (event[0] == 3) {
			p.money_modifier(-12000);
			p.reputationGuard = 8;
			p.reputation_modifier(12);
		}
		return { ActionType::None };
	case 6:
		if (event[0] == 1) {
			if (!(p.degree == DegreeType::Science || p[CareerType::Moon] > 0)) {
				p.money_modifier(-5000);
			}
			p.career_select_modifier(true);
		}
		return { ActionType::None };
	case 7:
		if (event[0] == 1) {
			p.money_modifier(-2000);
			p.happiness_modifier(4);
		}
		else if (event[0] == 2) {
			p.money_modifier(-8000);
			p.happiness_modifier(8);
			drawCard(true, p.pid);
		}
		else if (event[0] == 3) {
			p.money_modifier(-16000);
			p.happiness_modifier(14);
			drawCard(true, p.pid);
			drawCard(true, p.pid);
		}
		return { ActionType::None };
	case 8:
		if (event[0] == 1) {
			if (!(p.degree == DegreeType::Engineering || p[CareerType::Miner] > 0)) {
				p.money_modifier(-MINING_FEE);
			}
			p.career_select_modifier(true);
		}
		return { ActionType::None };
	case 9:
		if (event[0] == 1) {
			p.money_modifier(1000 * roll(1) - 3000);
		}
		return { ActionType::None };
	case 10:
		p.money_modifier(-p.money / 4);
		return { ActionType::None };
	case 11:
		if (event[0] == 1) {
			if (!(p.degree != DegreeType::None || p[CareerType::Company] > 0)) {
				p.money_modifier(-500);
			}
			p.career_select_modifier(true);
		}
		return { ActionType::None };
	case 12:
		if (event[0] == 1) {
			p.money_modifier(-3000);
			p.happiness_modifier(roll(1));
		}
		else if (event[0] == 2) {
			p.money_modifier(-6000);
			p.happiness_modifier(roll(2));
		}
		return { ActionType::None };
	case 13:
		if (event[0] == 1) {
			if (!(p[CareerType::Sea] > 0)) {
				p.money_modifier(-100);
			}
			p.career_select_modifier(true);
		}
		return { ActionType::None };
	case 14:
		if (p.salary <= 3000)
			p.money_modifier(-p.salary / 10);
		else if (p.salary < 10000)
			p.money_modifier(-p.salary / 2);
		else
			p.money_modifier(-p.salary * 9 / 10);
		return { ActionType::None };
	case 15:
		if (event[0] == 1) {
			if (!(p[CareerType::Farmer] > 0)) {
				p.money_modifier(-1000);
			}
			p.career_select_modifier(true);
		}
		return { ActionType::None };
	case 16:
		if (event[0] == 1) {
			p.money_modifier(-p.salary);
			p.happiness_modifier(p.salary / 1000);
			if (p.salary > 0) drawCard(true, p.pid);
		}
		else if (event[0] == 2) {
			p.happiness_modifier(-1);
		}
		return { ActionType::None };
	case 17:
		if (event[0] == 1) {
			if (p.degree == DegreeType::None) {
				p.money_modifier(-TUITION);
				p.career_select_modifier(true);
			}
			else {
				return { 0 };
			}
		}
		return { ActionType::None };
	case 18:
		if (event[0] == 1) {
			if (!(p[CareerType::Movie] > 0)) {
				p.money_modifier(-1000);
			}
			p.career_select_modifier(true);
		}
		return { ActionType::None };
	case 19:
		p.money_modifier(-p.money * roll(1) / 10);
		return { ActionType::None };
	case 20:
		if (event[0] == 1) {
			if (!(p.degree == DegreeType::Law || p[CareerType::Politic] > 0)) {
				p.money_modifier(-3000);
			}
			p.career_select_modifier(true);
		}
		return { ActionType::None };
	case 21:
		p.money_modifier(-p.salary / 2);
		return { ActionType::None };
	case 22:
		p.reputation_modifier(-p.reputation);
		return { ActionType::None };
	case 23:
		p.money_modifier(-p.money);
		return { ActionType::None };
	case 24:
		p.reputation_modifier(10);
		playerMove(p, true, 2);
		return { ActionType::DefaultEnd };
	case 25:
		playerMove(p, false, roll(1));
		return { ActionType::DefaultEnd };
	case 26:
		if (event[0] == 1) {
			p.money_modifier(-5000);
			return { ActionType::None };
		}
		else {
			playerMove(p, true, 4);
			return { ActionType::DefaultEnd };
		}
	case 27:
		playerMove(p, true, 2);
		return { ActionType::DefaultEnd };
	case 28:
		p.salary_modifier(-p.salary / 2);
		return { ActionType::None };
	case 29:
		p.reputation_modifier(10);
		p.happiness_modifier(-p.happiness);
		return { ActionType::None };
	case 30:
		p.salary_modifier(1000 * roll(1));
		return { ActionType::None };
	case 31:
		playerMove(p, true, 4);
		return { ActionType::DefaultEnd };
	case 32:
		p.reputation_modifier(-p.reputation / 2);
		return { ActionType::None };
	case 33:
		playerMove(p, true, 2);
		return { ActionType::DefaultEnd };
	case 34:
		p.money_modifier(1000 * roll(1));
		return { ActionType::None };
	case 35:
		p.cant_move_modifier(true);
		return { ActionType::None };
	case 36:
		p.cant_move_modifier(true);
		return { ActionType::None };
	case 37:
		playerMove(p, true, 4);
		return { ActionType::DefaultEnd };
	case 38:
		p.salary_modifier(-p.salary / 2);
		return { ActionType::None };
	case 39:
		p.cant_move_modifier(true);
		return { ActionType::None };
	case 40:
		p.money_modifier(1000 * roll(1));
		return { ActionType::None };
	case 41:
		p.money_modifier(-p.money / 2);
		return { ActionType::None };
	case 45:
		p.degree_modifier((DegreeType)event[0]);
		p.salary_modifier(p.degree == DegreeType::Normal ? 2000 : 1000);
		return { ActionType::None };
	default:
		return { ActionType::None };
	}
}

// A targeted decision is resolved in the active player's turn. The other
// player never has to acknowledge it, including when they are offline.
void TableInstance::careerChoice(Player& p, int eid) {
	const bool alternate = event[0] == 2;
	switch (eid) {
	case LunarMission:
		if (!alternate) p.salary_modifier(2000);
		else if (roll(1) >= 4) p.reputation_modifier(10);
		else p.cant_move_modifier(true);
		break;
	case Prospect:
		drawCard(true, p.pid);
		if (!alternate) p.money_modifier(3000);
		else if (roll(1) >= 4) p.money_modifier(7000);
		break;
	case Film:
		if (!alternate) p.reputation_modifier(6);
		else {
			auto& partner = players.at(event[1]);
			p.money_modifier(4000);
			p.reputation_modifier(4);
			partner.reputation_modifier(2);
			sendHint(HintType::Collaboration, {p.pid, partner.pid});
		}
		break;
	case Debate:
		if (!alternate) {
			drawCard(true, p.pid);
			drawCard(true, p.pid);
		} else {
			auto& rival = players.at(event[1]);
			bool won = roll(1) >= 4;
			if (won) {
				p.reputation_modifier(8);
				rival.reputation_modifier(-3);
			} else rival.reputation_modifier(2);
			sendHint(HintType::Debate, {p.pid, rival.pid, won});
		}
		break;
	case Treasure:
		if (!alternate) p.money_modifier(1000 * roll(1));
		else {
			drawCard(false, p.pid);
			drawCard(false, p.pid);
		}
		break;
	case Harvest:
		if (!alternate) p.money_modifier(3000);
		else if (roll(1) >= 3) p.money_modifier(6000);
		break;
	case Investment:
		if (!alternate) p.money_modifier(2000);
		else p.salary_modifier(1000);
		break;
	}
}

int TableInstance::playerScore(const Player& p) const {
	return
		p.money / 1000 * settings.getScorePerKMoney() +
		p.happiness * settings.getScorePerHappiness() +
		p.reputation * settings.getScorePerReputation();
}

void TableInstance::playerInit(Player& p) {
	p.position = MapPoint::getStart();
	p.degree = DegreeType::None;
	p.retireTimes = 0;
	p.careerInfo = Player::careerTemplate;
	p.money = settings.getStartMoney();
	p.happiness = settings.getStartHappiness();
	p.reputation = settings.getStartReputation();
	p.salary = settings.getStartSalary();
	p.doubleHappiness = false;
	p.careerSelect = false;
	p.cantMove = false;
}

void TableInstance::playerBankrupt(Player& p) {
	p.reputationGuard = 0;
	p.position = MapPoint::getStart();
	p.money = settings.getStartMoney();
	p.happiness = settings.getStartHappiness();
	p.reputation = settings.getStartReputation();
	p.salary = settings.getStartSalary();
	p.doubleHappiness = false;
	p.careerSelect = false;
	p.cantMove = false;
	sendState();
}

void TableInstance::playerMove(Player& p, bool leap, int step) {
	if (leap) {
		while (p.position != MapHelper::getPoint(step)) {
			if (p.careerSelect) {
				p.position_modifier(p.position->next_entry());
				p.career_select_modifier(false);
			}
			else {
				p.position_modifier(p.position->next());
			}

			if (p.doubleHappiness && p.position->nid == 31) {
				p.double_happiness_modifier(false);
			}

			pauseFor(settings.getSpeed() >= 3 ? (std::min)(35, moveIntervalInMilliseconds) : moveIntervalInMilliseconds);
		}
	}
	else {
		for (int i = 0; i < step; ++i) {
			if (p.careerSelect) {
				p.position_modifier(p.position->next_entry());
				p.career_select_modifier(false);
			}
			else {
				if (p.position->next()->exit && p.position->pointType == PointType::Career) {
					if (p.position->nid == 13) {
						while (true) {
							p.state == PlayerState::Robot ? oneTimeRequestRobot(p.pid, EVENT_GRADUATE) : oneTimeRequest(p.pid, EVENT_GRADUATE);
							if (checkEvents(EVENT_GRADUATE)) {
								handleEvents(EVENT_GRADUATE);
								break;
							}
							sendHint(HintType::ResponseError, { p.pid });
						}
					}
					else {
						CareerType type = CareerType::Sea;
						switch (p.position->nid)
						{
						case 19:
							type = CareerType::Moon; break;
						case 8:
							type = CareerType::Miner; break;
						case 11:
							type = CareerType::Movie; break;
						case 29:
							type = CareerType::Politic; break;
						case 32:
							type = CareerType::Sea; break;
						case 15:
							type = CareerType::Company; break;
						case 23:
							type = CareerType::Farmer; break;
						default: break;
						}
						p.career_increment(type);
						if (p[type] <= 3) drawCard(true, p.pid);
						if (p[type] == 3) p.retire_time_modifier(1);
					}
				}

				p.position_modifier(p.position->next());

				if (p.position == MapPoint::getStart()) {
					p.money_modifier(p.salary);
					if (p.dividend()) {
						p.money_modifier(p.dividend());
						sendHint(HintType::Dividend, {p.pid, p.dividend()});
					}
				}
			}

			if (p.doubleHappiness && p.position->nid == 31) {
				p.double_happiness_modifier(false);
			}

			pauseFor(moveIntervalInMilliseconds);
		}
	}

	sendHint(HintType::Land, { p.pid, p.position->pid });
	if (p.position == MapPoint::getHoliday()) {
		p.happiness_modifier(4);
	}
}

int TableInstance::playerWithDegree(DegreeType degree) const {
	auto it = find_if(players.begin(), players.end(), [degree](const auto& p) { return p.second.degree == degree; });
	return it == players.end() ? 0u : it->first;
}

void TableInstance::oneTimeRequest(int pid, int eid) {
	event.eventReset();
	pendingEvent = eid;
	decisionId = decisionId == INT32_MAX ? 1 : decisionId + 1;

	send(pid, { unordered_map<string, json> {
		{ "PT", { (int)PacketTypeServer::PlayerRequest } },
		{ "D", { unordered_map<string, json> { { "E", { eid } }, { "Q", decisionId } } } }
	} });

	auto tpStart = chrono::steady_clock::now();

	while (!event) {
		pauseFor(waitingIntervalInMilliseconds);
		if (event) break;
		
		auto tp = chrono::steady_clock::now();
		
		if (players.at(pid).state == PlayerState::HumanLeft) {
			if (chrono::duration_cast<chrono::milliseconds>(tp - tpStart).count() > maximumWaitingTimeInMillisecondsForAutoPlayer) {
				eventSetDefault(pid, eid);
			}
		}

		if (chrono::duration_cast<chrono::milliseconds>(tp - tpStart).count() > maximumWaitingTimeInMilliseconds) {
			eventSetDefault(pid, eid);
			sendTimeout(pid);			
			players.at(pid).state = PlayerState::HumanLeft;
			send(pid, { unordered_map<string, json> {
				{ "PT", { (int)PacketTypeServer::PlayerSetAutoAcknowledge } },
				{ "AUTO", { true } }
			} });
		}
	}

	pendingEvent = -1;
	send(pid, { unordered_map<string, json> {
		{ "PT", { (int)PacketTypeServer::PlayerAcknowlege } }
	} });
}

void TableInstance::oneTimeRequestRobot(int pid, int eid) {
	if (moveIntervalInMilliseconds > 0) pauseFor(30);
	event.eventReset();
	eventSetDefault(pid, eid);
}

void TableInstance::sendTimeout(int pid) const {
	send(pid, { unordered_map<string, json> {
		{ "PT", { (int)PacketTypeServer::PlayerTimeout } },
	} });
}

void TableInstance::sendState() const {
	json data(unordered_map<string, json> {
		{ "PT", { (int)PacketTypeServer::TableSync } },
		{ "D", capture() }
	});

	for (auto it = players.cbegin(); it != players.cend(); ++it) {
		send(it->first, data);
	}
}

void TableInstance::sendHint(HintType hintType, initializer_list<int64_t> param) const {
	vector<json> params;
	for (const int64_t* p = param.begin(); p != param.end(); ++p) {
		params.emplace_back(*p);
	}

	json data(unordered_map<string, json> {
		{ "PT", { (int)PacketTypeServer::RoomHint } },
		{ "D", { unordered_map<string, json> { { "HT", { (int)hintType } }, { "LI", { params } } } } }
	});

	for (auto it = players.cbegin(); it != players.cend(); ++it) {
		send(it->first, data);
	}
}

void TableInstance::cardListInit() {
	chCardMap.clear();
	exCardMap.clear();
	for (const ChCard& card : CardDesk::chCards)
		chCardMap.emplace(card.cid, 0u);
	for (const ExCard& card : CardDesk::exCards)
		exCardMap.emplace(card.cid, 0u);
	currentExList.clear();
	currentChList.clear();
	discardExList.clear();
	discardChList.clear();
	for (auto it = chCardMap.cbegin(); it != chCardMap.cend(); ++it)
		currentChList.push_back(it->first);
	for (auto it = exCardMap.cbegin(); it != exCardMap.cend(); ++it)
		currentExList.push_back(it->first);
	cardListRoll(currentChList);
	cardListRoll(currentExList);
}

void TableInstance::cardListRoll(vector<int>& rolledList) {
	if (rolledList.empty()) return;
	random_device rd; mt19937 mt_rand(rd());
	for (size_t i = rolledList.size() - 1; i > 0; --i) {
		swap(rolledList[i], rolledList[mt_rand() % (i + 1)]);
	}
}

void TableInstance::drawCard(bool exp, int owner) {
	auto& deck = exp ? currentExList : currentChList;
	auto& discard = exp ? discardExList : discardChList;
	auto& owners = exp ? exCardMap : chCardMap;
	if (deck.empty()) {
		deck.swap(discard);
		cardListRoll(deck);
	}
	if (deck.empty()) {
		sendHint(exp ? HintType::CardRunOutEx : HintType::CardRunOutCh, { owner });
		return;
	}
	int cid = deck.back();
	deck.pop_back();
	owners.at(cid) = owner;
	sendState();
	sendHint(exp ? HintType::DrawCardEx : HintType::DrawCardCh, { owner, cid });
}

vector<json> TableInstance::collect(bool exp, int owner) const {
	vector<json> result;
	if (exp) {
		for (auto it = exCardMap.cbegin(); it != exCardMap.cend(); ++it) {
			if (it->second == owner) {
				result.emplace_back(it->first);
			}
		}
	}
	else {
		for (auto it = chCardMap.cbegin(); it != chCardMap.cend(); ++it) {
			if (it->second == owner) {
				result.emplace_back(it->first);
			}
		}
	}
	return result;
}

constexpr auto MONEY_FACTOR = 100;
constexpr auto NON_MONEY_FACTOR = 120;

/* Simple AI Module */
void TableInstance::eventSetDefault(int pid, int eid) {
	const Player& p = players.at(pid);

	switch (eid)
	{
	case 0: {
		// Spend a step card only for a known scoring square. Prefer the best
		// weighted gain and include salary for crossing the starting square.
		int bestGain = 0, bestCard = -1;
		for (const auto& card : CardDesk::exCards) {
			if (exCardMap.at(card.cid) != pid) continue;
			const MapPoint* dest = p.position;
			int cash = 0;
			for (int i = 0; i < card.step; ++i) {
				dest = i == 0 && p.careerSelect ? dest->next_entry() : dest->next();
				if (dest == MapPoint::getStart()) cash += p.salary + p.dividend();
			}
			int happy = 0, reputation = 0;
			switch (dest->eid_end) {
			case 1: cash += p.salary; break;
			case 3: happy = 4; break;
			case Prospect: case Harvest: cash += 3000; break;
			case Treasure: cash += 3500; break;
			case Investment: cash += 2000; break;
			case Film: reputation = 6; break;
			case Debate: reputation = 4; break;
			case 100:
				cash += dest->params[0];
				happy = dest->params[2] * (p.doubleHappiness ? 2 : 1);
				reputation = dest->params[3];
				break;
			default: continue;
			}
			int gain = ((p.money + cash) / 1000 - p.money / 1000) * settings.getScorePerKMoney()
				+ happy * settings.getScorePerHappiness() + reputation * settings.getScorePerReputation();
			if (p.money + cash >= 0 && gain > bestGain) {
				bestGain = gain;
				bestCard = card.cid;
			}
		}
		if (bestCard >= 0) {
			event.eventSet(vector<int>{3, bestCard});
			break;
		}
		if (!p.careerSelect && p.position->pointType != PointType::Career) {
			int bestValue = 0;
			vector<int> choice;
			for (const auto& card : CardDesk::chCards) {
				if (chCardMap.at(card.cid) != pid) continue;
				auto type = card.chCardType;
				if (type == ChCardType::NormalAny) {
					type = p.degree == DegreeType::None && p.money >= TUITION ?
						ChCardType::NormalStudy : ChCardType::NormalSea;
				}
				// Graduates can otherwise redraw the same study cards forever.
				if (type == ChCardType::NormalStudy && p.degree != DegreeType::None) continue;
				int fee = cardFee(p, type);
				if (p.money < fee) continue;
				// Prefer free routes and keep a cash reserve for the next turn.
				int value = 3 * settings.getScorePerKMoney();
				if (type == ChCardType::Holiday || type == ChCardType::SpecialSea2X)
					value = 4 * settings.getScorePerHappiness();
				if (type == ChCardType::NormalStudy && p.degree == DegreeType::None)
					value += 2 * settings.getScorePerKMoney();
				value -= ((fee + 999) / 1000) * settings.getScorePerKMoney();
				if (fee && p.money - fee < 1000) value -= 3;
				if (value > bestValue) {
					bestValue = value;
					choice = {2, card.cid, (int)type};
				}
			}
			if (!choice.empty()) {
				event.eventSet(move(choice));
				break;
			}
		}
		event.eventSet(vector<int>{1});
		break;
	}
	case 5:
		if (p.money >= 12000 && 12 * NON_MONEY_FACTOR * settings.getScorePerReputation() >= 12 * MONEY_FACTOR * settings.getScorePerKMoney())
			event.eventSet(vector<int> { 3 });
		else if (p.money >= 8000 && 8 * NON_MONEY_FACTOR * settings.getScorePerReputation() >= 8 * MONEY_FACTOR * settings.getScorePerKMoney())
			event.eventSet(vector<int> { 2 });
		else if (p.money >= 4000 && 4 * NON_MONEY_FACTOR * settings.getScorePerReputation() >= 4 * MONEY_FACTOR * settings.getScorePerKMoney())
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 4 });
		break;
	case 6:
		if (p.degree == DegreeType::Science || p.careerInfo.at(CareerType::Moon) > 0 || p.money >= 5000)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 2 });
		break;
	case 7:
		if (p.money >= 16000 && 14 * NON_MONEY_FACTOR * settings.getScorePerHappiness() >= 16 * MONEY_FACTOR * settings.getScorePerKMoney())
			event.eventSet(vector<int> { 3 });
		else if (p.money >= 8000 && 8 * NON_MONEY_FACTOR * settings.getScorePerHappiness() >= 8 * MONEY_FACTOR * settings.getScorePerKMoney())
			event.eventSet(vector<int> { 2 });
		else if (p.money >= 2000 && 4 * NON_MONEY_FACTOR * settings.getScorePerHappiness() >= 2 * MONEY_FACTOR * settings.getScorePerKMoney())
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 4 });
		break;
	case 8:
		if (p.degree == DegreeType::Engineering || p.careerInfo.at(CareerType::Miner) > 0 || p.money >= MINING_FEE)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 2 });
		break;
	case 9:
		if (p.money >= 3000)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 2 });
		break;
	case 11:
		if (!(p.degree == DegreeType::None) || p.careerInfo.at(CareerType::Company) > 0 || p.money >= 500)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 2 });
		break;
	case 12:
		if (p.money >= 6000 && 7 * NON_MONEY_FACTOR * settings.getScorePerHappiness() >= 6 * MONEY_FACTOR * settings.getScorePerKMoney())
			event.eventSet(vector<int> { 2 });
		else if (p.money >= 3000 && 4 * NON_MONEY_FACTOR * settings.getScorePerHappiness() >= 3 * MONEY_FACTOR * settings.getScorePerKMoney())
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 3 });
		break;
	case 13:
		if (p.careerInfo.at(CareerType::Sea) > 0 || p.money >= 100)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 2 });
		break;
	case 15:
		if (p.careerInfo.at(CareerType::Farmer) > 0 || p.money >= 1000)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 2 });
		break;
	case 16: {
		int cost = (p.money / 1000 - (p.money - p.salary) / 1000) * settings.getScorePerKMoney();
		int benefit = (p.salary / 1000 + (p.happiness > 0 ? 1 : 0)) * settings.getScorePerHappiness();
		event.eventSet(vector<int>{p.money >= p.salary && benefit > cost ? 1 : 2});
		break;
	}
	case 17: 
		if (p.degree != DegreeType::None || p.money >= TUITION)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 2 });
		break;
	case 18:
		if (p.careerInfo.at(CareerType::Movie) > 0 || p.money >= 1000)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 2 });
		break;
	case 20:
		if (p.degree == DegreeType::Law || p.careerInfo.at(CareerType::Politic) > 0 || p.money >= 3000)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 2 });
		break;
	case 26:
		if (p.money >= 5000)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 2 });
		break;
	case 42:
		if (p.money >= p.salary / 2)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 2 });
		break;
	case Film:
	case Debate: {
		const Player* target = nullptr;
		for (const auto& kv : players) {
			const Player& other = kv.second;
			if (other.pid == pid) continue;
			if (!target || (eid == Film ? playerScore(other) < playerScore(*target)
				: playerScore(other) > playerScore(*target))) target = &other;
		}
		bool cooperate = target && 4 * settings.getScorePerKMoney() > 2 * settings.getScorePerReputation()
			&& playerScore(*target) + 2 * settings.getScorePerReputation() < settings.getScoreTarget();
		bool challenge = target && (target->reputation > target->reputationGuard ||
			settings.getScorePerReputation() > settings.getScorePerKMoney());
		if (eid == Film ? cooperate : challenge) event.eventSet(vector<int>{2, target->pid});
		else event.eventSet(vector<int>{1});
		break;
	}
	case LunarMission:
		event.eventSet(vector<int>{playerScore(p) * 2 >= settings.getScoreTarget() ||
			settings.getScorePerReputation() > settings.getScorePerKMoney() ? 2 : 1});
		break;
	case Harvest:
	case Prospect:
		event.eventSet(vector<int>{p.money < 1000 ||
			playerScore(p) + 3 * settings.getScorePerKMoney() >= settings.getScoreTarget() ? 1 : 2});
		break;
	case Treasure:
		event.eventSet(vector<int>{p.money >= 3000 && collect(false, pid).empty() ? 2 : 1});
		break;
	case Investment:
		event.eventSet(vector<int>{p.money < 1500 || playerScore(p) * 2 >= settings.getScoreTarget() ? 1 : 2});
		break;
	case 45:
		if (playerWithDegree(DegreeType::Medicine) == 0u)
			event.eventSet(vector<int> { 2 });
		else if (playerWithDegree(DegreeType::Science) == 0u)
			event.eventSet(vector<int> { 4 });
		else if (playerWithDegree(DegreeType::Engineering) == 0u)
			event.eventSet(vector<int> { 3 });
		else if (playerWithDegree(DegreeType::Law) == 0u)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 5 });
		break;
	case 43:
		event.eventSet(vector<int> { 2 });
		break;
	case 44:
		if (p.money <= p.salary)
			event.eventSet(vector<int> { 1 });
		else
			event.eventSet(vector<int> { 2 });
		break;
	case 1:
	case 2:
	case 3:
	case 4:
	case 10:
	case 14:
	case 19:
	case 21:
	case 22:
	case 23:
	case 24:
	case 25:
	case 27:
	case 28:
	case 29:
	case 30:
	case 31:
	case 32:
	case 33:
	case 34:
	case 35:
	case 36:
	case 37:
	case 38:
	case 39:
	case 40:
	case 41:
	case 100:
	default:
		event.eventSet(vector<int> { 1 });
		break;
	}
}

Action::operator bool() const {
	return !(actionType == ActionType::None);
}

Action::Action(ActionType actionType) :
	actionType(actionType),
	specialEventId(0) {
}

Action::Action(int eventId) :
	actionType(ActionType::Extra),
	specialEventId(eventId) {
}
