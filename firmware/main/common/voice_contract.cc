#include "voice_contract.h"

#include <cJSON.h>

#include <algorithm>
#include <cctype>
#include <array>
#include <cmath>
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

bool ValidAddress(View base, bool mock, bool full) {
    const View scheme = mock ? "http://" : "https://";
    if (base.size() > 240 || !base.starts_with(scheme)) return false;
    base.remove_prefix(scheme.size());
    const auto slash = base.find_first_of("/?");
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
    if (full) {
        const auto tail = base.substr(slash);
        constexpr View punctuation = "-._~:/?@!$&'()*+,;=";
        for (size_t i = 0; i < tail.size(); ++i) {
            if (tail[i] == '%') {
                if (i + 2 >= tail.size() || !std::isxdigit(static_cast<unsigned char>(tail[i + 1])) ||
                    !std::isxdigit(static_cast<unsigned char>(tail[i + 2]))) return false;
                i += 2;
            } else if (!Alnum(tail[i]) && punctuation.find(tail[i]) == View::npos) return false;
        }
        return true;
    }
    if (base[slash] != '/') return false;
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
// A balanced square-bracket note may appear in explanatory prose, but an
// opening bracket on one side and closing bracket on the other is a JSON
// array wrapper. Never extract an item out of an array or a partial object.
bool PlainWrapper(View text) {
    int brackets = 0;
    for (char c : text) {
        if (c == '{' || c == '}') return false;
        if (c == '[') ++brackets;
        if (c == ']' && --brackets < 0) return false;
    }
    return brackets == 0;
}

bool JsonSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

Json AssistantObject(View text) {
    Json invalid(nullptr, cJSON_Delete);
    if (!contract::ValidText(text, 24 * 1024)) return invalid;
    const size_t first = text.find('{');
    const size_t last = text.rfind('}');
    if (first == View::npos || last == View::npos || last <= first ||
        !PlainWrapper(text.substr(0, first)) || !PlainWrapper(text.substr(last + 1))) return invalid;

    // Parse the entire span between the outer braces. Two candidate objects,
    // even inside separate fences, fail together. No content is selected from
    // the middle and no brackets or missing fields are invented.
    text = text.substr(first, last - first + 1);
    std::string json;
    json.reserve(text.size());
    bool quoted = false, escaped = false;
    char previous = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            size_t next = i + 1;
            while (next < text.size() && JsonSpace(text[next])) ++next;
            if (next < text.size() && (text[next] == '}' || text[next] == ']')) {
                if (previous == ',' || previous == '[' || previous == '{' || previous == ':') return invalid;
                continue;
            }
        }
        json += c;
        if (!JsonSpace(c)) previous = c;
    }
    return Object(json);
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
bool ClockTime(const cJSON* value, int& minutes) {
    const auto clock = String(value);
    unsigned hour, minute;
    if (clock.size() != 5 || clock[2] != ':' || !Decimal(clock.substr(0, 2), 23, hour) ||
        !Decimal(clock.substr(3), 59, minute)) return false;
    minutes = int(hour * 60 + minute);
    return true;
}

bool ReadItem(const cJSON* item, planner::Task& task) {
    const auto *kind = Field(item, "kind");
    if (!cJSON_IsObject(item) || cJSON_GetArraySize(item) != (kind ? 6 : 5)) return false;
    if (kind && String(kind) != "todo" && String(kind) != "calendar") return false;
    task.title = String(Field(item, "title"));
    task.undated = cJSON_IsNull(Field(item, "date"));
    if (task.undated) {
        // No due date is a supported inbox task. The stored day is only a display anchor.
        if (String(kind) != "todo") return false;
        task.date = 20000101;
    } else if (!ClockDate(String(Field(item, "date")), task.date))
        return false;
    const auto* start = Field(item, "time");
    if (!cJSON_IsNull(start) && !ClockTime(start, task.minutes)) return false;
    const auto* end_date = Field(item, "end_date");
    const auto* end_time = Field(item, "end_time");
    if (!cJSON_IsNull(end_date) || !cJSON_IsNull(end_time)) {
        if (!ClockDate(String(end_date), task.end_date)) return false;
        if (kind && task.minutes < 0 && cJSON_IsNull(end_time))
            task.end_minutes = 0;
        else if (!ClockTime(end_time, task.end_minutes))
            return false;
    }
    return planner::RouteNew(task, kind ? std::string(String(kind)) : "auto");
}
uint32_t Le32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
}  // namespace

