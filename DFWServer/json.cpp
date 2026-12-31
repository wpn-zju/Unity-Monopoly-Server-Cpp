#include "json.h"

#include <algorithm>
#include <cctype>

using namespace std;

json::json() : json_type(value_type::Null), object(nullptr) {

}

json::json(bool value) : json_type(value_type::Boolean), object(new bool(value)) {

}

json::json(int8_t value) : json_type(value_type::Number), object(new int64_t(value)) {

}

json::json(int16_t value) : json_type(value_type::Number), object(new int64_t(value)) {

}

json::json(int32_t value) : json_type(value_type::Number), object(new int64_t(value)) {

}

json::json(int64_t value) : json_type(value_type::Number), object(new int64_t(value)) {

}

json::json(uint8_t value) : json_type(value_type::Number), object(new int64_t(value)) {

}

json::json(uint16_t value) : json_type(value_type::Number), object(new int64_t(value)) {

}

json::json(uint32_t value) : json_type(value_type::Number), object(new int64_t(value)) {

}

// Truncate
json::json(uint64_t value) : json_type(value_type::Number), object(new int64_t(min(value, static_cast<uint64_t>(INT64_MAX)))) {

}

json::json(const string& value) : json_type(value_type::String), object(new string(value)) {

};

json::json(string&& value) : json_type(value_type::String), object(new string(move(value))) {

}

json::json(const vector<json>& vec) : json_type(value_type::Array), object(new vector<json>(vec)) {

};

json::json(vector<json>&& vec) : json_type(value_type::Array), object(new vector<json>(move(vec))) {

}

json::json(const unordered_map<string, json>& value) : json_type(value_type::Object), object(new unordered_map<string, json>(value)) {

};

json::json(unordered_map<string, json>&& obj) : json_type(value_type::Object), object(new unordered_map<string, json>(move(obj))) {

}

json::json(value_type valueType, void* object) : json_type(valueType), object(object) {

}

namespace {
class Reader {
	const string& text;
	size_t pos = 0;

	void space() {
		while (pos < text.size() && string(" \r\n\t").find(text[pos]) != string::npos) ++pos;
	}
	bool take(char c) {
		space();
		if (pos == text.size() || text[pos] != c) return false;
		++pos;
		return true;
	}
	void expect(char c) {
		if (!take(c)) throw invalid_argument("Expected JSON delimiter");
	}
	string readString() {
		expect('"');
		size_t start = pos;
		// The wire format stores escaped strings for serialize() to relay verbatim.
		while (pos < text.size()) {
			unsigned char c = text.at(pos++);
			if (c == '"') return text.substr(start, pos - start - 1);
			if (c < 32) throw invalid_argument("Invalid control character");
			if (c != '\\') continue;
			char escape = text.at(pos++);
			if (escape == 'u') {
				for (int i = 0; i < 4; ++i)
					if (!isxdigit((unsigned char)text.at(pos++))) throw invalid_argument("Invalid escape");
			} else if (string("\"\\/bfnrt").find(escape) == string::npos) {
				throw invalid_argument("Invalid escape");
			}
		}
		throw invalid_argument("Missing closing quote");
	}
	json value(int depth) {
		if (depth > 32) throw invalid_argument("JSON nesting limit");
		if (take('{')) {
			unordered_map<string, json> object;
			if (!take('}')) {
				do {
					string key = readString();
					expect(':');
					object.emplace(move(key), value(depth + 1));
				} while (take(','));
				expect('}');
			}
			return json(move(object));
		}
		if (take('[')) {
			vector<json> array;
			if (!take(']')) {
				do { array.emplace_back(value(depth + 1)); } while (take(','));
				expect(']');
			}
			return json(move(array));
		}
		if (text.at(pos) == '"') return json(readString());
		if (!text.compare(pos, 4, "null")) { pos += 4; return {}; }
		if (!text.compare(pos, 4, "true")) { pos += 4; return json(true); }
		if (!text.compare(pos, 5, "false")) { pos += 5; return json(false); }
		size_t begin = pos;
		if (text.at(pos) == '-') ++pos;
		if (!isdigit((unsigned char)text.at(pos))) throw invalid_argument("Expected integer");
		if (text[pos] == '0') ++pos;
		else while (pos < text.size() && isdigit((unsigned char)text[pos])) ++pos;
		return json((int64_t)stoll(text.substr(begin, pos - begin)));
	}
public:
	explicit Reader(const string& text) : text(text) {}
	json parse() {
		json result = value(0);
		space();
		if (pos != text.size()) throw invalid_argument("Unexpected trailing data");
		return result;
	}
};
}

json json::create(const string& input) { return Reader(input).parse(); }

json json::create(const char* input) { return create(string(input)); }

