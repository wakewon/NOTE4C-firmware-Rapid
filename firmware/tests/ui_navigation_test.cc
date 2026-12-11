#include "ui/renderers/rawdraw/calendar_renderer.h"
#include "ui/renderers/rawdraw/settings_renderer.h"
#include "ui/renderers/rawdraw/ap_transfer_renderer.h"
#include "rawdraw/planner_font.h"
#include "rawdraw/rawdraw.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <algorithm>
#include "settings.h"
#include "boards/zectrix-s3-epaper-4.2/ssd2683_fast_bw.h"
using namespace rawdraw;
using K = ButtonEvent;
int64_t clock_us=1;
int64_t esp_timer_get_time() {return clock_us;}
int test_view=0;
std::vector<planner::Task> fixture;
uint32_t version=1,last_toggle=0;
std::vector<planner::Task> calendar_fixture;
#include "common/almanac.h"
namespace almanac { Info Lookup(int) {return {};} uint32_t Revision() {return 0;} }
namespace management { std::string ScreenCode() {return "01234567";} }
namespace outlook {
uint32_t last_check=0;
bool CheckEvent(const std::string& key,bool done,uint32_t) {planner::Task t;t.event_key=key;return planner::CheckCalendarEvent(t,done);}
bool RequestCheck(uint32_t id,uint32_t,bool done) {last_check=done?id:0;return true;}
bool Busy(){return false;}
uint32_t Revision() { return 0; }
bool AppendCached(std::vector<planner::Task>& tasks, uint32_t& rev, int) {
    rev=0;
    tasks.insert(tasks.end(), calendar_fixture.begin(), calendar_fixture.end());
    return true;
}
}
namespace time_zone { int OffsetMinutes() { return 480; } }
namespace planner {
bool ReadTasks(std::vector<Task>& dest,uint32_t* rev,bool) {dest=fixture;*rev=version;return true;}
uint32_t Revision() {return version;}
std::string last_event;
bool CheckCalendarEvent(const Task& t,bool done,uint32_t,int) { last_event = done ? t.event_key : ""; return true; }
bool SetDone(uint32_t id,bool value) {
    for (auto& t : fixture) if (t.id == id) {
        t.done = value;
        t.completed_date = value ? Today() : 0;
        t.completion_order = value ? version + 1 : 0;
        last_toggle = id;
        ++version;
        return true;
    }
    return false;
}
}
extern const lv_font_t SourceHanSansSC_Regular_slim{},SourceHanSansSC_Medium_slim{};
const lv_font_t font_zectrix_16_1{},font_zectrix_48_1{};
extern const lv_font_t fa_settings_16{};
static void TestCheckedRows() {
    const int today = planner::Today(), yesterday = planner::AddDays(today, -1);
    fixture = {{10,yesterday,600,"还书"}, {1,today,-1,"整理"}, {2,today,-1,"报销"},
               {3,today,-1,"回信"}, {4,today,-1,"读书"}, {5,today,-1,"买菜"},
               {20,today,-1,"较早完成",true}};
    fixture[5].undated = true;
    fixture.back().completed_date = today;
    fixture.back().completion_order = 1;
    calendar_fixture.clear();
    ++version;
    test_view = 0;
    CalendarRenderer cal;
    cal.Init(400,300);
    std::array<uint8_t,30000> actual{}, expected{};
    auto draw = [&] { cal.Render(actual.data(),400,300); };
    auto press = [&](K::Type k) { assert(cal.HandleInput({k})); draw(); };
    // Compare the actual list, including the checkbox, scroll window and focus,
    // to the individually specified row order after each user action.
    auto expect = [&](std::initializer_list<uint32_t> ids, int cursor) {
        std::vector<const planner::Task*> rows;
        for (auto id : ids) {
            auto it = std::find_if(fixture.begin(),fixture.end(),[&](const auto& t) { return t.id == id; });
            assert(it != fixture.end());
            rows.push_back(&*it);
        }
        DrawPlanner(expected.data(),400,300,PlannerView::Day,today,today,fixture,cursor,{},false,{},false,{},&rows);
        for (int y=48; y<222; ++y)
            for (int x=148; x<392; ++x)
                assert(get_pixel(actual.data(),400,x,y) == get_pixel(expected.data(),400,x,y));
    };
    draw();
    expect({10,1,2,3,4,5,20},-1);
    press(K::kDownClick); press(K::kBootClick);
    assert(fixture[0].done && fixture[0].date == yesterday && fixture[0].completed_date == today);
    expect({10,1,2,3,4,5,20},0);
    press(K::kBootClick);
    assert(!fixture[0].done && !fixture[0].completed_date);
    expect({10,1,2,3,4,5,20},0);
    press(K::kBootClick); press(K::kDownClick); press(K::kBootClick);
    expect({10,1,2,3,4,5,20},1);
    press(K::kUpLongPress);
    expect({10,1,2,3,4,5,20},-1);
    assert(!cal.TakeCompletionRefresh());
    clock_us+=20000001;
    draw();
    expect({2,3,4,5,1,10,20},-1);
    assert(cal.TakeCompletionRefresh() && !cal.TakeCompletionRefresh());
    press(K::kUpClick); press(K::kUpClick);
    expect({2,3,4,5,1,10,20},5);
    press(K::kBootClick);
    assert(last_toggle == 10 && !fixture[0].done && planner::Overdue(fixture[0],today,0));
    clock_us+=20000001;
    draw();
    expect({10,2,3,4,5,1,20},-1);

    // A completed reminder moves across a week/month boundary. The original
    // calendar interval remains on the calendar, and its check is reachable on completion day.
    planner::Task todo{11,20260131,780,"跨月待办",true};
    todo.completed_date=20260202;
    auto event=todo; event.id=12; event.kind=planner::ItemKind::Calendar;
    std::vector<planner::Task> tasks{todo,event};
    for (auto view : {PlannerView::Day, PlannerView::Week, PlannerView::Month}) {
        const auto old=PlannerPeriodTasks(view,20260131,tasks,20260202,0);
        assert(old.size()==1 && old[0]->id==12);
        const auto current=PlannerPeriodTasks(view,20260202,tasks,20260202,0);
        assert(current.size()==(view==PlannerView::Day ? 2u : 1u) && current[0]->id==11);
    }
}
// After the chosen minute today's day view lists tomorrow under its own list.
// Tomorrow is only shown: the cursor keeps to today's rows.
static void TestNextDay() {
    const int today = planner::Today(), tomorrow = planner::AddDays(today, 1), yesterday = planner::AddDays(today, -1);
    using KI = planner::ItemKind;
    auto task = [](uint32_t id, int date, int minute, const char* title, KI kind = KI::Todo, int end = 0, int end_min = -1) {
        planner::Task t{id, date, minute, title};
        t.kind = kind; t.end_date = end; t.end_minutes = end_min;
        return t;
    };
    fixture = {task(1, yesterday, 600, "逾期"), task(2, today, -1, "今天一"), task(3, today, -1, "今天二"),
               task(4, today, 1320, "跨夜", KI::Calendar, tomorrow, 120),
               task(30, tomorrow, 900, "下午"), task(31, tomorrow, 540, "九点"),
               task(32, tomorrow, 510, "晨会", KI::Calendar, tomorrow, 570), task(33, tomorrow, -1, "全天"),
               task(34, tomorrow, -1, "生日", KI::Holiday, planner::AddDays(tomorrow, 1), 0)};
    calendar_fixture.clear();
    ++version;
    test_view = 0;
    // Tomorrow is by the clock (the day list puts to-dos before events), without
    // the range already on today's list or a board entry.
    const auto next = NextDayItems(tomorrow, fixture, today, 0);
    std::vector<uint32_t> ids;
    for (auto* t : next) ids.push_back(t->id);
    assert((ids == std::vector<uint32_t>{33, 32, 31, 30}));
    assert(SetNextDayFromMinute(0));
    CalendarRenderer cal;
    cal.Init(400, 300);
    std::array<uint8_t, 30000> actual{}, expected{};
    auto draw = [&] { cal.Render(actual.data(), 400, 300); };
    auto press = [&](K::Type k) { assert(cal.HandleInput({k})); draw(); };
    auto rows_of = [&](std::initializer_list<uint32_t> list) {
        std::vector<const planner::Task*> rows;
        for (auto id : list) {
            auto it = std::find_if(fixture.begin(), fixture.end(), [&](const auto& t) { return t.id == id; });
            assert(it != fixture.end());
            rows.push_back(&*it);
        }
        return rows;
    };
    auto expect = [&](std::initializer_list<uint32_t> today_ids, std::initializer_list<uint32_t> next_ids, int cursor) {
        const auto rows = rows_of(today_ids);
        const NextDaySection section{tomorrow, rows_of(next_ids)};
        DrawPlanner(expected.data(), 400, 300, PlannerView::Day, today, today, fixture, cursor, {}, false, {}, false, {},
                    &rows, section);
        for (int y = 48; y < 250; ++y)
            for (int x = 148; x < 392; ++x)
                assert(get_pixel(actual.data(), 400, x, y) == get_pixel(expected.data(), 400, x, y));
    };
    draw();
    expect({1, 2, 3, 4}, {33, 32, 31, 30}, -1);
    // Down past today's last row wraps to its first; up starts at its last.
    for (int i = 0; i < 4; ++i) press(K::kDownClick);
    expect({1, 2, 3, 4}, {33, 32, 31, 30}, 3);
    press(K::kDownClick);
    expect({1, 2, 3, 4}, {33, 32, 31, 30}, 0);
    press(K::kUpLongPress);
    press(K::kUpClick);
    expect({1, 2, 3, 4}, {33, 32, 31, 30}, 3);
    press(K::kUpClick); press(K::kBootClick);
    assert(last_toggle == 3);
    expect({1, 2, 3, 4}, {33, 32, 31, 30}, 2);
    clock_us += 20000001;
    draw();
    expect({1, 2, 4, 3}, {33, 32, 31, 30}, -1);
    // The next day appears at the chosen minute: the page asks to be redrawn then.
    assert(SetNextDayFromMinute(23 * 60 + 59));
    draw();
    const time_t now = time(nullptr);
    struct tm local{};
    assert(localtime_r(&now, &local));
    if (local.tm_hour * 60 + local.tm_min < 23 * 60 + 59) {
        const time_t due = cal.BoardDeadline();
        assert(localtime_r(&due, &local) && local.tm_hour == 23 && local.tm_min == 59 && local.tm_sec == 0);
    }
    assert(SetNextDayFromMinute(-1));
    draw();
    assert(!cal.BoardDeadline());
}

