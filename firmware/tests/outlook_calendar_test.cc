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
            assert(url.find("2026-11-22T00:00:00Z") != url.npos);
            assert(url.find("2027-01-01T00:00:00Z") != url.npos);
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
    assert(PrepareMutation(command(all), cached, 480, edit, error));
    assert(edit.payload.find("2026-12-01T00:00:00") != std::string::npos &&
           edit.payload.find("2026-12-04T00:00:00") != std::string::npos);
    Subscriptions prefs;
    assert(Fetch(get, 20261130, events, error, &prefs) && prefs.sources.size() == 2);
    const auto original = prefs;
    const std::string roles = R"({"months":3,"sources":[{"id":"work/1","role":2},{"id":"h","role":0}]})";
    assert(SelectSubscriptions(roles, prefs) && prefs.chosen && prefs.months == 3);
    assert(!SelectSubscriptions(R"({"months":3,"sources":[{"id":"work/1","role":1},{"id":"h","role":2}]})",
                                prefs));
    auto checklist = [&](const std::string& url, const std::string& zone) {
        if (url.starts_with(graph + "me/calendars/work%2F1/calendarView")) {
            assert(url.find("2026-10-29T00:00:00Z") != url.npos);
            assert(url.find("2027-03-02T00:00:00Z") != url.npos);
            return std::string{
                R"({"value":[{"id":"fixture","subject":"清单","lastModifiedDateTime":"2026-11-26T23:10:00Z","isOrganizer":true,"categories":["Blue","NOTE4C Done"],"changeKey":"v1","isAllDay":true,"start":{"dateTime":"2026-11-30T00:00:00"},"end":{"dateTime":"2026-12-01T00:00:00"}}]})"};
        }
        assert(url.find("/h/calendarView") == url.npos);
        return get(url, zone);
    };
    Events checks;
    assert(Fetch(checklist, 20261130, checks, error, &prefs, 480) && checks.size() == 1 && checks[0].done);
    assert(checks[0].completed_date == 20261127);
    Events known = checks;
    known[0].completed_date = 20261120;
    assert(Fetch(checklist, 20261130, checks, error, &prefs, 480, known));
    assert(checks == known);
    Events reopened;
    assert(Decode(Encode(checks), reopened) && reopened == checks);
    assert(!CompletedExpired(checks[0], 20261130, 480));
    assert(CompletedExpired(checks[0], 20261201, 480));
    assert(PrepareMutation(command(R"("op":"check","id":"fixture","etag":"W/\"v1\"","done":false)"), checks,
                           480, edit, error));
    assert(edit.payload == R"({"categories":["Blue"]})");
    assert(PrepareMutation(command(R"("op":"check","id":"fixture","etag":"W/\"v1\"","done":true)"), checks,
                           480, edit, error));
    assert(edit.payload == R"({"categories":["Blue","NOTE4C Done"]})");
    items.clear();
    AppendToPlanner(checks, 480, items);
    assert(items.front().kind == planner::ItemKind::Checklist && items.front().done);
    // The calendar window follows scheduled dates. Keep checking an overdue
    // item until its completion also expires, while honoring a cloud deletion.
    Events overdue = known;
    overdue[0].start = 20261001;
    overdue[0].end = 20261002;
    bool deleted = false;
    auto reconcile = [&](const std::string& url, const std::string& zone) {
        if (!url.starts_with(graph + "me/calendars/work%2F1/calendarView")) return get(url, zone);
        assert(url.find("2026-09-30T00:00:00Z") != url.npos);
        if (deleted) return std::string{R"({"value":[]})"};
        return std::string{R"({"value":[{"id":"fixture","isAllDay":true,"isOrganizer":true,"changeKey":"v2","categories":["NOTE4C Done"],"start":{"dateTime":"2026-10-01T00:00:00"},"end":{"dateTime":"2026-10-02T00:00:00"}}]})"};
    };
    Events reconciled;
    assert(Fetch(reconcile, 20261130, reconciled, error, &prefs, 480, overdue));
    assert(reconciled.size() == 1 && reconciled.front().completed_date == 20261120);
    deleted = true;
    assert(Fetch(reconcile, 20261130, reconciled, error, &prefs, 480, overdue) && reconciled.empty());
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
