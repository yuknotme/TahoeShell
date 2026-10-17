#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace tahoe {

// Минимальный JSON: комментарии // и /* */, висячие запятые. Для конфигов и состояния Dock.
class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Json() = default;
    Json(bool b) : type_(Type::Bool), num_(b ? 1 : 0) {}
    Json(double n) : type_(Type::Number), num_(n) {}
    Json(int n) : type_(Type::Number), num_(n) {}
    Json(const char* s) : type_(Type::String), str_(s) {}
    Json(std::string s) : type_(Type::String), str_(std::move(s)) {}

    static Json array() { Json j; j.type_ = Type::Array; return j; }
    static Json object() { Json j; j.type_ = Type::Object; return j; }

    // Возвращает Null-значение, если разбор не удался (error заполняется).
    static Json parse(const std::string& text, std::string* error = nullptr);
    std::string dump(int indent = 2) const;

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isNumber() const { return type_ == Type::Number; }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    double num(double def = 0) const { return type_ == Type::Number || type_ == Type::Bool ? num_ : def; }
    bool boolean(bool def = false) const { return type_ == Type::Bool || type_ == Type::Number ? num_ != 0 : def; }
    const std::string& str() const { return str_; }
    std::string str(const std::string& def) const { return type_ == Type::String ? str_ : def; }

    // Доступ к полям: отсутствующие поля → общий Null.
    const Json& operator[](const std::string& key) const;
    const Json& operator[](size_t i) const;
    Json& set(const std::string& key, Json v);
    void push(Json v) { if (type_ != Type::Array) { *this = array(); } arr_.push_back(std::move(v)); }
    size_t size() const { return type_ == Type::Array ? arr_.size() : (type_ == Type::Object ? obj_.size() : 0); }
    const std::vector<Json>& items() const { return arr_; }
    const std::vector<std::pair<std::string, Json>>& fields() const { return obj_; }

    // Путь вида "dock.magnify.enter"
    const Json& at(const std::string& path) const;
    // Записать значение по пути, создавая промежуточные объекты
    void setPath(const std::string& path, Json v);
    // Глубокое слияние: поля over заменяют/дополняют наши (объекты сливаются рекурсивно)
    void merge(const Json& over);

private:
    void dumpTo(std::string& out, int indent, int level) const;

    Type type_ = Type::Null;
    double num_ = 0;
    std::string str_;
    std::vector<Json> arr_;
    std::vector<std::pair<std::string, Json>> obj_; // порядок сохраняется
};

} // namespace tahoe