int main(){
    // The next day's section follows the real clock; its own test turns it on.
    assert(SetNextDayFromMinute(-1) && NextDayFromMinute() == -1);
    std::array<uint8_t,30000> fb{};
    ApTransferRenderer web;
    web.Init(400, 300);
    web.SetState(ApTransferRenderer::kConnecting);
    web.Render(fb.data(), 400, 300);
    // Compare each complete line with the same font drawn independently on paper.
    auto expect_line = [&](int x, int y, const char* label, Color color) {
        decltype(fb) expected;
        expected.fill(0x55);
        assert(x + MeasureTextWidth(label, &planner_pixel_16) < 400);
        DrawText(expected.data(), 400, x, y, label, &planner_pixel_16, color, 300);
        for (int row = y; row < y + 16; ++row)
            for (int col = x; col < 400; ++col)
                assert(get_pixel(fb.data(), 400, col, row) == get_pixel(expected.data(), 400, col, row));
    };
    expect_line(104, 104, "连上后显示局域网地址", BLACK);
    expect_line(104, 127, "连接失败时自动开启设备热点", BLACK);
    auto ssid = std::string(32, 'W');
    web.SetInstructionContent("网页管理", ssid, "", "http://192.0.2.1/", "", true);
    web.Render(fb.data(), 400, 300);
    expect_line(20, 84, ssid.c_str(), BLACK);
    expect_line(20, 216, "网页编辑码  01234567", RED);
    web.SetInstructionContent("网页管理", "InkScreen-AP", "temporary", "http://192.168.4.1/", "", false);
    web.Render(fb.data(), 400, 300);
    expect_line(20, 216, "网页编辑码  01234567", RED);
    assert(DescribePlannerDay(20261130).seasonal == "大雪 7天后");
    assert(DescribePlannerDay(20261207).seasonal == "大雪" && DescribePlannerDay(20261207).occasion);
    assert(DescribePlannerDay(20260217).seasonal == "春节");
    assert(DescribePlannerDay(20260216).seasonal == "除夕");
    assert(DescribePlannerDay(20260101).seasonal == "元旦");
    assert(DescribePlannerDay(20261001).seasonal == "国庆节");
    assert(DescribePlannerDay(20260230).lunar.empty());
    for(int date : {20261130,20261207,20260217,20260101,20501231}) {
        for(const auto& notice : {std::string{},std::string{"录音已保存"}}) {
            DrawPlanner(fb.data(),400,300,PlannerView::Day,date,date,{},-1,notice);
        }
    }
    std::vector<planner::Task> priority{
        {1,20261130,-1,"昨日截止"}, {2,20261201,-1,"今天交表"}, {3,20261201,540,"晨会",false,0,20261201,615,false,planner::ItemKind::Calendar},
        {4,20261201,480,"八点截止"}, {5,20261201,-1,"想读的书"}, {6,20261201,-1,"已完成",true},
        {7,20261201,-1,"生日",false,0,20261202,0,false,planner::ItemKind::Holiday}};
    priority[4].undated = true;
    auto ordered = PlannerPeriodTasks(PlannerView::Day,20261201,priority,20261201,500);
    std::vector<uint32_t> ids;
    for (auto* task : ordered) ids.push_back(task->id);
    assert((ids == std::vector<uint32_t>{1,4,2,3,5,6,7}));
    assert(PlannerPeriodTasks(PlannerView::Day,20261202,priority,20261201,500).empty());
    // A bulletin preempts the board for its first slot. Normal turns resume
    // at the half hour. A single permanent entry never needs a timer wake.
    auto now=int64_t(1800000000);
    assert(bulletin::SetRotationMinutes(10) && bulletin::RotationMinutes()==10);
    assert(!bulletin::SetRotationMinutes(0) && bulletin::RotationMinutes()==10);
    assert(bulletin::NextChange(now,2,{},0,600)==(now/600+1)*600);
    assert(bulletin::SetRotationMinutes(30));
    std::vector<planner::Task> anniversaries;
    for (int d : {20270105,20270102,20270102}) {
        planner::Task t{0,d,-1,"anniversary"};t.kind=planner::ItemKind::Holiday;anniversaries.push_back(t);
    }
    assert(rawdraw::NextAnniversaries(anniversaries,20261230).size()==2);
    assert(planner::DaysBetween(20261230,20270102)==3);
    assert(!bulletin::NextChange(now,1,{}));
    auto next_slot=(now/bulletin::kPeriod+1)*bulletin::kPeriod;
    assert(bulletin::NextChange(now,2,{})==next_slot);
    assert(bulletin::NextChange(now,2,{},345)==now+900);
    assert(!bulletin::Publish(std::string(121,'x'),60,now));
    assert(bulletin::Publish("地铁临时改线",60,now));
    auto before=bulletin::Revision();
    assert(bulletin::Publish("地铁临时改线",60,now+1) && bulletin::Revision()==before);
    auto live=bulletin::Current(now);
    assert(live.text=="地铁临时改线" && bulletin::Index(now,3,live)==0);
    assert(bulletin::Index(next_slot,3,live)==1 && bulletin::Current(live.expires).text.empty());
    assert(bulletin::NextChange(now,0,live)==live.expires);
    bulletin::Message late{"晚到的资讯",next_slot-1,next_slot+3600};
    assert(bulletin::Index(next_slot,2,late)==0);
    assert(bulletin::NextChange(next_slot,1,late)==late.received+1800);
    std::vector<planner::Task> exhibits{{2,20261207,-1,"全天活动一",false,0,20261208,0,false,planner::ItemKind::Holiday},
                                       {3,20261207,-1,"全天活动二",false,0,20261208,0,false,planner::ItemKind::Holiday}};
    auto drawBoard=[&](int64_t t){DrawPlanner(fb.data(),400,300,PlannerView::Day,20261207,20261207,exhibits,-1,{},false,{},false,{t,live,false});};
    drawBoard(now);auto first=fb;drawBoard(now+1);assert(first==fb);
    drawBoard(next_slot);assert(first!=fb);
    assert(std::equal(first.begin(),first.begin()+250*100,fb.begin()));  // the one-line board starts at 250
    assert(bulletin::Publish("",60,now) && bulletin::Current(now).text.empty());
    // Measure the date ink itself: the corner count must not move a single-
    // or double-digit date, even with six weeks and both footers visible.
    for (int first_date : {20210201, 20261201, 20260801}) {
        const int offset = planner::Weekday(first_date);
        const int days = planner::DaysInMonth(first_date / 10000, first_date / 100 % 100);
        const int rows = (offset + days + 6) / 7;
        for (int number : {9, 28}) {
            const int date = first_date + number - 1;
            const int slot = offset + number - 1;
            const int left = 8 + slot % 7 * 384 / 7;
            const int right = 8 + (slot % 7 + 1) * 384 / 7;
            for (bool focused : {false, true}) {
                const int bottom = focused ? kFooterTop - 6 - 30 : 294;
                const int top = 111 + slot / 7 * (bottom - 111) / rows;
                const int end = 111 + (slot / 7 + 1) * (bottom - 111) / rows;
                for (int open : {0, 1, 9, 10, 12, 123}) {
                    std::vector<planner::Task> tasks(open + 1, {1, date, -1, "安排"});
                    tasks.front().done = true;
                    for (bool today : {false, true}) {
                        DrawPlanner(fb.data(), 400, 300, PlannerView::Month, date,
                                    today ? date : first_date, tasks, focused ? 0 : -1, focused ? "已保存" : "");
                        const Color date_ink = today ? WHITE : BLACK;
                        int xmin = right, xmax = left, ymin = end, ymax = top;
                        for (int y = top + 2; y < end - 2; ++y) {
                            for (int x = left + 3; x < right - 17; ++x) {
                                if (get_pixel(fb.data(), 400, x, y) != date_ink) continue;
                                xmin = std::min(xmin, x); xmax = std::max(xmax, x);
                                ymin = std::min(ymin, y); ymax = std::max(ymax, y);
                            }
                        }
                        assert(xmax - xmin + 1 == (number < 10 ? 9 : 19) && ymax - ymin + 1 == 14);
                        assert(std::abs((xmin-left) - (right-1-xmax)) <= 1);
                        assert(std::abs((ymin-top) - (end-2-ymax)) <= 1);
                        if (!open) continue;

                        const Color badge = today ? YELLOW : BLACK, ink = today ? BLACK : WHITE;
                        const int w = open > 9 ? 14 : 10, x = right - 3 - w, y = end - 17;
                        assert(x - xmax >= 2);
                        auto expected = fb;
                        DrawRect(expected.data(), 400, {x,y,w,14}, badge);
                        DrawText(expected.data(), 400, x+1, y-2, std::to_string(std::min(open,9)).c_str(),
                                 &planner_pixel_16, ink, 300);
                        if (open > 9) {
                            DrawHLine(expected.data(), 400, y+10, x+8, x+12, ink);
                            DrawVLine(expected.data(), 400, x+10, y+8, y+12, ink);
                        }
                        assert(expected == fb);
                        assert(ssd2683_fast_bw::SemanticIsFastBlack(badge) != ssd2683_fast_bw::SemanticIsFastBlack(ink));
                    }
                }
            }
        }
    }
    int glyphs=0;for(unsigned ch=0;ch<=65535;++ch){
        lv_font_glyph_dsc_t d{};if(!lv_font_get_glyph_dsc(&planner_pixel_16,&d,ch,0))continue;
        assert(d.box_h==16 && (d.box_w==8||d.box_w==16) && d.adv_w==d.box_w);
        assert(rawdraw_get_glyph_bitmap(&d)); ++glyphs;
    }
    assert(glyphs == 21824); printf("%d glyphs decoded\n",glyphs);
    for(int p=0;p<kHelpPageCount;++p){auto before=fb;DrawKeyHelp(fb.data(),400,300,p,{});assert(before!=fb);}
    assert(MoveDesktopCursor(DesktopMenuItem::Planner,-1)==DesktopMenuItem::Help);
    assert(MoveDesktopCursor(DesktopMenuItem::Help,1)==DesktopMenuItem::Planner);
    ssd2683_fast_bw::MenuRefreshWindow burst;
    burst.Note(1000);
    assert(burst.deadline == 111000);
    burst.Note(101000);
    assert(burst.deadline == 241000);
    burst.Note(221000);
    assert(burst.deadline == 381000);
    burst.Note(371000);
    assert(burst.deadline == 501000);
    burst.Note(491000);
    assert(burst.deadline == 501000);
    burst.Note(900000);  // A new burst during the controller cooldown starts its own window.
    assert(burst.deadline == 1010000);
    burst = {};
    burst.Note(1000000);
    assert(burst.deadline == 1110000);
    using ssd2683_fast_bw::NeedsPreflash;
    assert(NeedsPreflash(true, false, 0));
    for (int pixels = 0; pixels < 256; ++pixels) {
        bool native_color = false;
        for (int shift : {0, 2, 4, 6}) {
            const int pixel = (pixels >> shift) & 3;
            native_color |= pixel == WHITE || pixel == RED;
        }
        assert(NeedsPreflash(true, true, pixels) == native_color);
        assert(!NeedsPreflash(false, true, pixels));
    }
    // Focus must remain distinguishable after white and yellow collapse to the same fast ink.
    auto fast_frame = [&]() {
        auto reduced = fb;
        std::transform(fb.begin(), fb.end(), reduced.begin(), ssd2683_fast_bw::SemanticByteToBlackNibble);
        return reduced;
    };
    std::vector<decltype(fb)> mode_frames;
    for (int i = 0; i < kDesktopMenuCount; ++i) {
        DrawDesktopMenu(fb.data(), 400, 300, static_cast<DesktopMenuItem>(i), true, false);
        auto current = fast_frame();
        assert(std::find(mode_frames.begin(), mode_frames.end(), current) == mode_frames.end());
        mode_frames.push_back(current);
    }
    SettingsRenderer set;int actions=0;
    using T=SettingsItemType;
    set.SetItems({{"系统","",nullptr,T::Section},{"重启","",nullptr,T::Action,false,[&]{++actions;}},
                  {"日程","",nullptr,T::Section},{"提醒","",nullptr,T::Checkbox,false,[&]{++actions;}},{"音量"},
                  {"空标签","",nullptr,T::Section}});
    set.Init(400,300);
    auto key=[&](K::Type k){bool handled=set.HandleInput({k});set.Render(fb.data(),400,300);return handled;};
    assert(set.GetSelectedIndex()==0);key(K::kDownClick);assert(set.GetSelectedIndex()==2);
    assert(get_pixel(fb.data(),400,148,49)==BLACK);
    key(K::kBootClick);assert(set.GetSelectedIndex()==3 && !actions);
    assert(get_pixel(fb.data(),400,148,49)==YELLOW && get_pixel(fb.data(),400,148,71)==RED);
    auto first_option = fast_frame();
    key(K::kUpClick);assert(set.GetSelectedIndex()==4 && fast_frame() != first_option);
    key(K::kDownClick);assert(set.GetSelectedIndex()==3);key(K::kBootClick);assert(actions==1);
    assert(key(K::kUpLongPress));assert(set.GetSelectedIndex()==2 && !key(K::kUpLongPress));
    key(K::kDownClick);key(K::kBootClick);assert(set.GetSelectedIndex()==5);key(K::kDownClick);assert(set.GetSelectedIndex()==0);
    set.SetItems({});set.Render(fb.data(),400,300);
    const std::vector<planner::Task> scheduled={{1,20260309,60,"跨天",false,0,20260312,0},{2,20260311,-1,"全天"},{3,20260311,90,"早晨"},{4,20260312,0,"午夜"},{5,20260324,-1,"月底"}};
    for(auto v:{PlannerView::Day,PlannerView::Week,PlannerView::Month}){
        fixture=scheduled;
        ++version;
        auto items=PlannerPeriodTasks(v,20260311,fixture);
        assert(items.size()==(v==PlannerView::Day?3:v==PlannerView::Week?4:5));
        assert(std::count_if(items.begin(),items.end(),[](auto t){return t->id==1;})==1);
        test_view=(int)v;
        CalendarRenderer cal;cal.Init(400,300);cal.ShowResult(20260311,"",false);
        auto render=[&]{cal.Render(fb.data(),400,300);};
        auto press=[&](K::Type k){cal.HandleInput({k});render();};
        render(); const auto unfocused_period=fb;
        last_toggle=0;press(K::kBootClick);assert(!last_toggle && fb!=unfocused_period);
        cal.Init(400,300);cal.ShowResult(20260311,"",false);render();assert(fb==unfocused_period);
        assert(cal.TakePageChange()); // The result moved the view to its date.
        press(K::kUpClick);press(K::kBootClick);assert(last_toggle==items.back()->id);
        press(K::kDownClick);press(K::kBootClick);assert(last_toggle==items.front()->id);
        assert(!cal.TakePageChange()); // Cursor moves and checks stay differential updates.
        press(K::kBootDoubleClick);assert(cal.BrowsingDates() && !cal.TakePageChange()); auto date_frame=fb;
        clock_us+=19000000;assert(!cal.InteractionExpired());
        press(K::kDownClick);assert(fb!=date_frame && cal.TakePageChange());
        const int turned=cal.BrowseDate();assert(turned && turned!=20260311);
        clock_us+=19999999;assert(!cal.InteractionExpired());++clock_us;assert(cal.InteractionExpired());render();
        // Idle ends browsing and the cursor, and stays on the date turned to.
        assert(!cal.Interacting() && !cal.BrowsingDates() && cal.BrowseDate()==turned && !cal.TakePageChange());
        const auto settled=fb;
        last_toggle=0;press(K::kBootClick);assert(!last_toggle && cal.BrowseDate()==turned);
        // A voice result shown elsewhere goes back to the user's date, not today.
        cal.ShowResult(20260320,"已添加",false);assert(cal.BrowseDate()==20260320 && cal.TakePageChange());
        cal.ClearResult();render();assert(cal.BrowseDate()==turned && fb==settled);
        press(K::kUpLongPress);assert(fb!=settled && !cal.Interacting() && !cal.BrowseDate() && cal.TakePageChange());
        const auto today_frame=fb;
        cal.Init(400,300);render();assert(fb==today_frame); // Opening the planner starts at today.
        cal.ShowDate(turned);render();assert(fb==settled);  // A retained position redraws the same page.
        press(K::kUpLongPress);assert(fb==today_frame);
        press(K::kBootDoubleClick);press(K::kBootClick);
        assert(test_view==((int)v+1)%3 && cal.BrowsingDates() && cal.TakePageChange());
        press(K::kBootDoubleClick);assert(!cal.BrowsingDates());press(K::kUpLongPress);
    }
    fixture=scheduled; ++version;
    CalendarRenderer cal;test_view=0;cal.Init(400,300);cal.ShowResult(20260311,"",false);cal.Render(fb.data(),400,300);
    cal.HandleInput({K::kDownClick});cal.Render(fb.data(),400,300);
    const auto selected = PlannerPeriodTasks(PlannerView::Day,20260311,fixture).front()->id;
    std::erase_if(fixture,[&](const auto& t){ return t.id == selected; });++version;last_toggle=0;cal.HandleInput({K::kBootClick});assert(last_toggle==0);
    fixture.clear();++version;cal.Render(fb.data(),400,300);cal.HandleInput({K::kBootClick});assert(last_toggle==0);
    cal.HandleInput({K::kBootDoubleClick});assert(cal.BrowsingDates());cal.HandleInput({K::kUpLongPress});assert(!cal.BrowsingDates());
    // Matching projection IDs from different stores must toggle the correct record.
    fixture={{1,20260311,-1,"设备待办"}};
    calendar_fixture={{1,20260311,90,"只读会议",false,0,20260311,120,false,planner::ItemKind::Calendar}};
    calendar_fixture.front().event_key="other-store-1";
    ++version; test_view=0; last_toggle=0;
    CalendarRenderer mixed; mixed.Init(400,300); mixed.ShowResult(20260311,"",false);
    mixed.HandleInput({K::kDownClick}); mixed.Render(fb.data(),400,300); mixed.HandleInput({K::kDownClick}); mixed.Render(fb.data(),400,300);
    mixed.HandleInput({K::kBootClick}); assert(!last_toggle && !fixture.front().done && planner::last_event=="other-store-1");
    // A sync materializes the selected event locally and reuses its old cache ID.
    auto linked = calendar_fixture.front();
    linked.id = 72;
    linked.calendar = planner::CalendarLink::Linked;
    linked.done = true;
    linked.completed_date = planner::Today();
    fixture.push_back(linked);
    calendar_fixture.front().event_key = "another-event";
    ++version;
    mixed.Render(fb.data(),400,300);
    mixed.HandleInput({K::kBootClick}); assert(last_toggle==72 && !fixture.back().done);
    mixed.HandleInput({K::kUpClick}); mixed.HandleInput({K::kBootClick}); assert(last_toggle==1);
    fixture.clear();
    calendar_fixture={{1,20260311,-1,"纪念日",false,0,20260312,0,false,planner::ItemKind::Holiday},
                      {2,20260311,-1,"提交表单",false,0,20260312,0,false,planner::ItemKind::Checklist}};
    ++version;last_toggle=0;
    CalendarRenderer cloud;cloud.Init(400,300);cloud.ShowResult(20260311,"",false);
    cloud.Render(fb.data(),400,300);cloud.HandleInput({K::kDownClick});cloud.HandleInput({K::kBootClick});
    assert(outlook::last_check==2 && !last_toggle);
    cloud.HandleInput({K::kDownClick});cloud.Render(fb.data(),400,300);
    outlook::last_check=0;cloud.HandleInput({K::kBootClick});assert(!outlook::last_check && !last_toggle);
    fixture={{27,planner::Today(),-1,"静置测试"}};
    fixture.front().undated=true;calendar_fixture.clear();++version;
    CalendarRenderer standby;standby.Init(400,300);
    auto draw=[&]{standby.Render(fb.data(),400,300);};
    draw();const auto desktop=fb;
    standby.HandleInput({K::kDownClick});draw();assert(fb!=desktop);
    clock_us+=19000000;standby.HandleInput({K::kDownClick});draw();
    clock_us+=19999999;assert(!standby.InteractionExpired());++clock_us;
    last_toggle=0;standby.HandleInput({K::kBootClick});draw();
    assert(!last_toggle && fb!=desktop);
    standby.HandleInput({K::kUpLongPress});draw();assert(fb==desktop && !standby.Interacting());
    standby.HandleInput({K::kDownClick});draw();clock_us+=20000001;draw();assert(fb==desktop);
    standby.HandleInput({K::kUpClick});draw();standby.Init(400,300);draw();assert(fb==desktop);

    reminder::Notice point{"寄出样品", false, 20261201, 540, 0, -1};
    DrawDueReminder(fb.data(),400,300,point,0,1);
    assert(std::any_of(fb.begin()+150*100,fb.begin()+156*100,[](uint8_t v){return v!=0x55;}));
    assert(get_pixel(fb.data(),400,160,84)==RED && get_pixel(fb.data(),400,79,84)==WHITE);
    assert(ssd2683_fast_bw::SemanticIsFastBlack(RED) && !ssd2683_fast_bw::SemanticIsFastBlack(WHITE));
    const auto single=fb;
    reminder::Notice span{std::string(120,'W'),true,20261231,1410,20270101,15};
    DrawDueReminder(fb.data(),400,300,span,1,2);
    assert(get_pixel(fb.data(),400,160,84)==YELLOW && get_pixel(fb.data(),400,79,84)==BLACK);
    expect_line(16,132,std::string(46,'W').c_str(),BLACK);
    expect_line(16,170,std::string(28,'W').c_str(),BLACK);
    expect_line(16,212,"结束  2027.01.01 00:15",RED);
    expect_line(16,248,"稍后自动收起，完成后可在清单勾选",BLACK);
    assert(!std::equal(single.begin()+kFooterTop*100,single.end(),fb.begin()+kFooterTop*100));
    TestCheckedRows();
    TestNextDay();
    puts("Planner idle and focus, next day, completion order, navigation, help, reminders, settings and fonts passed");
}