std::string ProviderOrigin(std::string_view url) {
    const auto scheme = url.find("://");
    if (scheme == url.npos) return {};
    std::string origin(url.substr(0, url.find_first_of("/?#", scheme + 3)));
    std::transform(origin.begin(), origin.end(), origin.begin(), [](unsigned char c) { return std::tolower(c); });
    if (origin.starts_with("https://") && origin.ends_with(":443")) origin.resize(origin.size() - 4);
    if (origin.starts_with("http://") && origin.ends_with(":80")) origin.resize(origin.size() - 3);
    return origin;
}

std::string ProviderConfig::Endpoint(VoiceApi api) const {
    if (full_urls) return api == VoiceApi::Speech ? tts_url : api == VoiceApi::Chat ? chat_base : audio_base;
    std::string base = api == VoiceApi::Chat ? chat_base : (api == VoiceApi::Speech && !tts_url.empty() ? tts_url : audio_base);
    if (base.ends_with('/')) base.pop_back();
    if (api == VoiceApi::Transcribe && openai_asr) return base + "/audio/transcriptions";
    if (api == VoiceApi::Speech && openai_tts) return base + "/audio/speech";
    return base + (api == VoiceApi::Chat     ? "/chat/completions"
                   : api == VoiceApi::Speech ? "/v1/tools/tts"
                                             : "/v1/tools/asr");
}

const std::string& ProviderConfig::SpeechKey() const {
    return !tts_url.empty() && ProviderOrigin(tts_url) != ProviderOrigin(audio_base) ? tts_key : audio_key;
}

bool ResolveProviderKeys(ProviderConfig& next, const ProviderConfig* previous, KeyReuse reuse, std::string& error) {
    if (previous && !next.allow_lan_mock && !previous->allow_lan_mock) {
        auto unchanged = [&](VoiceApi api) { return next.Endpoint(api) == previous->Endpoint(api); };
        if (next.audio_key.empty() && unchanged(VoiceApi::Transcribe)) next.audio_key = previous->audio_key;
        if (next.chat_key.empty() && unchanged(VoiceApi::Chat)) next.chat_key = previous->chat_key;
        if (next.tts_key.empty() && !next.tts_url.empty() && unchanged(VoiceApi::Speech) &&
            ProviderOrigin(next.tts_url) != ProviderOrigin(next.audio_base)) next.tts_key = previous->SpeechKey();
    }
    if (reuse != KeyReuse::Independent) {
        if (next.allow_lan_mock || ProviderOrigin(next.chat_base) != ProviderOrigin(next.audio_base)) {
            error = "仅同一云端服务可共用密钥";
            return false;
        }
        if (reuse == KeyReuse::ChatForTranscription) {
            if (next.chat_key.empty()) {
                error = "请先填写对话密钥，或为转写使用独立密钥";
                return false;
            }
            next.audio_key = next.chat_key;
        } else {
            next.chat_key = next.audio_key;
        }
    }
    return ValidateProviderConfig(next, error);
}

