#include "common/voice_contract.h"

#include <cassert>
#include <cstring>
#include <iostream>

using voice::contract::JsonString;

namespace {
std::string Reply(const std::string& contents) {
    return R"({"choices":[{"index":0,"finish_reason":"stop","message":{"role":"assistant","content":)" +
           JsonString(contents) + "}}]}";
}

std::string With(std::string value, const std::string& from, const std::string& to) {
    auto position = value.find(from);
    assert(position != std::string::npos);
    value.replace(position, from.size(), to);
    return value;
}

void TestTasks() {
    const std::string valid = R"({"status":"ready","date":"2028-02-29","time":"15:00","title":"取快递"})";
    planner::Task draft;
    std::string error;
    assert(voice::contract::ParseTaskResponse(Reply(valid), draft, error));
    assert(error.empty() && draft.date == 20280229 && draft.minutes == 900 && draft.title == "取快递" &&
           !draft.id);
    assert(voice::contract::ParseTaskResponse(Reply(With(valid, "\"15:00\"", "null")), draft, error));
    assert(draft.minutes == -1);

    for (const auto& inner : {With(valid, "2028-02-29", "2027-02-29"), With(valid, "2028-02-29", "明天"),
                              With(valid, "15:00", "24:00"), With(valid, "15:00", "3:00"),
                              With(valid, "\"15:00\"", "1500"), With(valid, "\"date\"", "\"other\""),
                              With(valid, "\"ready\"", "true"), With(valid, "\"取快递\"", "null"),
                              With(valid, "取快递", std::string(121, 'x')), With(valid, "取快递", "   "),
                              With(valid, "取快递", "取\\u0000快递"), With(valid, "取快递", "\\u00ZZ"),
                              With(valid, "取快递", "\\uD800"), With(valid, "取快递", "取\\n快递")}) {
        assert(!voice::contract::ParseTaskResponse(Reply(inner), draft, error));
        assert(!error.empty() && !draft.id && draft.title.empty());
    }
    for (const auto& inner : {"{}", R"({"status":"clarify"})", R"([{"status":"ready"}])", " ", "null"}) {
        assert(!voice::contract::ParseTaskResponse(Reply(inner), draft, error));
    }
    const auto outer = Reply(valid);
    for (const auto& bad :
         {outer + " garbage", outer + "{}", std::string("\0", 1) + outer, std::string("\x01", 1) + outer,
          With(outer, "\"index\":0", "\"index\":00"), With(outer, "\"index\":0", "\"index\":0."),
          With(outer, "\"index\":0", "\"index\":0,\"index\":0"), With(outer, "\"stop\"", "\"length\""),
          With(outer, "\"assistant\"", "\"user\""),
          With(outer, "\"content\":", "\"refusal\":\"no\",\"content\":"),
          With(outer, "\"choices\":", "\"error\":{},\"choices\":"), Reply(valid + " extra"),
          Reply(With(valid, "\"title\":", "\"ti\\u0074le\":\"a\",\"title\":")),
          Reply(With(valid, "}", ",\"extra\":false}"))})
        assert(!voice::contract::ParseTaskResponse(bad, draft, error));
}

void TestTranscriptAndWav() {
    std::string txt;
    assert(voice::contract::ParseTranscript(R"({"text":"明天取快递","duration_ms":5100})", txt));
    assert(txt == "明天取快递");
    for (const auto* bad : {R"({"text":false})", R"({"text":"\u0000new"})", R"({"text":"   "})",
                            R"({"text":"a","t\u0065xt":"b"})", R"({"text":"ok","error":{}})"}) {
        assert(!voice::contract::ParseTranscript(bad, txt) && txt.empty());
    }
    assert(!voice::contract::ParseTranscript("{\"text\":\"" + std::string(4097, 'a') + "\"}", txt));
    std::string invalid_utf8 = "{\"text\":\"";
    invalid_utf8 += char(0xff);
    invalid_utf8 += "\"}";
    assert(!voice::contract::ParseTranscript(invalid_utf8, txt));

    uint8_t wav[] = {'R', 'I', 'F', 'F', 38,  0,   0,   0,   'W',  'A',  'V', 'E', 'f', 'm',  't', ' ',
                     16,  0,   0,   0,   1,   0,   1,   0,   0x80, 0x3e, 0,   0,   0,   0x7d, 0,   0,
                     2,   0,   16,  0,   'd', 'a', 't', 'a', 2,    0,    0,   0,   0,   0};
    assert(voice::contract::ValidWav(wav, sizeof(wav)));
    assert(!voice::contract::ValidWav(wav, sizeof(wav) - 1));
    wav[22] = 2;
    assert(!voice::contract::ValidWav(wav, sizeof(wav)));
    wav[22] = 1;
    wav[40] = 255;
    wav[43] = 255;
    assert(!voice::contract::ValidWav(wav, sizeof(wav)));
}

void TestSettings() {
    voice::ProviderConfig c;
    std::string error;
    assert(voice::ValidateProviderConfig(c, error));
    c.chat_base = "https://api.example.org:9443/openai/v1";
    c.audio_key = "key1";
    c.chat_key = "key2";
    assert(voice::ValidateProviderConfig(c, error));
    c.chat_key = "key1";
    assert(!voice::ValidateProviderConfig(c, error));
    c.chat_key = "key2";
    for (const auto* url : {"http://10.0.0.2", "https://a@b.test", "https://b.test?x=y",
                            "https://a.test/../b", "https://a.test/%2f", "https://a.test:99999"}) {
        c.chat_base = url;
        assert(!voice::ValidateProviderConfig(c, error));
    }
    c.allow_lan_mock = true;
    c.audio_base = c.chat_base = "http://192.168.1.18:8765";
    assert(!voice::ValidateProviderConfig(c, error));
    c.audio_key.clear();
    c.chat_key.clear();
    assert(voice::ValidateProviderConfig(c, error));
    for (const auto* url : {"http://localhost", "http://foo.lan", "http://127.0.0.1", "http://172.32.0.1",
                            "http://192.168.00.1", "http://8.8.8.8", "http://10.1", "http://0x0a000001"}) {
        c.chat_base = url;
        assert(!voice::ValidateProviderConfig(c, error));
    }
    for (const auto* url : {"http://10.0.0.1", "http://172.16.0.1:8000/v1/", "http://172.31.255.255"}) {
        c.chat_base = url;
        assert(voice::ValidateProviderConfig(c, error));
    }
}

void TestSpeechChunks() {
    std::vector<std::string_view> chunks;
    const std::string first = std::string(101, 'a') + "。";
    const std::string paragraph = first + std::string(101, 'b') + "\n" + std::string(260, 'c');
    assert(voice::SplitSpeechText(paragraph, chunks));
    assert(chunks.front() == first && chunks[1].back() == '\n');
    std::string long_text;
    while (long_text.size() + 8 <= 4096) long_text += "好😀A";
    assert(voice::SplitSpeechText(long_text, chunks));
    std::string joined;
    for (auto chunk : chunks) {
        assert(voice::contract::ValidText(chunk, 180));
        joined += chunk;
    }
    assert(joined == long_text);
    assert(!voice::SplitSpeechText(long_text + "x", chunks) && chunks.empty());
    assert(!voice::SplitSpeechText(" \n\t", chunks));
    assert(!voice::SplitSpeechText(std::string("\xF0\x9F", 2), chunks));
}
}  // namespace

int main() {
    TestTasks();
    TestTranscriptAndWav();
    TestSettings();
    TestSpeechChunks();
    std::cout << "Voice task, transcript, WAV and endpoint contracts passed.\n";
}
