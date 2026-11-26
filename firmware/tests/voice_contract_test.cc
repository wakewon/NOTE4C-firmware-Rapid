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
    const std::string valid = R"({"status":"ready","items":[{"date":"2028-02-29","time":"15:00","title":"取快递","end_date":null,"end_time":null}]})";
    std::vector<planner::Task> tasks;
    std::string error;
    assert(voice::contract::ParseTasksResponse(Reply(valid), tasks, error));
    assert(error.empty() && tasks.size() == 1 && tasks.front().date == 20280229 && tasks.front().minutes == 900 && tasks.front().title == "取快递" &&
           !tasks.front().id);
    assert(voice::contract::ParseTasksResponse(Reply(With(valid, "\"15:00\"", "null")), tasks, error));
    assert(tasks.front().minutes == -1);

    for (const auto& inner : {With(valid, "2028-02-29", "2027-02-29"), With(valid, "2028-02-29", "明天"),
                              With(valid, "15:00", "24:00"), With(valid, "15:00", "3:00"),
                              With(valid, "\"15:00\"", "1500"), With(valid, "\"date\"", "\"other\""),
                              With(valid, "\"ready\"", "true"), With(valid, "\"取快递\"", "null"),
                              With(valid, "取快递", std::string(121, 'x')), With(valid, "取快递", "   "),
                              With(valid, "取快递", "取\\u0000快递"), With(valid, "取快递", "\\u00ZZ"),
                              With(valid, "取快递", "\\uD800"), With(valid, "取快递", "取\\n快递")}) {
        assert(!voice::contract::ParseTasksResponse(Reply(inner), tasks, error));
        assert(!error.empty() && tasks.empty());
    }
    for (const auto& inner : {"{}", R"({"status":"clarify"})", R"([{"status":"ready"}])", R"({"status":"ready","date":"2028-02-29","time":"15:00","title":"旧格式"})", " ", "null"}) {
        assert(!voice::contract::ParseTasksResponse(Reply(inner), tasks, error));
    }
    const auto outer = Reply(valid);
    for (const auto& bad :
         {outer + " garbage", outer + "{}", std::string("\0", 1) + outer, std::string("\x01", 1) + outer,
          With(outer, "\"index\":0", "\"index\":00"), With(outer, "\"index\":0", "\"index\":0."),
          With(outer, "\"index\":0", "\"index\":0,\"index\":0"), With(outer, "\"stop\"", "\"length\""),
          With(outer, "\"assistant\"", "\"user\""),
          With(outer, "\"content\":", "\"refusal\":\"no\",\"content\":"),
          With(outer, "\"choices\":", "\"error\":{},\"choices\":"),
          Reply(With(valid, "\"title\":", "\"ti\\u0074le\":\"a\",\"title\":")),
          Reply(With(valid, "}", ",\"extra\":false}"))})
        assert(!voice::contract::ParseTasksResponse(bad, tasks, error));
}

void TestModelResponseFormatting() {
    // The same punctuation is data inside a JSON string and syntax outside.
    const std::string title = R"(核对 "{A}"、[B]、\、,}、,]、双逗号,,)";
    const std::string item = R"({"title":)" + JsonString(title) +
        R"(,"date":"2028-02-29","time":"15:00","end_date":null,"end_time":null})";
    const std::string ready = R"({"status":"ready","items":[)" + item + "]}";
    const std::string bom = "\xef\xbb\xbf";
    auto fence = [](const std::string& tag, const std::string& content) {
        return "```" + tag + "\r\n" + content + "\r\n```";
    };
    std::vector<planner::Task> tasks;
    std::string error;
    for (const auto& content : {
            ready, bom + ready, "整理结果如下：\n" + ready, ready + " extra",
            "结果如下：\r\n" + ready + "\r\n请查看。",
            fence("", ready), fence("json", ready), fence("JSON", ready), fence("plain", ready),
            "结果如下：\n" + fence("JSON", ready) + "\n请查收。",
            With(ready, "}]}", ", \n}]}"),   // last member of an item
            With(ready, "}]}", "}, \t]}"),   // last item in the array
            With(ready, "}]}", "}],\r\n}"),  // last root member
            fence("json", With(ready, "}]}", ", }, ], }"))}) {
        assert(voice::contract::ParseTasksResponse(Reply(content), tasks, error));
        assert(error.empty() && tasks.size() == 1);
        const auto& task = tasks.front();
        assert(task.title == title && task.date == 20280229 && task.minutes == 900);
        assert(task.end_date == 0 && task.end_minutes == -1);
    }

    const std::string clarify = R"({"status":"clarify"})";
    const std::string prefix = "结果：\n";
    auto rejected = [&](const std::string& response) {
        // A failed request must also discard the previous successful result.
        tasks.assign(1, planner::Task{});
        assert(!voice::contract::ParseTasksResponse(response, tasks, error));
        assert(tasks.empty() && !error.empty());
    };
    for (const auto& content : {
            ready + "\n" + ready, ready + "\n更正如下：\n" + clarify,
            fence("json", clarify) + "\n" + fence("json", ready),
            "[" + ready + "]", prefix + fence("json", "[" + ready + "]"),
            ready.substr(0, ready.size() - 1), With(ready, "\"time\":", "\"time\" "),
            With(ready, "2028-02-29", "2027-02-29"),
            With(ready, "\"end_date\":null,", ""), With(ready, "\"end_time\":null", "\"end_time\":"),
            With(ready, "\"time\":", R"("t\u0069me":null,"time":)"),
            With(ready, "\"items\":[", "\"items\":[,"),
            With(ready, "}]}", "},,]}"), With(ready, "}]}", ",,}]}"),
            With(ready, "}]}", "}],,}"), With(ready, "\"status\":", ",\"status\":")}) {
        rejected(Reply(content));
    }

    // Wrapper and trailing-comma tolerance applies only to message.content.
    const auto outer = Reply(fence("json", ready));
    rejected("结果：\n" + outer);
    rejected(fence("json", outer));
    rejected(outer.substr(0, outer.size() - 1));
    rejected(outer.substr(0, outer.size() - 1) + ",}");
    rejected(outer + "\n" + outer);
}

