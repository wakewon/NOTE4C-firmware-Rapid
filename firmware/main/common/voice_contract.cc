#include "voice_contract.h"

#include <cJSON.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

namespace voice {
namespace {
using View = std::string_view;
bool Digit(char c) { return c >= '0' && c <= '9'; }
bool Alnum(char c) { return Digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

bool Decimal(View s, unsigned limit, unsigned& number) {
    if (s.empty()) return false;
    number = 0;
    for (char c : s) {
        if (!Digit(c)) return false;
        number = number * 10 + unsigned(c - '0');
        if (number > limit) return false;
    }
    return true;
}

bool PrivateV4(View host) {
    std::array<unsigned, 4> parts{};
    for (size_t i = 0; i < parts.size(); ++i) {
        const auto dot = host.find('.');
        if ((dot == View::npos) != (i == 3)) return false;
        const auto part = host.substr(0, dot);
        if (part.size() > 3 || (part.size() > 1 && part[0] == '0') || !Decimal(part, 255, parts[i]))
            return false;
        if (dot != View::npos) host.remove_prefix(dot + 1);
    }
    return parts[0] == 10 || (parts[0] == 172 && parts[1] >= 16 && parts[1] <= 31) ||
           (parts[0] == 192 && parts[1] == 168);
}

bool ValidBase(View base, bool mock) {
    const View scheme = mock ? "http://" : "https://";
    if (base.size() > 240 || !base.starts_with(scheme)) return false;
    base.remove_prefix(scheme.size());
    const auto slash = base.find('/');
    const auto authority = base.substr(0, slash);
    const auto colon = authority.find(':');
    const auto host = authority.substr(0, colon);
    if (host.empty() || host.size() > 253) return false;
    if (colon != View::npos) {
        unsigned port;
        if (!Decimal(authority.substr(colon + 1), 65535, port) || !port) return false;
    }
    if (mock && !PrivateV4(host)) return false;
    for (size_t i = 0; i < host.size();) {
        const size_t dot = host.find('.', i);
        const auto label = host.substr(i, dot == View::npos ? dot : dot - i);
        if (label.empty() || label.size() > 63 || !Alnum(label.front()) || !Alnum(label.back()) ||
            !std::all_of(label.begin(), label.end(), [](char c) { return Alnum(c) || c == '-'; }))
            return false;
        if (dot == View::npos) break;
        i = dot + 1;
        if (i == host.size()) return false;
    }
    if (slash == View::npos) return true;
    auto path = base.substr(slash + 1);
    while (!path.empty()) {
        const size_t next = path.find('/');
        const auto segment = path.substr(0, next);
        if (segment.empty() || segment == "." || segment == ".." ||
            !std::all_of(segment.begin(), segment.end(),
                         [](char c) { return Alnum(c) || c == '-' || c == '_' || c == '.' || c == '~'; }))
            return false;
        if (next == View::npos) break;
        path.remove_prefix(next + 1);
    }
    return true;
}

bool Utf8(View text) {
    for (size_t i = 0; i < text.size();) {
        const uint8_t lead = text[i++];
        if (lead < 0x80) continue;
        if (lead < 0xc2 || lead > 0xf4) return false;
        const size_t tail = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        if (i + tail > text.size()) return false;
        const uint8_t second = text[i];
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
            (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90))
            return false;
        for (size_t j = 0; j < tail; ++j) {
            if ((static_cast<uint8_t>(text[i++]) & 0xc0) != 0x80) return false;
        }
    }
    return true;
}

bool JsonNumber(View input, size_t& i) {
    if (input[i] == '-') ++i;
    if (i == input.size() || !Digit(input[i])) return false;
    if (input[i] == '0')
        ++i;
    else
        while (i < input.size() && Digit(input[i])) ++i;
    if (i < input.size() && input[i] == '.') {
        ++i;
        if (i == input.size() || !Digit(input[i])) return false;
        while (i < input.size() && Digit(input[i])) ++i;
    }
    if (i < input.size() && (input[i] == 'e' || input[i] == 'E')) {
        ++i;
        if (i < input.size() && (input[i] == '+' || input[i] == '-')) ++i;
        if (i == input.size() || !Digit(input[i])) return false;
        while (i < input.size() && Digit(input[i])) ++i;
    }
    return i == input.size() || View(" \t\r\n,]}").find(input[i]) != View::npos;
}

// cJSON uses C strings, accepts extra control whitespace and liberal numeric
// syntax, and is built with a large recursion limit. Check those boundaries
// before allocating its tree; cJSON then checks JSON grammar and escapes.
bool JsonLexemes(View input) {
    if (input.empty() || input.size() > 24 * 1024 || !Utf8(input)) return false;
    bool quoted = false;
    int depth = 0;
    size_t members = 0;
    for (size_t i = 0; i < input.size();) {
        const uint8_t c = input[i++];
        if (c == '"') {
            quoted = !quoted;
            continue;
        }
        if (quoted) {
            if (c < 0x20) return false;
            if (c == '\\') {
                if (i >= input.size()) return false;
                if (input[i++] == 'u') {
                    auto hex = input.substr(i, 4);
                    if (hex.size() != 4 || hex == "0000" ||
                        !std::all_of(hex.begin(), hex.end(), [](char v) {
                            return Digit(v) || (v >= 'a' && v <= 'f') || (v >= 'A' && v <= 'F');
                        }))
                        return false;
                    i += 4;
                }
            }
        } else {
            if (c == '{' || c == '[') {
                if (++depth > 12) return false;
            }
            if (c == '}' || c == ']') {
                if (--depth < 0) return false;
            }
            if ((c == ',' || c == ':') && ++members > 384) return false;
            if (c >= 0x80 || (c < 0x20 && c != '\t' && c != '\r' && c != '\n')) return false;
            if (c == '-' || Digit(c)) {
                --i;
                if (!JsonNumber(input, i)) return false;
            }
        }
    }
    return !quoted && !depth;
}

bool UniqueKeys(const cJSON* node) {
    for (auto* child = node->child; child; child = child->next) {
        if (child->string) {
            for (auto* prev = node->child; prev != child; prev = prev->next) {
                if (strcmp(prev->string, child->string) == 0) return false;
            }
        }
        if (!UniqueKeys(child)) return false;
    }
    return true;
}
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
Json Object(const std::string& text) {
    Json node(nullptr, cJSON_Delete);
    if (!JsonLexemes(text)) return node;
    node.reset(cJSON_ParseWithLengthOpts(text.c_str(), text.size() + 1, nullptr, true));
    if (!cJSON_IsObject(node.get()) || !UniqueKeys(node.get())) node.reset();
    return node;
}
const cJSON* Field(const cJSON* obj, const char* name) {
    return cJSON_GetObjectItemCaseSensitive(obj, name);
}
View String(const cJSON* value) { return cJSON_IsString(value) ? View(value->valuestring) : View(); }
bool ClockDate(View s, int& date) {
    unsigned y, m, d;
    if (s.size() != 10 || s[4] != '-' || s[7] != '-' || !Decimal(s.substr(0, 4), 2099, y) || y < 2020 ||
        !Decimal(s.substr(5, 2), 12, m) || !Decimal(s.substr(8, 2), 31, d))
        return false;
    date = int(y * 10000 + m * 100 + d);
    return planner::ValidDate(date);
}
uint32_t Le32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
}  // namespace

bool ValidateProviderConfig(const ProviderConfig& c, std::string& error) {
    error.clear();
    auto valid_key = [](View key) {
        return key.size() <= 512 &&
               std::all_of(key.begin(), key.end(), [](char c) { return c >= 33 && c <= 126; });
    };
    if (!ValidBase(c.chat_base, c.allow_lan_mock) || !ValidBase(c.audio_base, c.allow_lan_mock))
        error = "服务地址格式不正确";
    else if (c.allow_lan_mock && (!c.audio_key.empty() || !c.chat_key.empty()))
        error = "局域网模拟模式必须清空所有云密钥";
    else if (!c.allow_lan_mock && c.audio_base != "https://api.deepseek.com" &&
             c.audio_base != "https://api.deepseek.com/")
        error = "语音服务地址须为 DeepSeek 官方 HTTPS 地址";
    else if (!valid_key(c.audio_key) || !valid_key(c.chat_key))
        error = "密钥格式不正确";
    else if (!c.chat_key.empty() && c.chat_key == c.audio_key &&
             c.chat_base != "https://api.deepseek.com" &&
             !View(c.chat_base).starts_with("https://api.deepseek.com/"))
        error = "不同聊天服务须使用独立密钥";
    else if (c.chat_model.empty() || c.chat_model.size() > 96 ||
             !std::all_of(c.chat_model.begin(), c.chat_model.end(), [](char v) {
                 return Alnum(v) || v == '-' || v == '.' || v == '_' || v == '/' || v == ':';
             }))
        error = "聊天模型名称无效";
    return error.empty();
}

namespace contract {
bool ValidText(View text, size_t max_bytes) {
    return !text.empty() && text.size() <= max_bytes && Utf8(text) &&
           text.find_first_not_of(" \t\r\n") != View::npos &&
           std::none_of(text.begin(), text.end(), [](uint8_t c) {
               return c == 0x7f || (c < 0x20 && c != '\r' && c != '\n' && c != '\t');
           });
}

bool ValidWav(const uint8_t* p, size_t size) {
    if (!p || size < 44 || size > 4 * 1024 * 1024 || memcmp(p, "RIFF", 4) || memcmp(p + 8, "WAVE", 4) ||
        Le32(p + 4) != size - 8)
        return false;
    bool format = false, audio = false;
    for (size_t i = 12; i < size;) {
        if (size - i < 8) return false;
        const size_t n = Le32(p + i + 4);
        const size_t padded = n + (n & 1);
        if (n > size - i - 8 || padded > size - i - 8) return false;
        const auto* data = p + i + 8;
        if (memcmp(p + i, "fmt ", 4) == 0) {
            if (format || n < 16 || Le32(data) != 0x00010001 || Le32(data + 4) != 16000 ||
                Le32(data + 8) != 32000 || Le32(data + 12) != 0x00100002)
                return false;
            format = true;
        } else if (memcmp(p + i, "data", 4) == 0) {
            if (!format || audio || !n || n % 2 || n > 120 * 32000) return false;
            audio = true;
        }
        i += padded + 8;
    }
    return audio;
}

std::string JsonString(View text) {
    std::string out("\"");
    for (char c : text) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                out += c;
                break;
        }
    }
    out += '"';
    return out;
}

