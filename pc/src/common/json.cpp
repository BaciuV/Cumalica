#include "json.h"
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace cumalica::json {

// ----------------------------- serialization ------------------------------

static void dump_string(const std::string& s, std::string& out) {
    out.push_back('"');
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(c);
                }
        }
    }
    out.push_back('"');
}

void Value::dump_to(std::string& out) const {
    switch (type_) {
        case Type::Null: out += "null"; break;
        case Type::Bool: out += (bool_ ? "true" : "false"); break;
        case Type::Number: {
            if (std::isfinite(num_) && num_ == std::floor(num_) &&
                std::abs(num_) < 1e15) {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(num_));
                out += buf;
            } else {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%.10g", num_);
                out += buf;
            }
            break;
        }
        case Type::String: dump_string(str_, out); break;
        case Type::Array: {
            out.push_back('[');
            bool first = true;
            for (const auto& v : arr_) {
                if (!first) out.push_back(',');
                first = false;
                v.dump_to(out);
            }
            out.push_back(']');
            break;
        }
        case Type::Object: {
            out.push_back('{');
            bool first = true;
            for (const auto& [k, v] : obj_) {
                if (!first) out.push_back(',');
                first = false;
                dump_string(k, out);
                out.push_back(':');
                v.dump_to(out);
            }
            out.push_back('}');
            break;
        }
    }
}

std::string Value::dump() const {
    std::string out;
    dump_to(out);
    return out;
}

// -------------------------------- parsing ---------------------------------

namespace {

struct Parser {
    const char* p;
    const char* end;

    [[noreturn]] void fail(const char* msg) { throw std::runtime_error(std::string("json: ") + msg); }

    void skip_ws() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    }

    char peek() { if (p >= end) fail("unexpected end"); return *p; }

    Value parse_value() {
        skip_ws();
        char c = peek();
        switch (c) {
            case '{': return parse_object();
            case '[': return parse_array();
            case '"': return Value(parse_string());
            case 't': case 'f': return parse_bool();
            case 'n': return parse_null();
            default:  return parse_number();
        }
    }

    Value parse_object() {
        ++p; // {
        Object obj;
        skip_ws();
        if (peek() == '}') { ++p; return Value(std::move(obj)); }
        while (true) {
            skip_ws();
            if (peek() != '"') fail("expected key string");
            std::string key = parse_string();
            skip_ws();
            if (peek() != ':') fail("expected ':'");
            ++p;
            obj[key] = parse_value();
            skip_ws();
            char c = peek();
            if (c == ',') { ++p; continue; }
            if (c == '}') { ++p; break; }
            fail("expected ',' or '}'");
        }
        return Value(std::move(obj));
    }

    Value parse_array() {
        ++p; // [
        Array arr;
        skip_ws();
        if (peek() == ']') { ++p; return Value(std::move(arr)); }
        while (true) {
            arr.push_back(parse_value());
            skip_ws();
            char c = peek();
            if (c == ',') { ++p; continue; }
            if (c == ']') { ++p; break; }
            fail("expected ',' or ']'");
        }
        return Value(std::move(arr));
    }

    std::string parse_string() {
        ++p; // opening quote
        std::string s;
        while (p < end) {
            char c = *p++;
            if (c == '"') return s;
            if (c == '\\') {
                if (p >= end) fail("bad escape");
                char e = *p++;
                switch (e) {
                    case '"': s.push_back('"'); break;
                    case '\\': s.push_back('\\'); break;
                    case '/': s.push_back('/'); break;
                    case 'n': s.push_back('\n'); break;
                    case 'r': s.push_back('\r'); break;
                    case 't': s.push_back('\t'); break;
                    case 'b': s.push_back('\b'); break;
                    case 'f': s.push_back('\f'); break;
                    case 'u': {
                        if (end - p < 4) fail("bad \\u");
                        unsigned cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = *p++;
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= unsigned(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= unsigned(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= unsigned(h - 'A' + 10);
                            else fail("bad hex");
                        }
                        // Encode BMP code point as UTF-8 (surrogate pairs not handled).
                        if (cp < 0x80) {
                            s.push_back(char(cp));
                        } else if (cp < 0x800) {
                            s.push_back(char(0xC0 | (cp >> 6)));
                            s.push_back(char(0x80 | (cp & 0x3F)));
                        } else {
                            s.push_back(char(0xE0 | (cp >> 12)));
                            s.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
                            s.push_back(char(0x80 | (cp & 0x3F)));
                        }
                        break;
                    }
                    default: fail("bad escape char");
                }
            } else {
                s.push_back(c);
            }
        }
        fail("unterminated string");
    }

    Value parse_bool() {
        if (end - p >= 4 && std::string(p, p + 4) == "true") { p += 4; return Value(true); }
        if (end - p >= 5 && std::string(p, p + 5) == "false") { p += 5; return Value(false); }
        fail("bad literal");
    }

    Value parse_null() {
        if (end - p >= 4 && std::string(p, p + 4) == "null") { p += 4; return Value(nullptr); }
        fail("bad literal");
    }

    Value parse_number() {
        const char* start = p;
        if (p < end && (*p == '-' || *p == '+')) ++p;
        while (p < end && ((*p >= '0' && *p <= '9') || *p == '.' ||
                           *p == 'e' || *p == 'E' || *p == '+' || *p == '-')) ++p;
        if (p == start) fail("invalid token");
        std::string num(start, p);
        try {
            return Value(std::stod(num));
        } catch (...) {
            fail("bad number");
        }
    }
};

} // namespace

Value Value::parse(const std::string& text) {
    Parser parser{text.data(), text.data() + text.size()};
    Value v = parser.parse_value();
    parser.skip_ws();
    if (parser.p != parser.end) throw std::runtime_error("json: trailing data");
    return v;
}

} // namespace cumalica::json
