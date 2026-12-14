// Minimal JSON writer for status lines and take metadata.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace sl {

class JsonOut {
public:
    JsonOut& beginObject() { sep(); s_ += '{'; first_.push_back(true); return *this; }
    JsonOut& endObject() { s_ += '}'; first_.pop_back(); return *this; }
    JsonOut& beginArray() { sep(); s_ += '['; first_.push_back(true); return *this; }
    JsonOut& endArray() { s_ += ']'; first_.pop_back(); return *this; }

    JsonOut& key(const char* k) {
        sep();
        quote(k);
        s_ += ':';
        afterKey_ = true;
        return *this;
    }
    JsonOut& str(const std::string& v) { sep(); quote(v); return *this; }
    JsonOut& num(double v) {
        sep();
        if (!std::isfinite(v)) {
            s_ += "null";
            return *this;
        }
        char b[64];
        std::snprintf(b, sizeof b, "%.6g", v);
        s_ += b;
        return *this;
    }
    JsonOut& num(int64_t v) { sep(); s_ += std::to_string(v); return *this; }
    JsonOut& num(int v) { return num(int64_t(v)); }
    JsonOut& boolean(bool v) { sep(); s_ += v ? "true" : "false"; return *this; }
    JsonOut& null() { sep(); s_ += "null"; return *this; }

    const std::string& str() const { return s_; }

private:
    void sep() {
        if (afterKey_) {
            afterKey_ = false;
            return;
        }
        if (!first_.empty()) {
            if (!first_.back()) s_ += ',';
            first_.back() = false;
        }
    }
    void quote(const std::string& v) {
        s_ += '"';
        for (unsigned char c : v) {
            switch (c) {
                case '"': s_ += "\\\""; break;
                case '\\': s_ += "\\\\"; break;
                case '\n': s_ += "\\n"; break;
                case '\r': s_ += "\\r"; break;
                case '\t': s_ += "\\t"; break;
                default:
                    if (c < 0x20) {
                        char b[8];
                        std::snprintf(b, sizeof b, "\\u%04x", c);
                        s_ += b;
                    } else {
                        s_ += char(c);
                    }
            }
        }
        s_ += '"';
    }

    std::string s_;
    std::vector<bool> first_;
    bool afterKey_ = false;
};

}  // namespace sl