bool ParseTranscript(const std::string& body, std::string& transcript) {
    transcript.clear();
    auto root = Object(body);
    const View text = String(Field(root.get(), "text"));
    if (!ValidText(text, kMaxTranscriptBytes) || Field(root.get(), "error")) return false;
    transcript.assign(text);
    return true;
}

bool ParseTaskResponse(const std::string& body, planner::Task& task, std::string& error) {
    task = {};
    error = "待办解析失败，请重试";
    const auto outer = Object(body);
    const auto* choices = Field(outer.get(), "choices");
    if (Field(outer.get(), "error") || !cJSON_IsArray(choices) || cJSON_GetArraySize(choices) != 1)
        return false;
    const auto* choice = choices->child;
    const auto* msg = Field(choice, "message");
    const auto* refusal = Field(msg, "refusal");
    const auto* index = Field(choice, "index");
    if ((index && (!cJSON_IsNumber(index) || index->valuedouble != 0)) ||
        String(Field(choice, "finish_reason")) != "stop" || String(Field(msg, "role")) != "assistant" ||
        (refusal && !cJSON_IsNull(refusal)) || Field(msg, "tool_calls") || Field(msg, "function_call"))
        return false;
    const auto inner = Object(std::string(String(Field(msg, "content"))));
    const auto status = String(Field(inner.get(), "status"));
    if (status == "clarify" && cJSON_GetArraySize(inner.get()) == 1) {
        error = "请说明一件待办和具体日期";
        return false;
    }
    if (status != "ready" || cJSON_GetArraySize(inner.get()) != 4) return false;
    planner::Task candidate;
    candidate.title = String(Field(inner.get(), "title"));
    if (!ClockDate(String(Field(inner.get(), "date")), candidate.date)) return false;
    const auto* time = Field(inner.get(), "time");
    if (!cJSON_IsNull(time)) {
        const auto hhmm = String(time);
        unsigned hour, minute;
        if (hhmm.size() != 5 || hhmm[2] != ':' || !Decimal(hhmm.substr(0, 2), 23, hour) ||
            !Decimal(hhmm.substr(3, 2), 59, minute))
            return false;
        candidate.minutes = int(hour * 60 + minute);
    }
    if (!planner::ValidTask(candidate)) return false;
    task = std::move(candidate);
    error.clear();
    return true;
}
}  // namespace contract

