#include "common/outlook_calendar.h"
#include <cassert>
#include <cstdio>
using namespace outlook;

int main() {
    const std::string graph = "https://graph.microsoft.com/v1.0/";
    const std::string calendars =
        R"({"value":[{"id":"work/1","name":"Work","canEdit":true}],"@odata.nextLink":")" + graph + "cal2\"}";
    auto get = [&](const std::string& url, const std::string& zone) -> std::string {
        if (url.starts_with(graph + "me/calendars?")) return calendars;
        if (url == graph + "cal2") return R"({"value":[{"id":"h","name":"Malaysia Holidays"}]})";
        if (url.starts_with(graph + "me/calendars/work%2F1/calendarView")) {
            assert(url.find("2026-11-29T00:00:00Z") != url.npos);
            assert(url.find("2026-12-31T00:00:00Z") != url.npos);
            return R"({"value":[{"id":"repeat1","subject":"定期会议","isOrganizer":true,"changeKey":"v1","isAllDay":false,"start":{"dateTime":"2026-11-30T15:00:00.0000000"},"end":{"dateTime":"2026-11-30T16:00:00.0000000"}}],"@odata.nextLink":")" +
                   graph + "work2\"}";
        }
        if (url == graph + "work2")
            return R"({"value":[{"id":"cancelled","isCancelled":true},{"id":"repeat2","subject":"改期会议","isAllDay":false,"start":{"dateTime":"2026-12-07T16:00:00.0000000"},"end":{"dateTime":"2026-12-07T16:59:00.1000000"}}]})";
        if (url.starts_with(graph + "me/calendars/h/calendarView"))
            return R"({"value":[{"id":"h1","subject":"假日","isAllDay":true,"originalStartTimeZone":"Singapore Standard Time","start":{"dateTime":"2026-11-29T16:00:00.0000000"},"end":{"dateTime":"2026-12-01T16:00:00.0000000"}}]})";
        assert(url.starts_with(graph + "me/calendars/h/events/h1?") && zone == "Singapore Standard Time");
        return R"({"start":{"dateTime":"2026-11-30T00:00:00.0000000"},"end":{"dateTime":"2026-12-02T00:00:00.0000000"}})";
    };
    Events events;
    std::string error;
    assert(Fetch(get, 20261130, events, error) && events.size() == 3);
    Events classified;
    auto classified_get = [&](const std::string& url,const std::string& zone) {
        auto json = get(url,zone);
        const auto subject = json.find("\"subject\":\"定期会议\"");
        if (subject != json.npos) json.insert(subject,"\"categories\":[\"NOTE4C Reference\"],");
        return json;
    };
    assert(Fetch(classified_get,20261130,classified,error));
    for (const auto& e : classified) assert(e.reference == (e.key == "repeat1" || e.key == "h1"));
    Events cached;
    assert(Decode(Encode(events), cached) && cached == events);
    assert(!Decode("[{}", cached) && cached == events);
    std::vector<planner::Task> items;
    AppendToPlanner(events, 480, items);
    const auto day = planner::TasksOnDate(items, 20261130);
    assert(day.size() == 2 && day[0]->kind == planner::ItemKind::Holiday && day[0]->minutes == -1);
    assert(day[1]->minutes == 23 * 60 && day[1]->end_date == 20261201 && day[1]->end_minutes == 0);
    assert(day[1]->event_version == "W/\"v1\"");
    assert(planner::TasksOnDate(items, 20261201).size() == 1 &&
           planner::TasksOnDate(items, 20261202).empty());
    assert(planner::TasksOnDate(items, 20261208).front()->end_minutes == 60);
    items.clear();
    AppendToPlanner(events, -480, items);
    const auto west = planner::TasksOnDate(items, 20261130);
    assert(west.size() == 2 && west[0]->date == 20261130 && west[1]->minutes == 7 * 60);
    for (auto failure :
         {std::string{}, std::string{R"({"value":[],"@odata.nextLink":"https://other.invalid/"})"},
          std::string{R"({"value":[{"id":"broken","isAllDay":false}]})"}}) {
        auto fail = [&](const std::string& url, const std::string& zone) {
            assert(url.starts_with(graph));
            return url == graph + "work2" ? failure : get(url, zone);
        };
        error.clear();
        assert(!Fetch(fail, 20261130, events, error) && events == cached && !error.empty());
    }
    Mutation edit;
    const std::string job = R"("job":"0123456789abcdef0123456789abcdef")";
    auto command = [&](const std::string& fields) { return "{" + job + "," + fields + "}"; };
    const std::string timed =
        R"("offset":480,"type":0,"start":20261201,"m":30,"end":20261201,"n":60,"title":"跨午夜")";
    assert(PrepareMutation(command(R"("op":"create",)" + timed), cached, 480, edit, error));
    assert(edit.payload.find("2026-11-30T16:30:00") != std::string::npos &&
           edit.payload.find("transactionId") != std::string::npos);
    const std::string existing = R"("op":"update","id":"repeat1","etag":"W/\"v1\"",)";
    assert(PrepareMutation(command(existing + timed), cached, 480, edit, error));
    assert(edit.payload.find("transactionId") == std::string::npos);
    assert(!PrepareMutation(command(existing + timed), cached, 60, edit, error));
    assert(!PrepareMutation(command(R"("op":"delete","id":"repeat1","etag":"stale")"), cached, 480, edit,
                            error));
    assert(!PrepareMutation(command(R"("op":"delete","id":"h1","etag":"")"), cached, 480, edit, error));
    const std::string all =
        R"("op":"create","offset":480,"type":1,"start":20261201,"m":0,"end":20261204,"n":0,"title":"全天")";
    // The device can reboot with an unsent create and a conditional edit.
    QueuedEdit create, modify;
    create.request = command(all);
    modify.request = command(existing + timed);
    assert(PrepareMutation(create.request, cached, 480, create.change, error, &create.preview));
    const auto old = std::find_if(cached.begin(),cached.end(),[](const auto& e){return e.key=="repeat1";});
    assert(old!=cached.end()); modify.original=*old;
    assert(PrepareMutation(modify.request,cached,480,modify.change,error,&modify.preview));
    modify.attempted=true;modify.issue="云端版本有变化";
    create.preview.done=true; create.preview.completed_date=20261202;
    Outbox pending;
    assert(DecodeOutbox(EncodeOutbox({create,modify}),pending) && pending.size()==2);
    assert(pending[1].attempted && !pending[1].issue.empty() && pending[1].change.etag==modify.change.etag);
    assert(pending[0].change.payload==create.change.payload && pending[1].change.payload==modify.change.payload);
    auto local=WithLocalChanges(cached,pending);
    assert(local.size()==cached.size()+1 && local.back().all_day && local.back().title==create.preview.title);
    assert(pending[0].preview.done && pending[0].preview.completed_date==20261202);
    assert(std::find_if(local.begin(),local.end(),[](const auto& e){return e.key=="repeat1";})->start==old->start);
    pending[1].issue.clear();local=WithLocalChanges(cached,pending);
    assert(std::find_if(local.begin(),local.end(),[](const auto& e){return e.key=="repeat1";})->start==modify.preview.start);
    auto published = create.preview;published.key="remote-created";local=cached;local.push_back(published);
    assert(WithLocalChanges(local,pending).size()==local.size());
    assert(!DecodeOutbox("[{}]",pending) && pending.size()==2);
    assert(PrepareMutation(command(all), cached, 480, edit, error));
    assert(edit.payload.find("2026-12-01T00:00:00") != std::string::npos &&
           edit.payload.find("2026-12-04T00:00:00") != std::string::npos);
    // A known evening event stays actionable at its exclusive end and after the rolling
    // calendarView has advanced. Unrelated historical appointments stay out of the cache.
    const std::string evening = R"({"id":"evening","subject":"场地预约","isAllDay":false,"isOrganizer":true,"changeKey":"v1","start":{"dateTime":"2026-12-01T12:00:00"},"end":{"dateTime":"2026-12-01T15:00:00"}})";
    bool outside=false, removed=false, fail_detail=false;
    int details=0;
    auto evening_api=[&](const std::string& u,const std::string&)->std::string{
        if(u.find("me/calendars?")!=u.npos)return R"({"value":[{"id":"office","name":"Work","canEdit":true}]})";
        if(u.find("calendarView?")!=u.npos)return outside?R"({"value":[]})":"{\"value\":["+evening+"]}";
        assert(u.find("/office/events/evening?")!=u.npos);++details;
        return fail_detail?"":removed?R"({"isCancelled":true})":evening;
    };
    Events known,late,untracked;
    assert(Fetch(evening_api,20261201,known,error,nullptr,480,1379) && known.size()==1 && known[0].source=="office");
    assert(Fetch(evening_api,20261201,untracked,error,nullptr,480,1380) && untracked.empty());
    assert(Fetch(evening_api,20261201,late,error,nullptr,480,1380,nullptr,{},known) && late==known);
    std::vector<planner::Task> projected;AppendToPlanner(late,480,projected);
    assert(!planner::Overdue(projected.front(),20261201,1379) && planner::Overdue(projected.front(),20261201,1380));
    assert(planner::Overdue(projected.front(),20261202,0));
    auto checked=projected.front(); checked.done=true;assert(!planner::Overdue(checked,20261202,0));
    outside=true;
    assert(Fetch(evening_api,20261208,late,error,nullptr,480,0,nullptr,{},known) && late==known && details==1);
    fail_detail=true;
    assert(!Fetch(evening_api,20261208,late,error,nullptr,480,0,nullptr,{},known) && late==known);
    fail_detail=false;removed=true;
    assert(Fetch(evening_api,20261208,late,error,nullptr,480,0,nullptr,{},known) && late.empty());
    auto receipt=known;receipt.front().awaiting_readback=true;
    assert(!Fetch(evening_api,20261201,late,error,nullptr,480,1199,nullptr,{},receipt));
    removed=false;
    assert(Fetch(evening_api,20261201,late,error,nullptr,480,1199,nullptr,{},receipt) && late==known);
    Subscriptions prefs;
    assert(Fetch(get, 20261130, events, error, &prefs) && prefs.sources.size() == 2);
    const auto original = prefs;
    const std::string roles = R"({"months":3,"sources":[{"id":"work/1","role":2},{"id":"h","role":0}]})";
    assert(SelectSubscriptions(roles, prefs) && prefs.chosen && prefs.months == 3);
    assert(!SelectSubscriptions(R"({"months":3,"sources":[{"id":"work/1","role":1},{"id":"h","role":2}]})",
                                prefs));
    auto checklist = [&](const std::string& url, const std::string& zone) {
        if (url.starts_with(graph + "me/calendars/work%2F1/calendarView")) {
            assert(url.find("2026-11-29T00:00:00Z") != url.npos);
            assert(url.find("2027-03-01T00:00:00Z") != url.npos);
            return std::string{
                R"({"value":[{"id":"fixture","subject":"清单","lastModifiedDateTime":"2026-11-26T23:10:00Z","isOrganizer":true,"categories":["Blue","NOTE4C Done"],"changeKey":"v1","isAllDay":true,"start":{"dateTime":"2026-11-30T00:00:00"},"end":{"dateTime":"2026-12-01T00:00:00"}}]})"};
        }
        assert(url.find("/h/calendarView") == url.npos);
        return get(url, zone);
    };
    Events checks;
    assert(Fetch(checklist, 20261130, checks, error, &prefs, 480) && checks.empty());
    // The meeting ends at midnight in the device's zone. At UTC+0 it
    // disappears exactly at 16:00; the following day's all-day event remains.
    Events active;
    assert(Fetch(get, 20261130, active, error, nullptr, 0, 959) && active.size() == 3);
    assert(Fetch(get, 20261130, active, error, nullptr, 0, 960) && active.size() == 2);
    assert(Fetch(get, 20261130, active, error, nullptr, 480, 1439) && active.size() == 3);
    auto week = original;
    week.days = 7;
    week.chosen = true;
    for (auto& source : week.sources) source.role = source.id == "h" ? 1 : 3;
    auto weekly = [&](const std::string& url, const std::string& zone) {
        auto adjusted = url;
        const auto to = adjusted.find("2026-12-08T");
        if (to != adjusted.npos) adjusted.replace(to,10,"2026-12-31");
        return get(adjusted, zone);
    };
    FetchReport report;
    assert(Fetch(weekly, 20261130, active, error, &week, 480, 0, &report));
    assert(report.first==20261130 && report.until==20261207 && report.calendars==2 &&
           report.subscribed==2 && report.returned==4 && report.kept==2);
    for (auto& event : active) assert(event.reference == (event.key != "h1"));
    for (auto& source : week.sources) source.role = 0;
    assert(Fetch(weekly, 20261130, active, error, &week, 480, 0, &report));
    assert(!report.subscribed && !report.returned && active.empty());
    Subscriptions restored;
    assert(DecodeSubscriptions(EncodeSubscriptions(prefs), restored) && restored == prefs);
    assert(SelectSubscriptions(
               R"({"reset":true,"months":3,"sources":[{"id":"work/1","role":2},{"id":"h","role":0}]})",
               restored) &&
           restored == original);
    assert(EventUrl("", "work/1") == graph + "me/calendars/work%2F1/events");
    // Reject a partial import at capacity. A cancelled instance and a repeated ID
    // do not consume extra slots.
    std::string crowded = R"({"value":[)";
    for (size_t i = 0; i <= kMaxEvents; ++i) {
        if (i) crowded += ",";
        crowded +=
            R"({"id":")" + std::to_string(i) +
            R"(","subject":"全天","isAllDay":true,"start":{"dateTime":"2026-11-30T00:00:00"},"end":{"dateTime":"2026-12-01T00:00:00"}})";
    }
    crowded += "]}";
    auto overflow = [&](const std::string& url, const std::string&) {
        return url.starts_with(graph + "me/calendars?")
                   ? std::string{R"({"value":[{"id":"c","name":"New"}]})"}
                   : crowded;
    };
    error.clear();
    assert(!Fetch(overflow, 20261130, events, error) && events == cached && error == "超过256项");
    auto duplicate = [&](const std::string& url, const std::string& zone) {
        if (url != graph + "work2") return get(url, zone);
        return std::string{
            R"({"value":[{"id":"repeat1","subject":"时间有变","isAllDay":false,"start":{"dateTime":"2026-12-01T01:00:00"},"end":{"dateTime":"2026-12-01T02:00:00"}}]})"};
    };
    error.clear();
    assert(Fetch(duplicate, 20261130, events, error) && events.size() == 2);
    assert(events[1].key == "repeat1" && events[1].title == "时间有变" && events[1].start == 20261201);
    assert(Fetch([](const auto&, const auto&) { return R"({"value":[]})"; }, 20261130, events, error) &&
           events.empty());
    puts(
        "Calendar pagination, source zones, holidays, cancellations, exclusive ends, snapshot replacement "
        "and offline cache passed");
}