bool ValidateProviderConfig(const ProviderConfig& c, std::string& error) {
    error.clear();
    auto valid_key = [](View key) {
        return key.size() <= 512 &&
               std::all_of(key.begin(), key.end(), [](char c) { return c >= 33 && c <= 126; });
    };
    if (!ValidAddress(c.chat_base, c.allow_lan_mock, c.full_urls) ||
        !ValidAddress(c.audio_base, c.allow_lan_mock, c.full_urls) ||
        ((!c.tts_url.empty() || (c.full_urls && c.cache_hours > 0)) &&
         !ValidAddress(c.tts_url, c.allow_lan_mock, c.full_urls)))
        error = "服务地址格式不正确";
    else if (!ValidCacheHours(c.cache_hours))
        error = "提醒语音缓存时长无效";
    else if (c.allow_lan_mock && (!c.audio_key.empty() || !c.chat_key.empty() || !c.tts_key.empty()))
        error = "局域网模拟模式必须清空所有云密钥";
    else if (!valid_key(c.audio_key) || !valid_key(c.chat_key) || !valid_key(c.tts_key))
        error = "密钥格式不正确";
    else if ((!c.chat_key.empty() && c.chat_key == c.audio_key &&
              ProviderOrigin(c.chat_base) != ProviderOrigin(c.audio_base)) ||
             (!c.tts_key.empty() &&
              ((c.tts_key == c.audio_key && ProviderOrigin(c.tts_url) != ProviderOrigin(c.audio_base)) ||
               (c.tts_key == c.chat_key && ProviderOrigin(c.tts_url) != ProviderOrigin(c.chat_base)))))
        error = "不同来源的接口请使用各自的密钥";
    else {
        auto identifier = [](const std::string& id) {
            return !id.empty() && id.size() <= 96 && std::all_of(id.begin(), id.end(), [](char v) {
                return Alnum(v) || v == '-' || v == '.' || v == '_' || v == '/' || v == ':';
            });
        };
        if (!identifier(c.chat_model)) error = "对话模型名称无效";
        else if (c.openai_asr && !identifier(c.asr_model)) error = "请填写有效的转写模型 ID";
        else if (c.openai_tts && (!identifier(c.tts_model) || !identifier(c.tts_voice)))
            error = "请填写有效的合成模型和音色 ID";
    }
    return error.empty();
}

