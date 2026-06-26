// Minimal JSON value, parser and serializer — just enough for the control protocol.
// Supports objects, arrays, strings, numbers (double), booleans and null.
// Not a general-purpose JSON library; intentionally small and dependency-free.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cumalica::json {

class Value;
using Array = std::vector<Value>;
using Object = std::map<std::string, Value>;

enum class Type { Null, Bool, Number, String, Array, Object };

class Value {
public:
    Value() : type_(Type::Null) {}
    Value(std::nullptr_t) : type_(Type::Null) {}
    Value(bool b) : type_(Type::Bool), bool_(b) {}
    Value(int v) : type_(Type::Number), num_(double(v)) {}
    Value(int64_t v) : type_(Type::Number), num_(double(v)) {}
    Value(double v) : type_(Type::Number), num_(v) {}
    Value(const char* s) : type_(Type::String), str_(s) {}
    Value(std::string s) : type_(Type::String), str_(std::move(s)) {}
    Value(Array a) : type_(Type::Array), arr_(std::move(a)) {}
    Value(Object o) : type_(Type::Object), obj_(std::move(o)) {}

    Type type() const { return type_; }
    bool is_object() const { return type_ == Type::Object; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_string() const { return type_ == Type::String; }
    bool is_number() const { return type_ == Type::Number; }
    bool is_bool() const { return type_ == Type::Bool; }
    bool is_null() const { return type_ == Type::Null; }

    // Accessors with defaults — never throw, friendly for forward-compat parsing.
    bool as_bool(bool d = false) const { return type_ == Type::Bool ? bool_ : d; }
    double as_number(double d = 0) const { return type_ == Type::Number ? num_ : d; }
    int as_int(int d = 0) const { return type_ == Type::Number ? int(num_) : d; }
    std::string as_string(const std::string& d = "") const {
        return type_ == Type::String ? str_ : d;
    }
    const Array& as_array() const { static const Array empty; return type_ == Type::Array ? arr_ : empty; }
    const Object& as_object() const { static const Object empty; return type_ == Type::Object ? obj_ : empty; }

    // Object member access; returns Null value if absent or not an object.
    const Value& operator[](const std::string& key) const {
        static const Value null;
        if (type_ != Type::Object) return null;
        auto it = obj_.find(key);
        return it == obj_.end() ? null : it->second;
    }
    bool has(const std::string& key) const {
        return type_ == Type::Object && obj_.count(key) > 0;
    }

    // Object building (creates object if currently null).
    Value& set(const std::string& key, Value v) {
        if (type_ != Type::Object) { type_ = Type::Object; obj_.clear(); }
        obj_[key] = std::move(v);
        return *this;
    }

    std::string dump() const;                       // serialize to compact JSON
    static Value parse(const std::string& text);    // throws std::runtime_error on malformed

    static Value make_object() { return Value(Object{}); }
    static Value make_array() { return Value(Array{}); }

private:
    void dump_to(std::string& out) const;

    Type type_;
    bool bool_ = false;
    double num_ = 0;
    std::string str_;
    Array arr_;
    Object obj_;
};

} // namespace cumalica::json
