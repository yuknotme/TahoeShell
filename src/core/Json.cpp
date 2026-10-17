#include "core/Json.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace tahoe {

namespace {

const Json kNull;

struct Parser {
    const char* p;
    const char* end;
    std::string err;

    void skipWs() {
        for (;;) {
            while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
            if (p + 1 < end && p[0] == '/' && p[1] == '/') {
                while (p < end && *p != '\n') ++p;
            } else if (p + 1 < end && p[0] == '/' && p[1] == '*') {
                p += 2;
                while (p + 1 < end && !(p[0] == '*' && p[1] == '/')) ++p;
                p = p + 2 <= end ? p + 2 : end;
            } else {
                break;
            }
        }
    }

    bool fail(const char* what) {
        if (err.empty()) err = what;
        return false;
    }

    static void appendUtf8(std::string& s, unsigned cp) {
        if (cp < 0x80) s += (char)cp;
        else if (cp < 0x800) { s += (char)(0xC0 | (cp >> 6)); s += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
        else { s += (char)(0xF0 | (cp >> 18)); s += (char)(0x80 | ((cp >> 12) & 0x3F)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
    }

    bool parseString(std::string& out) {
        if (*p != '"') return fail("expected string");
        ++p;
        while (p < end && *p != '"') {
            char c = *p++;
            if (c == '\\' && p < end) {
                char e = *p++;
                switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    if (end - p < 4) return fail("bad \\u");
                    unsigned cp = (unsigned)strtoul(std::string(p, p + 4).c_str(), nullptr, 16);
                    p += 4;
                    if (cp >= 0xD800 && cp < 0xDC00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                        unsigned lo = (unsigned)strtoul(std::string(p + 2, p + 6).c_str(), nullptr, 16);
                        p += 6;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: out += e; break;
                }
            } else {
                out += c;
            }
        }
        if (p >= end) return fail("unterminated string");
        ++p;
        return true;
    }

    bool parseValue(Json& out, int depth) {
        if (depth > 64) return fail("too deep");
        skipWs();
        if (p >= end) return fail("unexpected end");
        char c = *p;
        if (c == '{') {
            ++p;
            out = Json::object();
            for (;;) {
                skipWs();
                if (p < end && *p == '}') { ++p; return true; }
                std::string key;
                if (!parseString(key)) return false;
                skipWs();
                if (p >= end || *p != ':') return fail("expected ':'");
                ++p;
                Json v;
                if (!parseValue(v, depth + 1)) return false;
                out.set(key, std::move(v));
                skipWs();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == '}') { ++p; return true; }
                return fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            ++p;
            out = Json::array();
            for (;;) {
                skipWs();
                if (p < end && *p == ']') { ++p; return true; }
                Json v;
                if (!parseValue(v, depth + 1)) return false;
                out.push(std::move(v));
                skipWs();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == ']') { ++p; return true; }
                return fail("expected ',' or ']'");
            }
        }
        if (c == '"') {
            std::string s;
            if (!parseString(s)) return false;
            out = Json(std::move(s));
            return true;
        }
        if (end - p >= 4 && std::string(p, p + 4) == "true") { p += 4; out = Json(true); return true; }
        if (end - p >= 5 && std::string(p, p + 5) == "false") { p += 5; out = Json(false); return true; }
        if (end - p >= 4 && std::string(p, p + 4) == "null") { p += 4; out = Json(); return true; }
        char* numEnd = nullptr;
        std::string tmp(p, std::min<const char*>(end, p + 64));
        double d = strtod(tmp.c_str(), &numEnd);
        if (numEnd == tmp.c_str()) return fail("unexpected character");
        p += numEnd - tmp.c_str();
        out = Json(d);
        return true;
    }
};

void escapeTo(std::string& out, const std::string& s) {
    out += '"';
    for (char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if ((unsigned char)c < 0x20) {
                char b[8];
                snprintf(b, sizeof(b), "\\u%04x", c);
                out += b;
            } else {
                out += c;
            }
        }
    }
    out += '"';
}

} // namespace

Json Json::parse(const std::string& text, std::string* error) {
    Parser ps{text.data(), text.data() + text.size(), {}};
    // Пропускаем UTF-8 BOM
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        ps.p += 3;
    Json out;
    if (!ps.parseValue(out, 0)) {
        if (error) {
            int line = 1;
            for (const char* q = text.data(); q < ps.p; ++q) if (*q == '\n') ++line;
            *error = ps.err + " (line " + std::to_string(line) + ")";
        }
        return Json();
    }
    return out;
}

const Json& Json::operator[](const std::string& key) const {
    if (type_ != Type::Object) return kNull;
    for (auto& [k, v] : obj_)
        if (k == key) return v;
    return kNull;
}

const Json& Json::operator[](size_t i) const {
    if (type_ != Type::Array || i >= arr_.size()) return kNull;
    return arr_[i];
}

Json& Json::set(const std::string& key, Json v) {
    if (type_ != Type::Object) *this = object();
    for (auto& [k, val] : obj_) {
        if (k == key) { val = std::move(v); return val; }
    }
    obj_.emplace_back(key, std::move(v));
    return obj_.back().second;
}

const Json& Json::at(const std::string& path) const {
    const Json* cur = this;
    size_t start = 0;
    while (start <= path.size()) {
        size_t dot = path.find('.', start);
        std::string part = path.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        cur = &(*cur)[part];
        if (cur->isNull() || dot == std::string::npos) break;
        start = dot + 1;
    }
    return *cur;
}

void Json::setPath(const std::string& path, Json v) {
    size_t dot = path.find('.');
    if (dot == std::string::npos) {
        set(path, std::move(v));
        return;
    }
    std::string head = path.substr(0, dot);
    if (type_ != Type::Object) *this = object();
    for (auto& [k, val] : obj_) {
        if (k == head) {
            if (!val.isObject()) val = object();
            val.setPath(path.substr(dot + 1), std::move(v));
            return;
        }
    }
    Json child = object();
    child.setPath(path.substr(dot + 1), std::move(v));
    obj_.emplace_back(head, std::move(child));
}

void Json::merge(const Json& over) {
    if (!over.isObject() || type_ != Type::Object) {
        if (!over.isNull()) *this = over;
        return;
    }
    for (auto& [k, ov] : over.obj_) {
        bool found = false;
        for (auto& [bk, bv] : obj_) {
            if (bk != k) continue;
            found = true;
            if (bv.isObject() && ov.isObject()) bv.merge(ov);
            else bv = ov;
            break;
        }
        if (!found) obj_.emplace_back(k, ov);
    }
}

std::string Json::dump(int indent) const {
    std::string out;
    dumpTo(out, indent, 0);
    return out;
}

void Json::dumpTo(std::string& out, int indent, int level) const {
    auto nl = [&](int lvl) {
        if (indent <= 0) return;
        out += '\n';
        out.append((size_t)(lvl * indent), ' ');
    };
    switch (type_) {
    case Type::Null: out += "null"; break;
    case Type::Bool: out += num_ != 0 ? "true" : "false"; break;
    case Type::Number: {
        char b[32];
        if (num_ == (double)(long long)num_ && std::abs(num_) < 1e15) snprintf(b, sizeof(b), "%lld", (long long)num_);
        else snprintf(b, sizeof(b), "%.6g", num_);
        out += b;
        break;
    }
    case Type::String: escapeTo(out, str_); break;
    case Type::Array:
        out += '[';
        for (size_t i = 0; i < arr_.size(); ++i) {
            nl(level + 1);
            arr_[i].dumpTo(out, indent, level + 1);
            if (i + 1 < arr_.size()) out += ',';
        }
        if (!arr_.empty()) nl(level);
        out += ']';
        break;
    case Type::Object:
        out += '{';
        for (size_t i = 0; i < obj_.size(); ++i) {
            nl(level + 1);
            escapeTo(out, obj_[i].first);
            out += indent > 0 ? ": " : ":";
            obj_[i].second.dumpTo(out, indent, level + 1);
            if (i + 1 < obj_.size()) out += ',';
        }
        if (!obj_.empty()) nl(level);
        out += '}';
        break;
    }
}

} // namespace tahoe
