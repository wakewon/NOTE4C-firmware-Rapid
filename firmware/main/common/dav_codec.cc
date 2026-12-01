#include "agenda_protocol.h"
#include <expat.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <memory>
#include <string_view>

namespace agenda {
namespace {
using S = std::string_view;

struct Xml {
    std::vector<std::string> path;
    std::vector<DavEntry> rows;
    DavEntry current, props;
    std::string value, status, response_status;
    bool bad = false, root = false;
    bool in(S parent) const { return path.size() >= 2 && path[path.size() - 2] == parent; }
};
void Start(void* p, const char* name, const char** attrs) {
    auto& x = *static_cast<Xml*>(p);
    x.path.emplace_back(name);
    x.value.clear();
    if (x.path.size() == 1) x.root = S(name) == "DAV:|multistatus";
    if (x.path.size() > 32) x.bad = true;
    if (S(name) == "DAV:|response") {
        x.current = {};
        x.response_status.clear();
    }
    if (S(name) == "DAV:|propstat") {
        x.props = {};
        x.status.clear();
    }
    if (S(name) == "DAV:|current-user-privilege-set") x.props.privileges = true;
    if (x.in("DAV:|privilege") && x.path.size() > 2 && x.path[x.path.size()-3] == "DAV:|current-user-privilege-set")
        x.props.bind |= S(name) == "DAV:|all" || S(name) == "DAV:|write" || S(name) == "DAV:|bind";
    if (S(name) == "urn:ietf:params:xml:ns:caldav|supported-calendar-component-set")
        x.props.components = true;
    if (S(name) == "urn:ietf:params:xml:ns:caldav|calendar" && x.in("DAV:|resourcetype"))
        x.props.calendar = true;
    if (S(name) == "urn:ietf:params:xml:ns:caldav|comp" &&
        x.in("urn:ietf:params:xml:ns:caldav|supported-calendar-component-set"))
        for (; *attrs; attrs += 2)
            if (S(attrs[0]) == "name") {
                x.props.event |= S(attrs[1]) == "VEVENT";
                x.props.todo |= S(attrs[1]) == "VTODO";
            }
}
void Data(void* p, const char* data, int n) {
    auto& x = *static_cast<Xml*>(p);
    if (x.value.size() + n > 131072) x.bad = true;
    if (!x.bad) x.value.append(data, n);
}
void End(void* p, const char* name) {
    auto& x = *static_cast<Xml*>(p);
    if (S(name) == "DAV:|href" && x.in("DAV:|response")) x.current.href = x.value;
    if (S(name) == "DAV:|status" && x.in("DAV:|propstat")) x.status = x.value;
    if (S(name) == "DAV:|status" && x.in("DAV:|response")) x.response_status = x.value;
    if (S(name) == "DAV:|href" && x.in("DAV:|current-user-principal")) x.props.principal = x.value;
    if (S(name) == "DAV:|href" && x.in("urn:ietf:params:xml:ns:caldav|calendar-home-set"))
        x.props.homes.push_back(x.value);
    if (S(name) == "DAV:|displayname") x.props.name = x.value;
    if (S(name) == "DAV:|getetag") x.props.version = x.value;
    if (S(name) == "urn:ietf:params:xml:ns:caldav|calendar-data") x.props.data = x.value;
    if (S(name) == "DAV:|propstat" && x.status.find(" 200") != std::string::npos) {
        if (!x.props.principal.empty()) x.current.principal = x.props.principal;
        if (!x.props.homes.empty()) x.current.homes = std::move(x.props.homes);
        x.current.privileges |= x.props.privileges;
        x.current.bind |= x.props.bind;
        if (!x.props.name.empty()) x.current.name = x.props.name;
        x.current.calendar |= x.props.calendar;
        x.current.components |= x.props.components;
        x.current.todo |= x.props.todo;
        x.current.event |= x.props.event;
        if (!x.props.version.empty()) x.current.version = std::move(x.props.version);
        if (!x.props.data.empty()) x.current.data = std::move(x.props.data);
    }
    if (S(name) == "DAV:|response") {
        if (x.current.href.empty() || x.rows.size() >= 512 ||
            (!x.response_status.empty() && x.response_status.find(" 200") == std::string::npos))
            x.bad = true;
        if (!x.bad) x.rows.push_back(std::move(x.current));
    }
    x.path.pop_back();
    x.value.clear();
}
std::vector<std::string> Lines(const std::string& doc) {
    std::vector<std::string> out;
    for (size_t i = 0; i < doc.size();) {
        auto e = doc.find('\n', i);
        auto line = doc.substr(i, e == doc.npos ? doc.size() - i : e - i);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!out.empty() && !line.empty() && (line[0] == ' ' || line[0] == '\t'))
            out.back() += line.substr(1);
        else if (!line.empty())
            out.push_back(std::move(line));
        if (e == doc.npos) break;
        i = e + 1;
    }
    return out;
}
std::string Unescape(S value) {
    std::string out;
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '\\' && i + 1 < value.size()) {
            ++i;
            out += value[i] == 'n' || value[i] == 'N' ? ' ' : value[i];
        } else
            out += value[i];
    }
    return out;
}
std::string Escape(S value) {
    std::string out;
    for (char c : value) {
        if (c == '\\' || c == ';' || c == ',') out += '\\';
        out += c;
    }
    return out;
}
std::string Name(S line) {
    std::string name(line.substr(0, line.find_first_of(";:")));
    for (char& c : name)
        c = std::toupper(static_cast<unsigned char>(c));
    return name;
}
bool Civil(S prop, const std::string& value, int offset, int& date, int& minute) {
    const bool day = value.size() == 8;
    if (day || prop.find("TZID=") == S::npos || value.ends_with('Z'))
        return Stamp(value, day, offset, date, minute);
    auto pos = prop.find("TZID=") + 5;
    auto id = prop.substr(pos, prop.find(';', pos) - pos);
    int zone;
    if (id == "Asia/Shanghai" || id == "Asia/Hong_Kong" || id == "Asia/Kuala_Lumpur" ||
        id == "Asia/Singapore" || id == "Asia/Taipei")
        zone = 480;
    else if (id == "UTC" || id == "Etc/UTC" || id == "GMT")
        zone = 0;
    else
        return false; // An unexpanded foreign time zone must not become a false local alarm.
    return Stamp(value + "Z", false, offset - zone, date, minute);
}
std::string Fold(const std::string& line) {
    std::string out;
    size_t start = 0;
    while (line.size() - start > 75) {
        size_t n = start + (start ? 74 : 75);
        while (n > start && (static_cast<unsigned char>(line[n]) & 0xc0) == 0x80)
            --n;
        out += line.substr(start, n - start) + "\r\n ";
        start = n;
    }
    return out + line.substr(start) + "\r\n";
}
} // namespace
bool DavResponse(const std::string& xml, std::vector<DavEntry>& entries) {
    if (xml.size() > 256 * 1024 || xml.find("<!DOCTYPE") != xml.npos) return false;
    auto parser = XML_ParserCreateNS(nullptr, '|');
    if (!parser) return false;
    std::unique_ptr<std::remove_pointer_t<XML_Parser>, decltype(&XML_ParserFree)> hold(parser,
                                                                                       XML_ParserFree);
    Xml state;
    XML_SetUserData(parser, &state);
    XML_SetElementHandler(parser, Start, End);
    XML_SetCharacterDataHandler(parser, Data);
    if (!XML_Parse(parser, xml.data(), xml.size(), XML_TRUE) || state.bad || !state.root) return false;
    entries = std::move(state.rows);
    return true;
}
bool HttpsCollection(const std::string& url) {
    if (!url.starts_with("https://") || url.size() > 768 || url.find_first_of("@?#\\") != url.npos ||
        std::any_of(url.begin(), url.end(), [](unsigned char c) { return c <= 32 || c == 127; }))
        return false;
    const auto end = url.find('/', 8);
    return end != url.npos && end > 8 && url.ends_with('/') && url.find("/../") == url.npos;
}
std::string ChildUrl(const std::string& collection, const std::string& href) {
    if (!HttpsCollection(collection) || href.empty() || href.find_first_of("?#\\\r\n") != href.npos)
        return {};
    const auto origin = collection.substr(0, collection.find('/', 8));
    auto target = href.starts_with("/")          ? origin + href
                  : href.starts_with("https://") ? href
                                                 : collection + href;
    if (!target.starts_with(collection)) return {};
    auto child = target.substr(collection.size());
    if (child.empty() || child == "." || child == ".." || child.find('/') != child.npos) return {};
    std::string lo = child;
    for (char& c : lo)
        c = std::tolower(static_cast<unsigned char>(c));
    if (lo.find("%2f") != lo.npos || lo.find("%2e") != lo.npos || lo.find("%5c") != lo.npos) return {};
    return target;
}
uint32_t KeyNumber(const std::string& key) {
    uint32_t v = 2166136261u;
    for (unsigned char c : key)
        v = (v ^ c) * 16777619u;
    return v ? v : 1;
}
bool Stamp(const std::string& raw, bool day, int offset, int& date, int& minute) {
    size_t pos = 0;
    auto take = [&](int digits, int& number) {
        if (pos + digits > raw.size()) return false;
        auto first = raw.data() + pos;
        auto end = first + digits;
        if (!std::all_of(first, end, [](unsigned char c) { return std::isdigit(c); })) return false;
        std::from_chars(first, end, number);
        pos += digits;
        return true;
    };
    auto eat = [&](char c) {
        if (pos < raw.size() && raw[pos] == c) {
            ++pos;
            return true;
        }
        return false;
    };
    int y, month, d;
    if (!take(4, y)) return false;
    bool dashed = eat('-');
    if (!take(2, month) || (dashed && !eat('-')) || !take(2, d)) return false;
    date = y * 10000 + month * 100 + d;
    minute = -1;
    if (!planner::ValidDate(date)) return false;
    if (pos == raw.size()) return day;
    int h, m, sec;
    if (!eat('T') || !take(2, h)) return false;
    bool colon = eat(':');
    if (!take(2, m) || (colon && !eat(':')) || !take(2, sec) || h > 23 || m > 59 || sec > 60) return false;
    if (eat('.')) {
        size_t old = pos;
        while (pos < raw.size() && std::isdigit(static_cast<unsigned char>(raw[pos])))
            ++pos;
        if (pos == old) return false;
    }
    int shift = 0;
    if (eat('Z'))
        shift = offset;
    else if (pos < raw.size()) {
        const int sign = raw[pos] == '-' ? -1 : 1;
        if (!eat('-') && !eat('+')) return false;
        int zh, zm;
        if (!take(2, zh)) return false;
        eat(':');
        if (!take(2, zm) || zh > 23 || zm > 59) return false;
        shift = offset - sign * (zh * 60 + zm);
    }
    if (pos != raw.size()) return false;
    if (day) return true;
    minute = h * 60 + m + shift;
    while (minute < 0) {
        date = planner::AddDays(date, -1);
        minute += 1440;
    }
    while (minute >= 1440) {
        date = planner::AddDays(date, 1);
        minute -= 1440;
    }
    return planner::ValidDate(date);
}
std::string Utc(int date, int minute, int offset, bool iso) {
    int m = minute - offset;
    while (m < 0) {
        date = planner::AddDays(date, -1);
        m += 1440;
    }
    while (m >= 1440) {
        date = planner::AddDays(date, 1);
        m -= 1440;
    }
    char b[48];
    if (iso)
        snprintf(b, sizeof(b), "%04d-%02d-%02dT%02d:%02d:00+0000", date / 10000, date / 100 % 100, date % 100,
                 m / 60, m % 60);
    else
        snprintf(b, sizeof(b), "%08dT%02d%02d00Z", date, m / 60, m % 60);
    return b;
}
bool CalendarResource(const DavEntry& entry, bool event, int today, int offset, std::vector<Resource>& out,
                      int& skipped) {
    const std::string component = event ? "VEVENT" : "VTODO";
    bool open = false, supported = true, guard = false, ref = false;
    int nest = 0;
    std::string uid, instance, title;
    int start = 0, sm = -1, end = 0, em = -1, completed = 0;
    bool done = false;
    auto lines = Lines(entry.data);
    if (lines.empty() || lines.front() != "BEGIN:VCALENDAR" || lines.back() != "END:VCALENDAR") return false;
    const bool recurring = std::any_of(
        lines.begin(), lines.end(), [](auto& l) { return Name(l) == "RRULE" || Name(l) == "RECURRENCE-ID"; });
    for (const auto& l : lines) {
        auto sep = l.find(':');
        if (sep == l.npos) return false;
        auto n = Name(l), v = l.substr(sep + 1);
        if (!open) {
            if (n == "BEGIN" && v == component) {
                open = true;
                supported = true;
                guard = ref = done = false;
                nest = 0;
                uid.clear();
                instance.clear();
                title.clear();
                start = end = completed = 0;
                sm = em = -1;
            }
            continue;
        }
        if (n == "BEGIN") {
            ++nest;
            continue;
        }
        if (n == "END" && nest) {
            --nest;
            continue;
        }
        if (nest) continue;
        if (n == "UID") uid = v;
        if (n == "RECURRENCE-ID") instance = v;
        if (n == "RRULE" || n == "DURATION" || v == "CANCELLED") supported = false;
        if (n == "ATTENDEE" || n == "ORGANIZER") guard = true;
        if (n == "SUMMARY") title = planner::DisplayTitle(Unescape(v));
        if (n == "CATEGORIES" && (v == "NOTE4C Reference" || v == "BIRTHDAY" || v == "HOLIDAY")) ref = true;
        if (n == "DTSTART") supported &= Civil(l.substr(0, sep), v, offset, start, sm);
        if (n == (event ? "DTEND" : "DUE")) supported &= Civil(l.substr(0, sep), v, offset, end, em);
        if (n == "STATUS") done = v == "COMPLETED";
        if (n == "COMPLETED") {
            int m;
            if (!Civil(l.substr(0, sep), v, offset, completed, m)) completed = 0;
        }
        if (n != "END" || v != component) continue;
        open = false;
        if (!supported || uid.empty() || title.empty() || (event && !start)) {
            ++skipped;
            continue;
        }
        Resource r;
        r.uid = uid;
        r.key = entry.href + (instance.empty() ? "" : "#" + instance);
        r.version = entry.version;
        r.document = entry.data;
        r.safe_to_edit = !recurring && !guard;
        auto& t = r.task;
        t.title = title;
        t.undated = !start && !end;
        t.date = start ? start : end ? end : today;
        t.minutes = start ? sm : em;
        if (!event && start && end && sm < 0 && em < 0) end = planner::AddDays(end, 1);
        if (start && end && (start != end || sm != em)) {
            t.end_date = end;
            t.end_minutes = em < 0 ? 0 : em;
        }
        t.done = done;
        t.completed_date = done ? (completed ? completed : today) : 0;
        t.kind = event ? (ref ? planner::ItemKind::Holiday : planner::ItemKind::Calendar)
                       : planner::ItemKind::Todo;
        if (!planner::ValidTask(t)) {
            ++skipped;
            continue;
        }
        out.push_back(std::move(r));
    }
    return !open;
}
std::string CalendarCompletion(const std::string& original, bool done, int completed, int offset) {
    std::string result;
    bool todo = false;
    int depth = 0;
    for (const auto& line : Lines(original)) {
        if (line == "BEGIN:VTODO") {
            todo = true;
            result += Fold(line) + Fold(done ? "STATUS:COMPLETED" : "STATUS:NEEDS-ACTION");
            if (done) result += Fold("COMPLETED:" + Utc(completed, 0, offset));
            continue;
        }
        if (line == "END:VTODO") todo = false;
        const auto key = Name(line);
        if (todo && key == "BEGIN") ++depth;
        if (todo && !depth && (key == "STATUS" || key == "COMPLETED" || key == "PERCENT-COMPLETE")) continue;
        result += Fold(line);
        if (todo && depth && key == "END") --depth;
    }
    return result;
}
std::string CalendarDocument(const planner::Task& t, bool event, const std::string& uid, int offset,
                             const std::string& original) {
    std::string fields = Fold("SUMMARY:" + Escape(t.title));
    auto prop = [&](const char* key, int day, int minute) {
        fields += Fold(std::string(key) +
                       (minute < 0 ? ";VALUE=DATE:" + std::to_string(day) : ":" + Utc(day, minute, offset)));
    };
    if (!t.undated) {
        prop(event || t.end_date ? "DTSTART" : "DUE", t.date, t.minutes);
        if (t.end_date)
            prop(event ? "DTEND" : "DUE",
                 !event && t.minutes < 0 ? planner::AddDays(t.end_date, -1) : t.end_date,
                 t.minutes < 0 ? -1 : t.end_minutes);
        else if (event && t.minutes < 0)
            prop("DTEND", planner::AddDays(t.date, 1), -1);
    }
    if (!event) {
        fields += Fold(std::string("STATUS:") + (t.done ? "COMPLETED" : "NEEDS-ACTION"));
        if (t.done)
            fields += Fold("COMPLETED:" + Utc(t.completed_date ? t.completed_date : t.date, 0, offset));
    }
    const std::string c = event ? "VEVENT" : "VTODO";
    if (original.empty()) {
        time_t now = time(nullptr);
        struct tm utc{};
        gmtime_r(&now, &utc);
        char stamp[32];
        strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%SZ", &utc);
        return "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//NOTE4C//Agenda//EN\r\nBEGIN:" + c +
               "\r\nUID:" + uid + "\r\nDTSTAMP:" + stamp + "\r\n" + fields + "END:" + c +
               "\r\nEND:VCALENDAR\r\n";
    }
    std::string doc;
    bool in = false;
    int depth = 0;
    for (const auto& l : Lines(original)) {
        if (l == "BEGIN:" + c) {
            in = true;
            doc += Fold(l) + fields;
            continue;
        }
        if (l == "END:" + c) in = false;
        auto n = Name(l);
        if (in && n == "BEGIN") ++depth;
        if (in && !depth &&
            (n == "SUMMARY" || n == "DTSTART" || n == "DUE" || n == "DTEND" ||
             (!event && (n == "STATUS" || n == "COMPLETED" || n == "PERCENT-COMPLETE"))))
            continue;
        doc += Fold(l);
        if (in && depth && n == "END") --depth;
    }
    return doc;
}
} // namespace agenda