json::json(const json& that) {
	this->json_type = that.json_type == value_type::Invalid ? value_type::Null : that.json_type;

	switch (this->json_type)
	{
	case value_type::Boolean:
		this->object = new bool(that.get_bool());
		break;
	case value_type::Number:
		this->object = new int64_t(that.get_int());
		break;
	case value_type::String:
		this->object = new string(that.get_string());
		break;
	case value_type::Array:
		this->object = new vector<json>();
		for (auto it = that.convert_vector()->cbegin(); it != that.convert_vector()->cend(); ++it) {
			this->convert_vector()->push_back(*it);
		}
		break;
	case value_type::Object:
		this->object = new unordered_map<string, json>();
		for (auto it = that.convert_object()->cbegin(); it != that.convert_object()->cend(); ++it) {
			this->convert_object()->insert({ it->first, it->second });
		}
		break;
	default:
		this->object = nullptr;
		break;
	}
}

json::json(json&& that) {
	this->json_type = that.json_type;
	this->object = that.object;

	that.json_type = value_type::Null;
	that.object = nullptr;
}

json& json::operator=(const json& that) {
	if (this == &that) return *this;
	this->release();

	this->json_type = that.json_type == value_type::Invalid ? value_type::Null : that.json_type;

	switch (this->json_type)
	{
	case value_type::Boolean:
		this->object = new bool(that.get_bool());
		break;
	case value_type::Number:
		this->object = new int64_t(that.get_int());
		break;
	case value_type::String:
		this->object = new string(that.get_string());
		break;
	case value_type::Array:
		this->object = new vector<json>();
		for (auto it = that.convert_vector()->cbegin(); it != that.convert_vector()->cend(); ++it) {
			this->convert_vector()->push_back(*it);
		}
		break;
	case value_type::Object:
		this->object = new unordered_map<string, json>();
		for (auto it = that.convert_object()->cbegin(); it != that.convert_object()->cend(); ++it) {
			this->convert_object()->insert({ it->first, it->second });
		}
		break;
	default:
		this->object = nullptr;
		break;
	}

	return *this;
}

json& json::operator=(json&& that) {
	if (this == &that) return *this;
	this->release();

	this->json_type = that.json_type;
	this->object = that.object;

	that.json_type = value_type::Null;
	that.object = nullptr;

	return *this;
}

string json::serialize() const {
	string output;

	switch (this->json_type)
	{
	case value_type::Boolean:
		output += this->get_bool() ? "true" : "false";
		break;
	case value_type::Number:
		output += to_string(this->get_int());
		break;
	case value_type::String:
		output += '"' + *this->convert_string() + '"';
		break;
	case value_type::Array: {
		output += '[';
		auto it = this->convert_vector()->cbegin();
		while (it != this->convert_vector()->cend()) {
			output += it->serialize();
			if (++it == this->convert_vector()->cend())
				break;
			output += ',';
		}
		output += ']';
		break;
	}
	case value_type::Object: {
		output += '{';
		auto it = this->convert_object()->cbegin();
		while (it != this->convert_object()->cend()) {
			output += '"' + it->first + '"';
			output += ':';
			output += it->second.serialize();
			if (++it == this->convert_object()->cend())
				break;
			output += ',';
		}
		output += '}';
		break;
	}
	default:
		output += "null";
		break;
	}

	return output;
}

void json::release() {
	switch (this->json_type)
	{
	case value_type::Boolean:
		delete (bool*)(this->object);
		break;
	case value_type::Number:
		delete (int64_t*)(this->object);
		break;
	case value_type::String:
		delete (this->convert_string());
		break;
	case value_type::Array:
		delete (this->convert_vector());
		break;
	case value_type::Object:
		delete (this->convert_object());
		break;
	default:
		break;
	}

	this->json_type = value_type::Null;
	this->object = nullptr;
}

json::~json() {
	this->release();
}

value_type json::get_type() const {
	return this->json_type;
}

bool json::get_bool() const {
	if (this->json_type != value_type::Boolean) {
		throw runtime_error("Invalid calling json::get_bool(), source: " + serialize());
	}

	return *static_cast<bool*>(this->object);
}

int64_t json::get_int() const {
	if (this->json_type != value_type::Number) {
		throw runtime_error("Invalid calling json::get_int(), source: " + serialize());
	}

	return *static_cast<int64_t*>(this->object);
}

// Returning Object - Copy needed
string json::get_string() const {
	if (this->json_type != value_type::String) {
		throw runtime_error("Invalid calling json::get_string(), source: " + serialize());
	}

	return *static_cast<string*>(this->object);
}

// Returning Object - Copy needed
vector<json> json::get_vector() const {
	if (this->json_type != value_type::Array) {
		throw runtime_error("Invalid calling json::get_vector(), source: " + serialize());
	}

	return *static_cast<vector<json>*>(this->object);
}

// Returning Object - Copy needed
unordered_map<string, json> json::get_object() const {
	if (this->json_type != value_type::Object) {
		throw runtime_error("Invalid calling json::get_object(), source: " + serialize());
	}

	return *static_cast<unordered_map<string, json>*>(this->object);
}

