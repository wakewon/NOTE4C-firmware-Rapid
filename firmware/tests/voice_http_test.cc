#include "common/voice_provider.h"
#include "esp_http_client.h"

#include <cassert>
#include <cstdio>

uint32_t esp_random() { return 42; }

int main() {
    using http_fixture::response;
    voice::ProviderConfig cfg;
    cfg.allow_lan_mock = true;
    cfg.chat_base = cfg.audio_base = "http://192.168.1.20:18787";
    std::vector<int16_t> samples;
    std::string error;
    voice::SpeechAttempt attempt{900};
    auto synthesize = [&] {
        const bool ok = voice::Synthesize(cfg, "测试提醒", samples, error, &attempt);
        assert(http_fixture::active_clients == 0);
        assert(http_fixture::initial_timeout_ms == attempt.timeout_ms);
        return ok;
    };

    response.content_type = "audio/pcm";
    response.body.assign(120, '\1');
    assert(synthesize() && samples.size() == 40 && !attempt.retryable);
    for (int status : {408, 500, 502, 503, 504}) {
        response.status = status;
        assert(!synthesize() && attempt.retryable && samples.empty());
    }
    for (int status : {400, 401, 403, 404, 429}) {
        response.status = status;
        assert(!synthesize() && !attempt.retryable);
    }

    response.status = 200;
    response.complete = false;
    assert(!synthesize() && attempt.retryable);
    response.complete = true;
    response.content_type = "application/json";
    assert(!synthesize() && !attempt.retryable);
    response.content_type = "audio/pcm";
    response.body = "abc";
    assert(!synthesize() && !attempt.retryable);

    response.body.assign(320, '\1');
    response.read_cost_us = 600000; // Each fixture read supplies at most 80 bytes.
    assert(!synthesize() && attempt.retryable && http_fixture::last_timeout_ms == 300);
    response.read_cost_us = 0;
    assert(voice::Synthesize(cfg, "预取", samples, error));
    assert(http_fixture::initial_timeout_ms > attempt.timeout_ms && http_fixture::active_clients == 0);
    puts("Due speech transfer deadlines, transient failures, invalid audio and prefetch passed.");
}