namespace contract {
std::string TranscriptionPrefix(const ProviderConfig& cfg, const std::string& boundary) {
    const auto part = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"";
    std::string fields;
    if (cfg.openai_asr) fields = part + "model\"\r\n\r\n" + cfg.asr_model + "\r\n";
    return fields + part + "file\"; filename=\"memo.wav\"\r\nContent-Type: audio/wav\r\n\r\n";
}
std::string SpeechRequest(const ProviderConfig& cfg, const std::string& text) {
    if (cfg.openai_tts)
        return "{\"model\":" + JsonString(cfg.tts_model) + ",\"voice\":" + JsonString(cfg.tts_voice) +
               ",\"response_format\":\"pcm\",\"input\":" + JsonString(text) + "}";
    return "{\"format\":\"pcm\",\"text\":" + JsonString(text) + "}";
}

static std::string CompactTitle(View input) {
    std::string out;
    for (char c : input)
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') out.push_back(c);
    return out;
}

bool RequestsAddition(View transcript) {
    const auto compact = CompactTitle(transcript);
    View text(compact);
    for (View word : {"提醒我", "提醒一下我", "帮我记"})
        if (text.find(word) != View::npos) return true;
    for (View prefix : {"请", "帮我"})
        if (text.starts_with(prefix)) text.remove_prefix(prefix.size());
    for (View word : {"添加", "新增", "新建", "明天", "后天"})
        if (text.starts_with(word)) return true;
    return false;
}

bool DeleteCommand(View transcript, std::string& target) {
    const std::string compact = CompactTitle(transcript);
    View text(compact);
    target.clear();
    for (View p : {"。", "！", ".", "!"})
        if (text.ends_with(p)) text.remove_suffix(p.size());
    for (View p : {"请", "帮我"})
        if (text.starts_with(p)) text.remove_prefix(p.size());
    bool command = false;
    for (View verb : {"删除", "删掉", "移除"}) {
        if (text.starts_with(verb)) {
            text.remove_prefix(verb.size());
        } else if ((text.starts_with("把") || text.starts_with("将")) && text.ends_with(verb)) {
            text.remove_prefix(View("把").size());
            text.remove_suffix(verb.size());
        } else continue;
        command = true;
        break;
    }
    if (!command) return false;
    if ((text.starts_with("「") && text.ends_with("」")) || (text.starts_with("“") && text.ends_with("”")))
        text = text.substr(3, text.size() - 6);
    for (View ambiguous : {"它","这个","那个","这条","那条","全部","所有","所有待办","所有日程","上一条","刚才的"})
        if (text == ambiguous) return true;
    target.assign(text);
    return true;
}

const planner::Task* UniqueDeleteTarget(View name, const std::vector<planner::Task>& tasks) {
    if (name.empty()) return nullptr;
    const planner::Task* match = nullptr;
    for (const auto& task : tasks) {
        if (task.kind == planner::ItemKind::Holiday || CompactTitle(task.title) != name) continue;
        if (match) return nullptr;
        match = &task;
    }
    return match;
}

// Only a named state change is accepted. An unqualified undo must never fall
// through to the model and become a new task or a guessed completion.
ReopenResult ResolveReopen(View transcript, const std::vector<planner::Task>& tasks, planner::Task& match) {
    const std::string text = CompactTitle(transcript);
    View name(text);
    for (auto s : {View("。"), View("！"), View("."), View("!")})
        if (name.ends_with(s)) name.remove_suffix(s.size());
    if (name.starts_with("请")) name.remove_prefix(View("请").size());
    if (name.starts_with("帮我")) name.remove_prefix(View("帮我").size());
    bool command = false;
    bool explicit_state = false;
    const bool names_target = name.starts_with("把") || name.starts_with("将");
    for (auto prefix : {View("取消勾选"), View("撤销勾选"), View("撤销完成"), View("撤销")}) {
        if (name.starts_with(prefix)) {
            name.remove_prefix(prefix.size());
            command = true;
            explicit_state = prefix != "撤销";
            break;
        }
    }
    if (name.starts_with("把") || name.starts_with("将")) name.remove_prefix(View("把").size());
    for (auto suffix : {View("的完成状态"), View("的完成标记"), View("的勾选"), View("改回未完成"),
                        View("恢复为未完成"), View("标记为未完成"), View("改为未完成"), View("取消勾选")}) {
        if (name.ends_with(suffix)) {
            // “报销的完成状态” can be a fragment or a question, not an undo.
            if (suffix.starts_with("的") && !command) return ReopenResult::Ambiguous;
            name.remove_suffix(suffix.size());
            command = true;
            explicit_state = true;
            break;
        }
    }
    if (!command && names_target && name.ends_with("撤销")) {
        name.remove_suffix(View("撤销").size());
        command = true;
    }
    if (!command) {
        for (auto word : {View("撤销"), View("取消勾选"), View("改回未完成"), View("恢复为未完成")})
            if (name.find(word) != View::npos) return ReopenResult::Ambiguous;
        return ReopenResult::Other;
    }
    if (name.starts_with("「") && name.ends_with("」") && name.size() >= 6)
        name = name.substr(3, name.size() - 6);
    if (name.starts_with("“") && name.ends_with("”") && name.size() >= 6)
        name = name.substr(3, name.size() - 6);
    for (auto pronoun : {View(""), View("它"), View("这个"), View("那个"), View("这条"), View("那条"),
                         View("这件事"), View("那件事"), View("当前事项"), View("当前项目")})
        if (name == pronoun) return ReopenResult::Ambiguous;
    for (auto word :
         {View("刚才"), View("上一步"), View("上一项"), View("上一条"), View("全部"), View("所有")})
        if (name.find(word) != View::npos) return ReopenResult::Ambiguous;
    const planner::Task* exact = nullptr;
    const planner::Task* partial = nullptr;
    size_t exact_count = 0, partial_count = 0;
    for (const auto& t : tasks) {
        if (t.kind != planner::ItemKind::Todo && t.kind != planner::ItemKind::Calendar) continue;
        const auto title = CompactTitle(t.title);
        if (title == name) {
            exact = &t;
            ++exact_count;
        }
        if (explicit_state && name.size() >= 4 && title.find(name) != std::string::npos) {
            partial = &t;
            ++partial_count;
        }
    }
    const auto* target = exact_count == 1 ? exact : (!exact_count && partial_count == 1 ? partial : nullptr);
    if (!target) return ReopenResult::Ambiguous;
    match = *target;
    return ReopenResult::Matched;
}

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

bool ParseIntentResponse(const std::string& body, const std::vector<planner::Task>& listed, Intent& intent,
                         std::string& error) {
    intent = {};
    error = "事项格式有误，请重试";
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
    const auto inner = AssistantObject(String(Field(msg, "content")));
    const auto status = String(Field(inner.get(), "status"));
    if (status == "clarify" && cJSON_GetArraySize(inner.get()) == 1) {
        error = listed.empty() ? "请说明事项和具体日期时间" : "请说明要添加的事项，或要完成哪一项";
        return false;
    }
    if (status == "done") {
        // Numbers refer to the list sent with this request, nothing else.
        const auto* done = Field(inner.get(), "done");
        const int count = cJSON_GetArraySize(done);
        if (listed.empty()) {
            error = "当天没有未完成的待办";
            return false;
        }
        if (cJSON_GetArraySize(inner.get()) != 2 || !cJSON_IsArray(done) || count < 1 ||
            count > static_cast<int>(listed.size()))
            return false;
        std::vector<planner::Task> picked;
        for (const auto* item = done->child; item; item = item->next) {
            if (!cJSON_IsNumber(item) || std::floor(item->valuedouble) != item->valuedouble ||
                item->valuedouble < 1 || item->valuedouble > static_cast<double>(listed.size()))
                return false;
            const auto& task = listed[static_cast<size_t>(item->valuedouble) - 1];
            if (std::any_of(picked.begin(), picked.end(), [&](const planner::Task& t) { return t.id == task.id; }))
                return false;
            picked.push_back(task);
        }
        intent.complete = std::move(picked);
        error.clear();
        return true;
    }
    if (status != "ready") return false;
    const auto* items = Field(inner.get(), "items");
    if (cJSON_GetArraySize(inner.get()) != 2 || !cJSON_IsArray(items)) return false;
    const auto count = cJSON_GetArraySize(items);
    if (count < 1 || count > static_cast<int>(planner::kMaxMemoTasks)) return false;
    std::vector<planner::Task> parsed;
    parsed.reserve(count);
    for (const auto* item = items->child; item; item = item->next) {
        planner::Task task;
        if (!ReadItem(item, task)) return false;
        const auto title = CompactTitle(task.title);
        if (title == "提醒我" || title == "提醒" || title == "提醒一下" || title == "提醒我参加" ||
            title == "事项标题") {
            error = "没听清事项内容，请说完整";
            return false;
        }
        const bool duplicate = std::any_of(parsed.begin(), parsed.end(), [&](const planner::Task &previous) {
            return previous.kind == task.kind && previous.undated == task.undated &&
                   previous.title == task.title && previous.date == task.date &&
                   previous.minutes == task.minutes && previous.end_date == task.end_date &&
                   previous.end_minutes == task.end_minutes;
        });
        if (duplicate) return false;
        parsed.push_back(std::move(task));
    }
    intent.add = std::move(parsed);
    error.clear();
    return true;
}

bool ParseTasksResponse(const std::string& body, std::vector<planner::Task>& tasks, std::string& error) {
    tasks.clear();
    Intent intent;
    if (!ParseIntentResponse(body, {}, intent, error)) return false;
    tasks = std::move(intent.add);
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