// Returning Pointer - Copy free
const string* json::convert_string() const {
	if (this->json_type != value_type::String) {
		throw runtime_error("Invalid calling json::convert_string(), source: " + serialize());
	}

	return static_cast<string*>(this->object);
}

// Returning Pointer - Copy free
const vector<json>* json::convert_vector() const {
	if (this->json_type != value_type::Array) {
		throw runtime_error("Invalid calling json::convert_vector(), source: " + serialize());
	}

	return static_cast<vector<json>*>(this->object);
}

// Returning Pointer - Copy free
const unordered_map<string, json>* json::convert_object() const {
	if (this->json_type != value_type::Object) {
		throw runtime_error("Invalid calling json::convert_object(), source: " + serialize());
	}

	return static_cast<unordered_map<string, json>*>(this->object);
}

// Returning Pointer - Copy free
string* json::convert_string() {
	if (this->json_type != value_type::String) {
		throw runtime_error("Invalid calling json::convert_string(), source: " + serialize());
	}

	return static_cast<string*>(this->object);
}

// Returning Pointer - Copy free
vector<json>* json::convert_vector() {
	if (this->json_type != value_type::Array) {
		throw runtime_error("Invalid calling json::convert_vector(), source: " + serialize());
	}

	return static_cast<vector<json>*>(this->object);
}

// Returning Pointer - Copy free
unordered_map<string, json>* json::convert_object() {
	if (this->json_type != value_type::Object) {
		throw runtime_error("Invalid calling json::convert_object(), source: " + serialize());
	}

	return static_cast<unordered_map<string, json>*>(this->object);
}

// Ver 2.0
json& json::operator[](size_t index) {
	if (this->json_type == value_type::Array) {
		if (index >= 0 && index < this->convert_vector()->size()) {
			return (*this->convert_vector())[index];
		}

		throw runtime_error("Invalid index, want to get: " + to_string(index) + ", actual size: " + to_string(this->convert_vector()->size()));
	}

	throw runtime_error("You can not call integer-indexer for a non-array json, source: " + serialize());
}

json& json::operator[](const string& index) {
	if (this->json_type == value_type::Object) {
		return (*this->convert_object())[index];
	}

	throw runtime_error("You can not call string-indexer for a non-object json, source: " + serialize());
}

json& json::operator[](string&& index) {
	if (this->json_type == value_type::Object) {
		return (*this->convert_object())[index];
	}

	throw runtime_error("You can not call string-indexer for a non-object json, source: " + serialize());
}

const json& json::operator[](size_t index) const {
	if (this->json_type == value_type::Array) {
		if (index >= 0 && index < this->convert_vector()->size()) {
			return (*this->convert_vector())[index];
		}

		throw runtime_error("Invalid index, want to get: " + to_string(index) + ", actual size: " + to_string(this->convert_vector()->size()));
	}

	throw runtime_error("You can not call integer-indexer for a non-array json, source: " + serialize());
}

const json& json::operator[](const string& index) const {
	if (this->json_type == value_type::Object) {
		return (*this->convert_object()).at(index);
	}

	throw runtime_error("You can not call string-indexer for a non-object json, source: " + serialize());
}

const json& json::operator[](string&& index) const {
	if (this->json_type == value_type::Object) {
		return (*this->convert_object()).at(index);
	}

	throw runtime_error("You can not call string-indexer for a non-object json, source: " + serialize());
}

void json::push_back(const json& that) {
	if (this->json_type == value_type::Array) {
		this->convert_vector()->push_back(that);
		return;
	}

	throw runtime_error("You can not call json::push_back(const json&) for a non-array json, source: " + serialize());
}

void json::emplace_back(json&& that) {
	if (this->json_type == value_type::Array) {
		this->convert_vector()->emplace_back(that);
		return;
	}

	throw runtime_error("You can not call json::emplace_back(json&&) for a non-array json, source: " + serialize());
}

void json::insert(const string& key, const json& that) {
	if (this->json_type == value_type::Object) {
		this->convert_object()->insert(pair<string, json>(key, that));
		return;
	}

	throw runtime_error("You can not call json::insert(const std::string& key, const json& that) for a non-object json, source: " + serialize());
}

void json::insert(const string& key, json&& that) {
	if (this->json_type == value_type::Object) {
		this->convert_object()->insert(pair<string, json>(key, move(that)));
		return;
	}

	throw runtime_error("You can not call json::insert(const std::string& key, json&& that) for a non-object json, source: " + serialize());
}

void json::insert(string&& key, const json& that) {
	if (this->json_type == value_type::Object) {
		this->convert_object()->insert(pair<string, json>(move(key), that));
		return;
	}

	throw runtime_error("You can not call json::insert(std::string&& key, const json& that) for a non-object json, source: " + serialize());
}

void json::insert(string&& key, json&& that) {
	if (this->json_type == value_type::Object) {
		this->convert_object()->insert(std::make_pair(move(key), move(that)));
		return;
	}

	throw runtime_error("You can not call json::insert(std::string&& key, json&& that) for a non-object json, source: " + serialize());
}