void TestIntervalWithNestedPoint() {
    const std::string interval = R"({"title":"值班","date":"2028-02-29","time":"22:00","end_date":"2028-03-01","end_time":"06:00"})";
    const std::string point = R"({"title":"巡检","date":"2028-03-01","time":"02:00","end_date":null,"end_time":null})";
    auto batch = [](const std::string& items) {
        return Reply(R"({"status":"ready","items":[)" + items + "]}");
    };
    std::vector<planner::Task> tasks;
    std::string error;
    assert(voice::contract::ParseTasksResponse(batch(interval + "," + point), tasks, error));
    assert(tasks.size() == 2 && tasks[0].date == 20280229 && tasks[0].minutes == 1320 &&
           tasks[0].end_date == 20280301 && tasks[0].end_minutes == 360);
    assert(tasks[1].title == "巡检" && tasks[1].minutes == 120 && !tasks[1].end_date);
    const auto all_day = With(point, "\"02:00\"", "null");
    assert(voice::contract::ParseTasksResponse(batch(all_day), tasks, error));
    assert(tasks.front().minutes == -1 && !tasks.front().end_date);
    for (const auto& invalid : {With(interval, "2028-03-01", "2028-02-28"), With(interval, "22:00", "24:00"),
                                With(interval, "\"06:00\"", "null"), With(interval, "\"22:00\"", "null"),
                                With(point, "\"end_date\":null,", ""), With(point, "巡检", " "),
                                With(point, "2028-03-01", "2028-02-30")}) {
        assert(!voice::contract::ParseTasksResponse(batch(point + "," + invalid), tasks, error));
        assert(tasks.empty());
    }
    for (const auto& invalid : {batch(""), batch(point + "," + point), batch("null"), batch("1,2,3,4,5"),
                                Reply(R"({"status":"clarify","items":[]})")}) {
        assert(!voice::contract::ParseTasksResponse(invalid, tasks, error) && tasks.empty());
    }
}

// "done" names tasks by their 1-based position in the list sent with the
// request, never anything else, and never together with new items.
void TestCompletion() {
    std::vector<planner::Task> listed{{11, 20261126, 540, "买菜"}, {12, 20261126, -1, "交报告"},
                                      {13, 20261126, 1080, "跑步"}};
    voice::Intent intent;
    std::string error;
    assert(voice::contract::ParseIntentResponse(Reply(R"({"status":"done","done":[3,1]})"), listed, intent, error));
    assert(error.empty() && intent.add.empty() && intent.complete.size() == 2);
    assert(intent.complete[0].id == 13 && intent.complete[1].id == 11 && intent.complete[1].title == "买菜");
    for (const auto& inner : {R"({"status":"done","done":[]})", R"({"status":"done","done":[4]})",
                              R"({"status":"done","done":[0]})", R"({"status":"done","done":[1.5]})",
                              R"({"status":"done","done":["1"]})", R"({"status":"done","done":[2,2]})",
                              R"({"status":"done","done":1})", R"({"status":"done"})",
                              R"({"status":"done","done":[1],"items":[]})",
                              R"({"status":"done","done":[1,2,3,1]})"}) {
        assert(!voice::contract::ParseIntentResponse(Reply(inner), listed, intent, error));
        assert(!error.empty() && intent.add.empty() && intent.complete.empty());
    }
    // Without a list there is nothing to complete, and the additions-only
    // parser refuses a completion outright.
    assert(!voice::contract::ParseIntentResponse(Reply(R"({"status":"done","done":[1]})"), {}, intent, error));
    assert(error == "当天没有未完成的待办");
    std::vector<planner::Task> tasks;
    assert(!voice::contract::ParseTasksResponse(Reply(R"({"status":"done","done":[1]})"), tasks, error));
    const std::string add = R"({"status":"ready","items":[{"date":"2026-11-27","time":null,"title":"取快递","end_date":null,"end_time":null}]})";
    assert(voice::contract::ParseIntentResponse(Reply(add), listed, intent, error));
    assert(intent.complete.empty() && intent.add.size() == 1 && intent.add[0].minutes == -1);
    assert(!voice::contract::ParseIntentResponse(Reply(R"({"status":"clarify"})"), listed, intent, error));
    assert(error == "请说明要添加的事项，或要完成哪一项");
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
    TestCompletion();
    TestTasks();
    TestModelResponseFormatting();
    TestIntervalWithNestedPoint();
    TestTranscriptAndWav();
    TestSettings();
    TestSpeechChunks();
    std::cout << "Voice task, transcript, WAV and endpoint contracts passed.\n";
}
