#pragma once
#include "GameInstance.h"
#include "MapHelper.h"
#include <algorithm>

// Read-only evaluation. Only visible opponent positions and scores matter.
// Dice probabilities are exact, tile values and the next turn are estimates.
class MovePlanner {
	const TableInstance& table;
	const Player& me;
	const int cash, happy, fame, score, target;
	int leader = 0;

	struct Path {
		const MapPoint* point;
		int money;
		bool doubled;
	};
	Path walk(Path path, bool enter, int steps) const {
		for (int i = 0; i < steps; ++i) {
			path.point = enter && !i ? path.point->next_entry() : path.point->next();
			if (path.point == MapPoint::getStart()) path.money += me.salary + me.dividend();
			if (path.point->nid == 31) path.doubled = false;
		}
		return path;
	}

	double collision(const MapPoint* tile) const {
		if (table.openingRound || tile->pointType == PointType::Corner) return 0;
		double bonus = 0;
		for (const auto& entry : table.players) {
			const auto& other = entry.second;
			if (other.pid == me.pid || other.position != tile || other.degree == DegreeType::Medicine) continue;
			bool first = table.playerScore(other) == leader;
			bonus += (first ? 1.8 : .5) * (me.persona == Persona::Rival ? 2.5 : 1);
		}
		return bonus;
	}

	double value(Path path, bool preview) const {
		auto tile = path.point;
		int money = path.money, joy = 0, rep = 0, raise = 0;
		double extra = 0;
		const bool bold = me.persona == Persona::Adventurer;
		switch (tile->eid_end) {
		case 1: money += me.salary; break;
		case 2: extra -= me.degree == DegreeType::Medicine ? 0 : 2; break;
		case 3: joy = 4; break;
		case 4: extra -= 2; break;
		case 7: if (money >= 2000) { money -= 2000; joy = 4; } break;
		case 9: extra += money >= 3000 ? .5 * cash : 0; break;
		case 10: money -= money / 4; break;
		case 14: money -= me.salary <= 3000 ? me.salary/10 : me.salary < 10000 ? me.salary/2 : me.salary*9/10; break;
		case 16: extra += money >= me.salary ? 1 : -happy; break;
		case 19: money -= money * 35 / 100; break;
		case 21: money -= me.salary/2; break;
		case 22: rep = -me.reputation; break;
		case 23: money = 0; break;
		case 24: rep = 10; extra -= 2; break;
		case 25: extra += 2; break;
		case 26: extra -= money >= 5000 ? 5 * cash : 2; break;
		case 27: case 31: case 33: case 35: case 36: case 37: case 39: extra -= 3; break;
		case 28: case 38: raise = -me.salary/2; break;
		case 29: joy = -me.happiness; rep = 10; break;
		case 30: raise = 3500; break;
		case 32: rep = -me.reputation/2; break;
		case 34: case 40: extra += 3.5 * cash; break;
		case 41: money -= money/2; break;
		case LunarMission: extra += bold || score * 3 >= target ? 5 * fame - 1.5 : 3 * cash; break;
		case Harvest: case Prospect: money += 3000; break;
		case Treasure: extra += 3.5 * cash; break;
		case Film: rep = 6; break;
		case Debate: extra += 4 * fame; break;
		case Investment: money += 2000; break;
		case 100: {
			const auto& a = tile->params;
			money += a[0]; raise = a[1]; joy = a[2] * (path.doubled ? 2 : 1); rep = a[3];
			extra += a[4] * 1.8 + a[5] * 1.3;
			break;
		}
		default:
			if (tile->entry) extra += tile->pid == 25 && me.persona == Persona::Scholar ? 4 : 1;
		}
		if (money < 0) return -30 - score;
		if (rep < 0) rep = (std::min)(0, rep + me.reputationGuard);
		int delta = (money / 1000 - me.money / 1000) * cash + joy * happy + rep * fame;
		if (preview) return delta + extra + raise * .001 * cash;
		if (score + delta >= target && score + delta > leader) return 100 + delta;
		const double horizon = (std::clamp)((target - (std::max)(score, leader)) / 40., 0., 1.);
		double pay = raise * .001 * cash * horizon * (me.persona == Persona::Merchant ? 2.1 : 1.35);
		double next = 0;
		if (horizon > 0 && tile->eid_start == 0 && !tile->entry) {
			// Discount the board position only. Do not pay this turn's salary twice.
			next = expected({tile, me.money, path.doubled}, false, true);
		}
		return delta + extra + pay + collision(tile) + .27 * horizon * next;
	}

