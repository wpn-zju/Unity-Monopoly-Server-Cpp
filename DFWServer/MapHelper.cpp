#include "MapHelper.h"

#include <string>
#include <vector>
#include <algorithm>
#include <sstream>
#include <fstream>
#include <stdexcept>
#include "Utility.h"

using namespace std;

unordered_map<int, MapPoint*> MapHelper::mapDic;

void MapHelper::mapSetup() {
	mapCleanup();
	
	ifstream mapData("Map.txt");
	string data;
	string line;
	if (mapData.is_open()) {
		while (getline(mapData, line)) {
			data += line + '\n';
		}
		mapData.close();
	}

	data.erase(remove(data.begin(), data.end(), '\r'), data.end());

	vector<string> vecStr = split(data, '\n');
	
	if (vecStr.size() < 2) throw runtime_error("Map.txt missing or empty in working directory");
	vecStr.erase(vecStr.begin());

	for (const auto& str : vecStr) if (!str.empty()) MapPoint::addEntry(str);
	for (const auto& entry : mapDic) {
		const auto& point = *entry.second;
		if (!mapDic.count(point.nid) || (point.entry && !mapDic.count(point.enid)) || point.params.size() < 6)
			throw runtime_error("Invalid map point " + to_string(entry.first));
	}
	getPoint(1);

	printf("MapData Loaded!\n");

	return;
}

void MapHelper::mapCleanup() {
	for (auto it = mapDic.begin(); it != mapDic.end(); ++it) {
		delete(it->second);
	}
	mapDic.clear();
}

const MapPoint* MapHelper::getPoint(int pid) {
	return mapDic.at(pid);
}
