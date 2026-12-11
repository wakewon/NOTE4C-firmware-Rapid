#include "http_budget.h"
#include "agenda_settings.h"
#include "sync_policy.h"
#include "official_todos.h"
#include "outlook_sync.h"
#include "time_zone.h"
#include <cJSON.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>
#include <mbedtls/base64.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>

namespace agenda {
namespace {
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
struct Settings {
    std::string reminder = "official", calendar = "outlook", project, token;
    Credentials events, todos;
    std::vector<DavCalendar> calendars;
    bool include_completed = false, include_ended = false;
    bool mirror = true, remove_tasks = false, remove_events = false, dida_ranges = false;
    int reminder_interval = 30, calendar_interval = 1440;
    int tasks_days = -1, events_days = -1, version = 0;
    uint8_t reset = 0, copy = 0; // One interrupted settings change, never a history of providers.
};
Settings current;
std::atomic<bool> pending{false};
std::vector<std::string> discovered_events, discovered_todos;
uint32_t official_scope = 0;
std::mutex config_mutex;
std::shared_mutex service_mutex;
auto text(const cJSON* obj, const char* k) {
    auto v = cJSON_GetObjectItemCaseSensitive(obj, k);
    return std::string(cJSON_IsString(v) ? v->valuestring : "");
}
uint32_t Scope(const Credentials& c) {
    return (KeyNumber(c.collection + "\n" + c.username) & 0x3fffffff) | 0x40000000;
}
uint32_t ReminderScope(const Settings& s) {
    return s.reminder == "none" ? kNoService : s.reminder == "official" ? official_scope
                     : s.reminder == "caldav" ? Scope(s.todos)
                                              : (KeyNumber(s.project) & 0x3fffffff) | 0x80000000;
}
uint32_t CalendarScope(const Settings& s) {
    return s.calendar == "none" ? kNoService : s.calendar == "outlook" ? 0 : Scope(s.events);
}
void Publish(const Settings& s) {
    reminder_scope = (s.reset & planner::CopyReminders) ? kNoService : ReminderScope(s);
    calendar_scope = (s.reset & planner::CopyCalendar) ? kNoService : CalendarScope(s);
    reminder_interval = s.reminder_interval;
    calendar_interval = s.calendar_interval;
    push_completed = s.include_completed;
    push_ended = s.include_ended;
    mirror_intervals = s.mirror;
    delete_reminders = s.remove_tasks;
    delete_events = s.remove_events;
    dida_ranges = s.dida_ranges;
    reminder_days = s.tasks_days;
    event_days = s.events_days;
    ++settings_revision;
}
std::string Encode(const Settings& s, bool priv) {
    Json j(cJSON_CreateObject(), cJSON_Delete);
    if (!j) return {};
    for (auto [key, val] : {std::pair{"reminder", s.reminder},
                            {"calendar", s.calendar},
                            {"project", s.project},
                            {"calendar_url", s.events.collection},
                            {"calendar_user", s.events.username},
                            {"todo_url", s.todos.collection},
                            {"todo_user", s.todos.username}})
        if (!cJSON_AddStringToObject(j.get(), key, val.c_str())) return {};
    for (auto [key, val] : {std::pair{"calendar_password", s.events.password},
                            {"todo_password", s.todos.password},
                            {"token", s.token}}) {
        if (priv) {
            if (!cJSON_AddStringToObject(j.get(), key, val.c_str())) return {};
        } else if (!cJSON_AddBoolToObject(j.get(), (std::string(key) + "_set").c_str(), !val.empty()))
            return {};
    }
    auto calendars = cJSON_AddArrayToObject(j.get(), "caldav_calendars");
    if (!calendars) return {};
    for (const auto& c : s.calendars) {
        auto row = cJSON_CreateObject();
        if (!row || !cJSON_AddItemToArray(calendars, row) || !cJSON_AddStringToObject(row,"url",c.url.c_str()) ||
            !cJSON_AddStringToObject(row,"name",c.name.c_str()) || !cJSON_AddNumberToObject(row,"role",c.role) ||
            !cJSON_AddBoolToObject(row,"can_create",c.can_create) || !cJSON_AddBoolToObject(row,"destination",c.destination)) return {};
    }
    if (priv) {
        if (!cJSON_AddNumberToObject(j.get(), "reset", s.reset) ||
            !cJSON_AddNumberToObject(j.get(), "copy", s.copy)) return {};
    }
    cJSON_AddBoolToObject(j.get(), "push_completed", s.include_completed);
    cJSON_AddBoolToObject(j.get(), "push_ended", s.include_ended);
    cJSON_AddNumberToObject(j.get(), "reminder_interval", s.reminder_interval);
    cJSON_AddNumberToObject(j.get(), "calendar_interval", s.calendar_interval);
    cJSON_AddNumberToObject(j.get(), "version", s.version);
    cJSON_AddNumberToObject(j.get(), "reminder_days", s.tasks_days);
    cJSON_AddNumberToObject(j.get(), "calendar_days", s.events_days);
    cJSON_AddBoolToObject(j.get(), "mirror", s.mirror);
    cJSON_AddBoolToObject(j.get(), "delete_tasks", s.remove_tasks);
    cJSON_AddBoolToObject(j.get(), "delete_events", s.remove_events);
    cJSON_AddBoolToObject(j.get(), "dida_ranges", s.dida_ranges);
    std::unique_ptr<char, decltype(&cJSON_free)> raw(cJSON_PrintUnformatted(j.get()), cJSON_free);
    return raw ? raw.get() : "";
}
std::string DavLink(const std::string& base, const std::string& href);
bool Decode(const cJSON* j, Settings& s) {
    const auto previous = s.events;
    auto flag = [&](const char* key, bool& b) {
        auto v = cJSON_GetObjectItemCaseSensitive(j, key);
        if (!cJSON_IsBool(v)) return false;
        b = cJSON_IsTrue(v);
        return true;
    };
    if ((cJSON_HasObjectItem(j, "push_completed") && !flag("push_completed", s.include_completed)) ||
        (cJSON_HasObjectItem(j, "push_ended") && !flag("push_ended", s.include_ended)) ||
        (cJSON_HasObjectItem(j, "dida_ranges") && !flag("dida_ranges", s.dida_ranges))) return false;
    auto interval = [&](const char* key, int& minutes) {
        auto v = cJSON_GetObjectItemCaseSensitive(j, key);
        if (!v) return true;
        if (!cJSON_IsNumber(v) || v->valuedouble != v->valueint) return false;
        for (int allowed : {10, 30, 60, 360, 720, 1440, 2880, 10080})
            if (v->valueint == allowed) { minutes = allowed; return true; }
        return false;
    };
    if (!interval("reminder_interval", s.reminder_interval) || !interval("calendar_interval", s.calendar_interval))
        return false;
    auto days = [&](const char* key, int& n) {
        auto v = cJSON_GetObjectItemCaseSensitive(j, key);
        if (!cJSON_IsNumber(v) || v->valuedouble != v->valueint || v->valueint < -1 || v->valueint > 3650)
            return false;
        n = v->valueint;
        return true;
    };
    auto safe = [](const std::string& v, size_t n) {
        return v.size() <= n &&
               std::all_of(v.begin(), v.end(), [](unsigned char c) { return c >= 32 && c != 127; });
    };
    auto creds = [&](const char* type, Credentials& c) {
        auto prefix = std::string(type);
        auto get = [&](const char* suffix) { return text(j, (prefix + suffix).c_str()); };
        auto url = get("_url"), user = get("_user"), pw = get("_password");
        if (!url.empty() && !url.ends_with('/')) url += '/';
        if ((!url.empty() && !HttpsCollection(url)) || !safe(user, 256) || user.find(':') != user.npos ||
            !safe(pw, 512))
            return false;
        bool changed = url != c.collection || user != c.username;
        const auto& known = prefix == "calendar" ? discovered_events : discovered_todos;
        bool discovered = user == c.username && std::find(known.begin(), known.end(), url) != known.end();
        if (changed && !discovered) c.password.clear();
        c.collection = url;
        c.username = user;
        if (!pw.empty()) c.password = pw;
        return true;
    };
    s.calendar = text(j, "calendar");
    s.reminder = text(j, "reminder");
    if ((s.calendar != "outlook" && s.calendar != "caldav" && s.calendar != "none") ||
        (s.reminder != "official" && s.reminder != "dida" && s.reminder != "caldav" && s.reminder != "none") ||
        (s.calendar == "caldav" && !creds("calendar", s.events)) ||
        (s.reminder == "caldav" && !creds("todo", s.todos)) || !flag("mirror", s.mirror) ||
        !flag("delete_tasks", s.remove_tasks) || !flag("delete_events", s.remove_events) ||
        !days("reminder_days", s.tasks_days) || !days("calendar_days", s.events_days))
        return false;
    const auto* list = cJSON_GetObjectItemCaseSensitive(j, "caldav_calendars");
    if (s.calendar != "caldav") { s.events = {}; s.calendars.clear(); }
    else if (list) {
        if (!cJSON_IsArray(list) || cJSON_GetArraySize(list) > 12) return false;
        s.calendars.clear();
        bool primary = false;
        for (auto* row = list->child; row; row = row->next) {
            DavCalendar c{text(row,"url"), text(row,"name")};
            const auto* role = cJSON_GetObjectItemCaseSensitive(row,"role");
            const auto* dest = cJSON_GetObjectItemCaseSensitive(row,"destination");
            if (!cJSON_IsNumber(role) || role->valuedouble != role->valueint || !cJSON_IsBool(dest) ||
                !safe(c.name,120) || !HttpsCollection(c.url) || DavLink(s.events.collection,c.url) != c.url ||
                std::any_of(s.calendars.begin(),s.calendars.end(),[&](const auto& x){return x.url==c.url;})) return false;
            c.role = role->valueint;
            c.destination = cJSON_IsTrue(dest);
            c.can_create = !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(row,"can_create"));
            if (c.role != 0 && c.role != 1 && c.role != 3 && c.role != 4) return false;
            if (c.destination && (primary || !c.can_create || (c.role != 1 && c.role != 4))) return false;
            primary |= c.destination;
            s.calendars.push_back(std::move(c));
        }
    } else if (s.events.collection != previous.collection || s.events.username != previous.username) s.calendars.clear();
    if (s.reminder != "caldav") s.todos = {};
    auto project = s.reminder == "dida" ? text(j, "project") : "";
    auto token = s.reminder == "dida" ? text(j, "token") : "";
    if (s.reminder != "dida") s.token.clear();
    if (!safe(token, 1024) || project == "inbox" ||
        project.size() > 128 || !std::all_of(project.begin(), project.end(), [](unsigned char c) {
            return std::isalnum(c) || c == '-' || c == '_';
        }))
        return false;
    if (s.project != project) s.token.clear();
    s.project = project;
    if (!token.empty()) s.token = token;
    auto ready = [](const Credentials& c) {
        return !c.collection.empty() && !c.username.empty() && !c.password.empty();
    };
    return (s.calendar != "caldav" || ready(s.events)) && (s.reminder != "caldav" || ready(s.todos)) &&
           (s.reminder != "dida" || (!s.project.empty() && !s.token.empty()));
}
Reply Call(const std::string& auth, const std::string& method, const std::string& url,
           const std::string& body, const std::string& header, const std::string& value) {
    Reply reply;
    bounded_http::Budget budget(42000, 12000);
    esp_http_client_config_t cfg{};
    cfg.url = url.c_str();
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.disable_auto_redirect = true;
    cfg.timeout_ms = 12000;
    cfg.buffer_size_tx = 3072;
    cfg.user_data = &reply;
    cfg.event_handler = [](esp_http_client_event_t* e) {
        if (e->event_id == HTTP_EVENT_ON_HEADER && e->header_key && e->header_value &&
            !strcasecmp(e->header_key, "ETag"))
            static_cast<Reply*>(e->user_data)->etag = e->header_value;
        if (e->event_id == HTTP_EVENT_ON_HEADER && e->header_key && e->header_value &&
            !strcasecmp(e->header_key, "Location"))
            static_cast<Reply*>(e->user_data)->location = e->header_value;
        return ESP_OK;
    };
    cfg.method = method == "GET"        ? HTTP_METHOD_GET
                 : method == "POST"     ? HTTP_METHOD_POST
                 : method == "PUT"      ? HTTP_METHOD_PUT
                 : method == "PROPFIND" ? HTTP_METHOD_PROPFIND
                 : method == "REPORT"   ? HTTP_METHOD_REPORT
                                        : HTTP_METHOD_DELETE;
    auto c = esp_http_client_init(&cfg);
    if (!c) return {};
    std::unique_ptr<esp_http_client, decltype(&esp_http_client_cleanup)> hold(c, esp_http_client_cleanup);
    auto type = method == "REPORT" || method == "PROPFIND" ? "application/xml; charset=utf-8"
                : method == "PUT"                          ? "text/calendar; charset=utf-8"
                                                           : "application/json";
    if (esp_http_client_set_header(c, "Authorization", auth.c_str()) ||
        esp_http_client_set_header(c, "Content-Type", type) ||
        (!header.empty() && esp_http_client_set_header(c, header.c_str(), value.c_str())) ||
        !budget.Next(c) || esp_http_client_open(c, body.size()))
        return {};
    for (size_t i = 0; i < body.size();) {
        if (!budget.Next(c)) return {};
        int n = esp_http_client_write(c, body.data() + i, body.size() - i);
        if (n <= 0) return {};
        i += n;
    }
    if (!budget.Next(c)) return {};
    auto length = esp_http_client_fetch_headers(c);
    if (length > 256 * 1024 || length < 0) return {};
    reply.status = esp_http_client_get_status_code(c);
    char buf[1536];
    while (budget.Next(c)) {
        int n = esp_http_client_read(c, buf, sizeof(buf));
        if (n < 0 || reply.body.size() + n > 256 * 1024) return {};
        if (!n) return esp_http_client_is_complete_data_received(c) ? reply : Reply{};
        reply.body.append(buf, n);
    }
    return {};
}
std::string Origin(const std::string& url) { return url.substr(0, url.find('/', 8)); }
bool AppleDav(const std::string& origin) {
    if (origin == "https://caldav.icloud.com") return true;
    const std::string prefix = "https://p", suffix = "-caldav.icloud.com";
    if (!origin.starts_with(prefix) || !origin.ends_with(suffix) ||
        origin.size() <= prefix.size() + suffix.size())
        return false;
    const auto number = origin.substr(prefix.size(), origin.size() - prefix.size() - suffix.size());
    return number.size() <= 4 &&
           std::all_of(number.begin(), number.end(), [](unsigned char c) { return std::isdigit(c); });
}
std::string DavLink(const std::string& base, const std::string& href) {
    if (href.empty() || href.starts_with("//")) return {};
    auto url = href[0] == '/' ? Origin(base) + href : href.starts_with("https://") ? href : base + href;
    if (!url.ends_with('/')) url += '/';
    if (!HttpsCollection(url)) return {};
    return Origin(base) == Origin(url) || (AppleDav(Origin(base)) && AppleDav(Origin(url))) ? url : "";
}
Transport Bound(const Credentials& c, const std::string& token = {}, bool discovery = false, const std::vector<DavCalendar>& calendars = {}) {
    std::string auth;
    if (!token.empty())
        auth = "Bearer " + token;
    else {
        auto cred = c.username + ":" + c.password;
        std::string enc(4 * ((cred.size() + 2) / 3) + 1, '\0');
        size_t n = 0;
        if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(enc.data()), enc.size(), &n,
                                  reinterpret_cast<const unsigned char*>(cred.data()), cred.size()) == 0) {
            enc.resize(n);
            auth = "Basic " + enc;
        }
    }
    return [auth, collection = c.collection, discovery, calendars](const std::string& m, const std::string& url,
                                                        const std::string& b, const std::string& h,
                                                        const std::string& v) -> Reply {
        if (auth.empty() ||
            (!collection.empty() && url != collection && ChildUrl(collection, url) != url &&
             !(discovery && DavLink(collection, url) == url) &&
             std::none_of(calendars.begin(), calendars.end(), [&](const auto& c) {
                 return c.role && (c.url == url || ChildUrl(c.url, url) == url);
             })) ||
            (collection.empty() && !url.starts_with("https://api.dida365.com/open/v1/")))
            return {};
        return Call(auth, m, url, b, h, v);
    };
}
} // namespace
std::shared_mutex& ServiceLock() { return service_mutex; }
static uint32_t OfficialListScope(const std::string& id, const std::string& legacy) {
    return id.empty() || id == legacy ? 0 : std::max<uint32_t>(1, KeyNumber(id) & 0x3fffffffu);
}
void SelectOfficialList(const std::string& id, const std::string& legacy) {
    std::lock_guard lock(config_mutex);
    official_scope = OfficialListScope(id, legacy);
    if (current.reminder == "official" && !(current.reset & planner::CopyReminders)) reminder_scope = official_scope;
}
namespace {
bool Persist(const Settings& s) {
    auto blob = Encode(s, true);
    if (blob.size() + 1 > 8192) return false;
    nvs_handle_t h;
    if (blob.empty() || nvs_open("agenda_policy", NVS_READWRITE, &h) != ESP_OK) return false;
    const bool ok = !nvs_set_str(h, "config", blob.c_str()) && !nvs_commit(h);
    nvs_close(h);
    return ok;
}

// The selected settings and the two pending masks share one NVS key. On a reset,
// finish detaching before any worker can touch the new account. Each step is idempotent.
bool FinishChange(std::string& error, planner::MigrationCounts& queued) {
    if (current.reset) {
        if (!planner::ResetProviderBindings(current.reset)) return false;
        if (current.reset & planner::CopyReminders) {
            if (!official::ClearConnection()) return false;
            official_scope = 0;
            discovered_todos.clear();
        }
        if (current.reset & planner::CopyCalendar) {
            if (!outlook::ClearConnection()) return false;
            discovered_events.clear();
        }
        Settings clean = current;
        clean.reset = 0;
        if (!Persist(clean)) return false;
        current = std::move(clean);
        Publish(current);
    }
    if (current.copy) {
        if (!planner::Today()) return false;
        const auto copied = planner::CopyExisting(current.copy & planner::CopyReminders,
                                                  current.copy & planner::CopyCalendar, queued);
        if (copied != planner::Result::Saved) {
            error = copied == planner::Result::Full ? "设备清单已满，腾出空间后将自动继续合并" : "设备正在重试清单合并";
            return false;
        }
        Settings clean = current;
        clean.copy = 0;
        if (!Persist(clean)) return false;
        current = std::move(clean);
    }
    pending = false;
    return true;
}
bool BeginChange(Settings s, std::string& error, planner::MigrationCounts& queued) {
    ++s.version;
    if (!Persist(s)) return false;
    current = std::move(s);
    pending = current.reset || current.copy;
    Publish(current);
    if (pending && !FinishChange(error, queued) && error.empty())
        error = "设置已保存，设备将在就绪后继续合并";
    return true;
}
} // namespace
bool DisconnectNative(bool calendar) {
    if (calendar && outlook::HasQueuedChanges()) return false;
    std::lock_guard lock(config_mutex);
    planner::MigrationCounts queued;
    std::string error;
    if (pending && !FinishChange(error, queued)) return false;
    if (calendar ? current.calendar != "outlook" : current.reminder != "official") return false;
    Settings s = current;
    s.reset = calendar ? planner::CopyCalendar : planner::CopyReminders;
    s.copy = s.reset;
    if (calendar) s.remove_events = false;
    else s.remove_tasks = false;
    return BeginChange(std::move(s), error, queued) && !pending;
}
void InitSettings() {
    nvs_handle_t h;
    const auto opened = nvs_open("agenda_policy", NVS_READONLY, &h);
    if (opened == ESP_ERR_NVS_NOT_FOUND) {
        current.copy = planner::CopyReminders | planner::CopyCalendar;
        pending = true;
        return;
    }
    if (opened != ESP_OK) return;
    size_t n = 0;
    std::string blob;
    if (!nvs_get_str(h, "config", nullptr, &n) && n && n <= 8192) {
        blob.resize(n);
        if (nvs_get_str(h, "config", blob.data(), &n)) blob.clear();
    }
    nvs_close(h);
    Json j(cJSON_Parse(blob.c_str()), cJSON_Delete);
    Settings s;
    if (j && Decode(j.get(), s)) {
        auto v = cJSON_GetObjectItemCaseSensitive(j.get(), "version");
        s.version = cJSON_IsNumber(v) ? v->valueint : 0;
        auto mask = [&](const char* key) {
            auto v = cJSON_GetObjectItemCaseSensitive(j.get(), key);
            return cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint <= 3 ? v->valueint : 0;
        };
        s.reset = mask("reset");
        s.copy = mask("copy");
        if (!cJSON_HasObjectItem(j.get(), "push_completed"))
            s.copy |= (s.reminder != "none" ? planner::CopyReminders : 0) |
                      (s.calendar != "none" ? planner::CopyCalendar : 0);
        current = s;
        Publish(s);
        pending = s.reset || s.copy;
        RetryPendingSettings();
    }
}
void RetryPendingSettings() {
    if (!pending) return;
    std::unique_lock session(service_mutex, std::try_to_lock);
    if (!session) return;
    std::lock_guard lock(config_mutex);
    static int64_t retry_after = 0;
    const auto now = esp_timer_get_time();
    if (!pending || now < retry_after) return;
    std::string ignored;
    planner::MigrationCounts queued;
    retry_after = FinishChange(ignored, queued) ? 0 : now + 5000000;
}
std::string SettingsJson() {
    std::lock_guard lock(config_mutex);
    return Encode(current, false);
}
namespace {
int lookup_id=0, lookup_version=0;
bool lookup_running=false;
std::string lookup_result;
std::string Discover(bool events, int version, std::string& error) {
    Credentials cfg;
    {
        std::lock_guard lock(config_mutex);
        if (current.version != version) {
            error = "同步设置已更改，请重新查找";
            return {};
        }
        cfg = events ? current.events : current.todos;
    }
    if (cfg.collection.empty() || cfg.password.empty()) {
        error = "先在同步设置保存服务地址、账号和密码";
        return {};
    }
    auto http = Bound(cfg, {}, true);
    const std::string prefix = "<d:propfind xmlns:d=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:caldav\"><d:prop>";
    std::vector<DavEntry> rows;
    auto prop = [&](std::string& url, const std::string& query, const char* depth) {
        for (int i = 0; i < 4; ++i) {
            auto r = http("PROPFIND", url, prefix + query + "</d:prop></d:propfind>", "Depth", depth);
            if (r.status == 301 || r.status == 302 || r.status == 307 || r.status == 308) {
                url = DavLink(url, r.location);
                if (url.empty()) break;
                continue;
            }
            if (r.status == 207 && DavResponse(r.body, rows)) return true;
            error = "发现失败 HTTP " + std::to_string(r.status);
            break;
        }
        return false;
    };
    std::string base = cfg.collection;
    if (!prop(base, "<d:current-user-principal/><c:calendar-home-set/>", "0") || rows.size() != 1) return {};
    if (rows.front().homes.empty()) {
        base = DavLink(base, rows.front().principal);
        if (base.empty() || !prop(base, "<c:calendar-home-set/>", "0") || rows.size() != 1) return {};
    }
    const auto homes = std::move(rows.front().homes);
    if (homes.empty() || homes.size() > 12) {
        error = "未找到可用的日历主目录";
        return {};
    }
    Json root(cJSON_CreateObject(), cJSON_Delete);
    auto list = cJSON_AddArrayToObject(root.get(), "collections");
    if (!list) return {};
    std::vector<std::string> choices;
    for (const auto& href : homes) {
        auto home = DavLink(base, href);
        if (home.empty() || !prop(home,
                                  "<d:resourcetype/><d:displayname/><d:current-user-privilege-set/>"
                                  "<c:supported-calendar-component-set/>",
                                  "1"))
            return {};
        for (const auto& r : rows) {
            if (!r.calendar || (r.components && !(events ? r.event : r.todo))) continue;
            auto url = DavLink(home, r.href);
            if (url.empty() || std::find(choices.begin(), choices.end(), url) != choices.end()) continue;
            auto item = cJSON_CreateObject();
            if (!item || !cJSON_AddItemToArray(list, item) || !cJSON_AddStringToObject(item, "url", url.c_str()) ||
                !cJSON_AddStringToObject(item, "name", r.name.c_str()) ||
                !cJSON_AddBoolToObject(item, "can_create", !r.privileges || r.bind))
                return {};
            choices.push_back(std::move(url));
        }
    }
    {
        std::lock_guard lock(config_mutex);
        if (current.version != version) {
            error = "同步设置已更改，请重新查找";
            return {};
        }
        (events ? discovered_events : discovered_todos) = std::move(choices);
    }
    std::unique_ptr<char, decltype(&cJSON_free)> result(cJSON_PrintUnformatted(root.get()), cJSON_free);
    return result ? result.get() : "";
}
void DiscoverTask(void* arg) {
    {
        int version;
        {
            std::lock_guard lock(config_mutex);
            version = lookup_version;
        }
        std::string error, result;
        try {
            result = Discover(arg != nullptr, version, error);
        } catch (const std::bad_alloc&) {
            error = "设备内存不足，请稍后查找";
        }
        std::lock_guard lock(config_mutex);
        lookup_result = result.empty()
                            ? "{\"error\":\"" + (error.empty() ? "查找失败，请检查网络和集合地址" : error) + "\"}"
                            : std::move(result);
        lookup_running = false;
    }
    vTaskDelete(nullptr);
}
} // namespace
int StartDiscovery(bool events) {
    std::lock_guard lock(config_mutex);
    if (lookup_running) return 0;
    lookup_id = lookup_id == INT32_MAX ? 1 : lookup_id + 1;
    lookup_version = current.version;
    lookup_running = true;
    lookup_result.clear();
    if (xTaskCreate(DiscoverTask, "dav_discovery", 16384, events ? reinterpret_cast<void*>(1) : nullptr, 3,
                    nullptr) != pdPASS) {
        lookup_running = false;
        return 0;
    }
    return lookup_id;
}
std::string DiscoveryStatus(int id) {
    std::lock_guard lock(config_mutex);
    if (id != lookup_id || current.version != lookup_version)
        return R"({"error":"配置已变化，请重新查找日历集合"})";
    return lookup_running ? R"({"pending":true})" : lookup_result;
}
bool SaveSettings(const cJSON* body, std::string& error, planner::MigrationCounts& queued) {
    std::unique_lock session(service_mutex, std::try_to_lock);
    if (!session) {
        error = "请在同步结束后保存";
        return false;
    }
    std::lock_guard lock(config_mutex);
    if (current.reset && !FinishChange(error, queued)) {
        error = "正在恢复上次设置，请稍后重试";
        return false;
    }
    Settings s = current;
    auto version = cJSON_GetObjectItemCaseSensitive(body, "version");
    if (!cJSON_IsNumber(version) || version->valuedouble != s.version) {
        error = "设置已变化，请重新载入";
        return false;
    }
    if (!Decode(body, s)) {
        error = "请检查集合地址、账号凭据和保留天数。账号信息可在网页管理填写";
        return false;
    }
    const bool tasks_changed = current.reminder != s.reminder || current.project != s.project ||
                               current.todos.username != s.todos.username || current.todos.collection != s.todos.collection;
    const bool events_changed = current.calendar != s.calendar || current.events.username != s.events.username ||
                                current.events.collection != s.events.collection;
    if (events_changed && current.calendar=="outlook" && outlook::HasQueuedChanges()) {
        error="日历编辑里还有本机变更，请先同步或撤回再换账号";return false;
    }
    s.reset = (tasks_changed ? planner::CopyReminders : 0) | (events_changed ? planner::CopyCalendar : 0);
    s.copy = (s.reminder != "none" && (tasks_changed || (current.copy & planner::CopyReminders) || (s.include_completed && !current.include_completed))
                  ? planner::CopyReminders : 0) |
             (s.calendar != "none" && (events_changed || (current.copy & planner::CopyCalendar) || (s.include_ended && !current.include_ended))
                  ? planner::CopyCalendar : 0);
    if (tasks_changed) s.remove_tasks = false;
    if (events_changed) s.remove_events = false;
    return BeginChange(std::move(s), error, queued);
}
bool RunSelected(const std::string& install, int today, std::string& result, bool calendar) {
    Settings cfg;
    {
        std::lock_guard lock(config_mutex);
        cfg = current;
    }

    bool ok = true;
    std::string reminder, event;
    if (!calendar && !(cfg.reset & planner::CopyReminders) && (cfg.reminder == "dida" || cfg.reminder == "caldav")) {
        const auto scope = reminder_scope.load();
        auto offset = time_zone::OffsetMinutes();
        ok = cfg.reminder == "dida"
                 ? SyncDida(cfg.project, scope, install, today, offset, Bound({}, cfg.token), reminder, true)
                 : SyncDav(cfg.todos, false, scope, install, today, offset, Bound(cfg.todos), reminder, true);

        if (reminder.empty()) reminder = "待办同步待重试";
    }
    if (calendar && !(cfg.reset & planner::CopyCalendar) && cfg.calendar == "caldav") {
        bool done = SyncDav(cfg.events, true, calendar_scope, install, today, time_zone::OffsetMinutes(),
                            Bound(cfg.events, {}, false, cfg.calendars), event, true, cfg.calendars);
        ok = ok && done;
        if (event.empty()) event = "日历同步待重试";
    }
    for (auto& s : {reminder, event})
        if (!s.empty()) {
            if (!result.empty()) result += " · ";
            result += s;
        }
    return ok;
}
} // namespace agenda