	double expected(Path from, bool enter, bool preview) const {
		bool one = enter || from.point->pointType == PointType::Career;
		double total = 0;
		for (int n = one ? 1 : 2; n <= (one ? 6 : 12); ++n) {
			int ways = one ? 1 : 6 - std::abs(7 - n);
			total += ways * value(walk(from, enter, n), preview);
		}
		return total / (one ? 6 : 36);
	}

public:
	MovePlanner(const TableInstance& t, const Player& p)
		: table(t), me(p), cash(t.settings.getScorePerKMoney()), happy(t.settings.getScorePerHappiness()),
		fame(t.settings.getScorePerReputation()), score(t.playerScore(p)), target(t.settings.getScoreTarget()) {
		for (const auto& entry : t.players)
			if (entry.first != p.pid) leader = (std::max)(leader, t.playerScore(entry.second));
	}

	// At an entrance a player can decline the detour. Protect a winning score,
	// and avoid spending the last cash on an expensive, optional trip.
	bool enter(ChCardType route) const {
		int fee = cardFee(me, route);
		if (fee > me.money) return false;
		int cost = (me.money/1000 - (me.money - fee)/1000) * cash;
		if (score >= target && score - cost < target) return false;
		if (fee >= 3000 && me.money - fee < 1000 && me.persona != Persona::Adventurer) return false;
		if (score < target - 12 && leader < target - 12) return true;
		Path here{me.position, me.money, me.doubleHappiness};
		double outside = expected(here, false, true);
		double inside = expected(here, true, true) - cost;
		return inside >= outside;
	}

	std::vector<int> choose() const {
		Path start{me.position, me.money, me.doubleHappiness};
		double best = expected(start, me.careerSelect, false);
		std::vector<int> move{1};
		bool urgent = (std::max)(leader, score) >= target - 10;
		for (const auto& card : CardDesk::exCards) {
			if (table.exCardMap.at(card.cid) != me.pid) continue;
			double gain = value(walk(start, me.careerSelect, card.step), false) - (urgent ? 0 : .85);
			if (gain > best) { best = gain; move = {3, card.cid}; }
		}
		double beach = value({MapPoint::getHoliday(), me.money, false}, false);
		if (me.retireTimes && beach > best) { best = beach; move = {4}; }
		if (me.careerSelect || me.position->pointType == PointType::Career) return move;
		for (const auto& card : CardDesk::chCards) {
			if (table.chCardMap.at(card.cid) != me.pid) continue;
			bool wild = card.chCardType == ChCardType::NormalAny;
			int first = wild ? 0 : (int)card.chCardType;
			int end = wild ? (int)ChCardType::NormalAny : first + 1;
			for (int i = first; i < end; ++i) {
				auto type = static_cast<ChCardType>(i);
				if (type == ChCardType::NormalStudy && me.degree != DegreeType::None) continue;
				int fee = cardFee(me, type);
				if (fee > me.money) continue;
				auto entry = MapHelper::getPoint(cardDestination(type));
				double gain = beach;
				if (entry != MapPoint::getHoliday()) {
					gain = .78 * expected({entry, me.money, type == ChCardType::SpecialSea2X}, true, true);
					gain += collision(entry) - (me.money/1000 - (me.money-fee)/1000) * cash;
					if (fee && me.money - fee < 1000) gain -= 2;
					if (!urgent) {
						bool early = (std::max)(score, leader) < target / 2;
						if (early && entry->pid == 14 && me.dividend() < 2000 && me.salary < 5000)
							gain += (me.persona == Persona::Merchant ? 2 : 1) * cash;
						if (early && entry->pid == 25) gain += (me.persona == Persona::Scholar ? 2 : 1) * cash;
						if (entry->pid == 6 || entry->pid == 9)
							gain += me.persona == Persona::Adventurer ? 2.5 : 2.4;
						if (entry->pid == 30) gain += (me.persona == Persona::Rival ? 2 : 1.5) * fame;
					}
				}
				gain -= wild ? 1.3 : .4;
				if (gain > best) { best = gain; move = {2, card.cid, i}; }
			}
		}
		return move;
	}
};