bool SplitSpeechText(View text, std::vector<View>& chunks) {
    constexpr size_t max_bytes = 180;
    chunks.clear();
    if (!contract::ValidText(text, contract::kMaxTranscriptBytes)) return false;
    while (!text.empty()) {
        size_t cut = std::min(max_bytes, text.size());
        if (cut < text.size()) {
            // Validated UTF-8, so backing up over continuation bytes always
            // reaches a complete character within three steps.
            while ((static_cast<uint8_t>(text[cut]) & 0xc0) == 0x80) --cut;
            size_t sentence_end = 0, word_end = 0;
            for (size_t i = 0; i < cut;) {
                size_t end = i + 1;
                while (end < cut && (static_cast<uint8_t>(text[end]) & 0xc0) == 0x80) ++end;
                const auto ch = text.substr(i, end - i);
                if (ch == "。" || ch == "！" || ch == "？" || ch == "；" || ch == "\n" || ch == "." ||
                    ch == "!" || ch == "?" || ch == ";")
                    sentence_end = end;
                if (ch == "，" || ch == "、" || ch == "," || ch == " " || ch == "\t") word_end = end;
                i = end;
            }
            if (sentence_end >= max_bytes / 2)
                cut = sentence_end;
            else if (word_end >= max_bytes / 2)
                cut = word_end;
            else if (sentence_end)
                cut = sentence_end;
        }
        const auto chunk = text.substr(0, cut);
        if (chunk.find_first_not_of(" \r\n\t") != View::npos) chunks.push_back(chunk);
        text.remove_prefix(cut);
    }
    return !chunks.empty();
}
}  // namespace voice
