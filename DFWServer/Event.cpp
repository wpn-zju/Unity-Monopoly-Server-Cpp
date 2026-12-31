#include "Event.h"

using namespace std;

Event::operator bool() {
	return lock;
}

int Event::operator[](size_t index) const {
	if (index >= params.size()) {
		throw runtime_error("Event indexer overflow.");
	}
	else {
		return params[index];
	}
}

bool Event::eventSet(vector<int>&& parameters) {
	if (lock) {
		return false;
	}
	else {
		unique_lock<mutex> lk(mtx);
		lock = true;
		params = move(parameters);
		return true;
	}
}

bool Event::eventSet(vector<json>&& parameters) {
	if (parameters.empty() || parameters.size() > 3) return false;
	vector<int> values;
	for (const auto& value : parameters) {
		int64_t n = value.get_int();
		if (n < 0 || n > INT32_MAX) return false;
		values.push_back(static_cast<int>(n));
	}
	return eventSet(move(values));
}

void Event::eventReset() {
	unique_lock<mutex> lk(mtx);
	lock = false;
	params.clear();
}

Event::Event() : lock(false), mtx(), params() {

}

Event::~Event() {

}
