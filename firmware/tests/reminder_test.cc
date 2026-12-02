#include "common/reminder_cache.h"
#include "common/reminders.h"
#include "boards/zectrix-s3-epaper-4.2/ssd2683_fast_bw.h"
#include "common/time_zone.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <unistd.h>

using namespace reminder;
static void TestNoticeDwell() {
    constexpr int64_t second = 1000000;
    ssd2683_fast_bw::ColorFrameClock glass;
    constexpr std::array presets{10, 30, 60, 120, 180, 300, 600, 0};
    assert(kDefaultHoldSeconds == 120);
    int current = 0;
    for (int preset : presets) {
        assert(NextHoldSeconds(current) == preset && HoldSecondsFromStorage(preset) == preset);
        current = preset;
    }
    for (int s = -1; s <= 601; ++s)
        assert(ValidHoldSeconds(s) == (std::find(presets.begin(), presets.end(), s) != presets.end()));
    assert(HoldSecondsFromStorage(90) == 120 && HoldSecondsFromStorage(150) == 180);
    for (int s : {210, 240, 270}) assert(HoldSecondsFromStorage(s) == 300);
    for (int s : {-1, 11, 330, 599, 601}) assert(HoldSecondsFromStorage(s) == kDefaultHoldSeconds);
    glass.Track(1);
    const auto old = glass.Frame();
    // A second alarm arrives while the old snapshot is still being sent.
    glass.Track(2);
    glass.Presented(old, 100 * second);
    assert(!NoticeExpired(glass.Started(2), 500 * second, 30));
    const auto latest = glass.Frame();
    // A 23-second full refresh outlasts the 10-second preset. It can close
    // at completion, but input must still target the notice during the waveform.
    assert(!NoticeExpired(glass.Started(latest), 532 * second, 10));
    glass.Presented(latest, 510 * second);
    assert(NoticeExpired(glass.Started(latest), 533 * second, 10));
    assert(!NoticeExpired(glass.Started(latest), 533 * second, 30));
    glass.Track(latest);
    glass.Presented(latest, 535 * second);  // status redraw during dwell
    for (int s : kTimedHoldSeconds) {
        assert(!NoticeExpired(glass.Started(latest), (510+s)*second-1, s));
        assert(NoticeExpired(glass.Started(latest), (510+s)*second, s));
    }
    assert(!NoticeExpired(glass.Started(latest), 86400 * second, 0));
    glass.Track(3);  // manually navigating back to the first alarm is a new frame
    assert(!glass.Started(3) && !glass.Started(latest));
    glass.Presented(3, 600 * second);
    assert(NoticeExpired(glass.Started(3), 720 * second, kDefaultHoldSeconds));
    glass.Track(0);  // dismissed before another queued refresh starts
    glass.Presented(3, 730 * second);
    assert(!glass.Started(3) && !glass.Started(0));
}

int main() {
    TestNoticeDwell();
    planner::Task night{1,20261231,1430,"跨年夜班"};
    night.end_date = 20270101; night.end_minutes = 120;
    planner::Task point{2,20270101,30,"检查阀门"};
    auto overlap = point; overlap.id = 3; overlap.title = "点名";
    const auto start = StartEpoch(night);
    const auto during = StartEpoch(point);
    assert(start == 1798732200 && during == start+40*60);
    for (int hours : {1, 3, 6, 12, 24, 48, 72}) {
        assert(InCacheWindow(point, during - hours * 3600, hours));
        assert(!InCacheWindow(point, during - hours * 3600 - 1, hours));
        assert(!InCacheWindow(point, during, hours));
    }
    assert(!InCacheWindow(point, during - 1, 0));
    assert(IsDue(night,start) && !IsDue(night,start-1));
    assert(IsDue(point,during+kGrace) && !IsDue(point,during+kGrace+1));
    assert(IsDue(overlap,during) && IsDue(point,during) && !IsDue(night,during));
    auto all_day = point; all_day.minutes = -1;
    assert(!InCacheWindow(all_day,during-1,72) && !IsDue(all_day,during));
    auto done = point; done.done = true; assert(!IsDue(done,during));
    auto fired = point; fired.reminded = true; assert(!IsDue(fired,during));
    assert(SpeechText(night).starts_with("日程开始") && SpeechText(point).starts_with("待办提醒"));
    assert(CacheName(night) != CacheName(point) && CacheName(point) != CacheName(overlap));
    auto edit = point; edit.title = "新标题"; assert(CacheName(edit) != CacheName(point));
    edit = point; edit.date = 20270102; assert(CacheName(edit) != CacheName(point));
    // The same civil minute is a later instant further west.
    time_zone::Apply(5 * 60 + 30);
    assert(StartEpoch(night) == start + 150 * 60 && CacheName(night) == CacheName(night));
    time_zone::Apply(-3 * 60 - 30);
    assert(StartEpoch(night) == start + (8 * 60 + 210) * 60);
    assert(time_zone::Label(330) == "UTC+05:30" && time_zone::Label(-210) == "UTC-03:30" &&
           time_zone::Label(0) == "UTC+00:00");
    assert(!time_zone::ValidOffset(-13 * 60) && !time_zone::ValidOffset(481) && time_zone::ValidOffset(345));
    time_zone::Apply(time_zone::kDefaultOffsetMinutes);
    assert(StartEpoch(night) == start);
    for (int n = -32768; n <= 32767; n+=97)
        assert(std::abs(DecodeSample(EncodeSample(n))-n) < 1200);
    assert(DecodeSample(EncodeSample(0)) == 0);
    const auto dir = std::filesystem::current_path();
    char temp[] = "/tmp/note4c-reminder-XXXXXX";
    assert(mkdtemp(temp) && chdir(temp)==0);
    std::ofstream("photo.2bp") << "keep";
    std::vector<std::string> names{CacheName(night), CacheName(point), CacheName(overlap)};
    std::vector<int16_t> pcm(kCacheSampleLimit*2, -9876);
    assert(IsCacheName(names[0].c_str()) && !IsCacheName("rm00../x.g7"));
    assert(!cache::Save(names,names[2],pcm,65536));
    assert(cache::Save(names,names[2],pcm,kCacheBytes));
    assert(cache::Save(names,names[1],pcm,kCacheBytes));
    assert(cache::Save(names,names[0],pcm,kCacheBytes));
    auto files=cache::Reconcile(names);
    assert(cache::Has(files,names[0]) && cache::Has(files,names[1]) && !cache::Has(files,names[2]));
    std::vector<uint8_t> encoded;
    assert(cache::Load(names[0],encoded) && encoded.size()==pcm.size()/2);
    assert(std::all_of(encoded.begin(),encoded.end(),[](auto b){return b==EncodeSample(-9876);}));
    std::ofstream(names[0],std::ios::binary|std::ios::app).put('!');
    assert(!cache::Load(names[0],encoded));
    std::ofstream("remind.tmp") << "incomplete";
    cache::Reconcile({});
    assert(!std::filesystem::exists("remind.tmp") && !std::filesystem::exists(names[1]) &&
           std::filesystem::exists("photo.2bp"));
    std::filesystem::current_path(dir); std::filesystem::remove_all(temp);
    puts("reminder timing, cache identity, quota, corruption and audio tests passed");
}
