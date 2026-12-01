#include "agenda_settings.h"
#include "sync_policy.h"
#include "time_zone.h"
#include <cJSON.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_timer.h>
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
    bool mirror = true, remove_tasks = false, remove_events = false;
    int tasks_days = -1, events_days = -1, version = 0;
};
Settings current;
std::vector<std::string> discovered_events, discovered_todos;
uint32_t official_scope = 0, official_list = 0;
std::mutex config_mutex;
std::shared_mutex service_mutex;
auto text(const cJSON* obj, const char* k) {
    auto v = cJSON_GetObjectItemCaseSensitive(obj, k);
    return std::string(cJSON_IsString(v) ? v->valuestring : "");
}
uint32_t Scope(const Credentials& c) {
    return (KeyNumber(c.collection + "\n" + c.username) & 0x3fffffff) | 0x40000000;
}
void Publish(const Settings& s) {
    reminder_scope = s.reminder == "official" ? official_scope
                     : s.reminder == "caldav" ? Scope(s.todos)
                                              : (KeyNumber(s.project) & 0x3fffffff) | 0x80000000;
    calendar_scope = s.calendar == "outlook" ? 0 : Scope(s.events);
    mirror_intervals = s.mirror;
    delete_reminders = s.remove_tasks;
    delete_events = s.remove_events;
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
    if (!priv) {
        cJSON_AddNumberToObject(j.get(), "official_list", official_list);
        cJSON_AddBoolToObject(j.get(), "copy_old_tasks", false);
        cJSON_AddBoolToObject(j.get(), "copy_old_events", false);
    }
    cJSON_AddNumberToObject(j.get(), "version", s.version);
    cJSON_AddNumberToObject(j.get(), "reminder_days", s.tasks_days);
    cJSON_AddNumberToObject(j.get(), "calendar_days", s.events_days);
    cJSON_AddBoolToObject(j.get(), "mirror", s.mirror);
    cJSON_AddBoolToObject(j.get(), "delete_tasks", s.remove_tasks);
    cJSON_AddBoolToObject(j.get(), "delete_events", s.remove_events);
    std::unique_ptr<char, decltype(&cJSON_free)> raw(cJSON_PrintUnformatted(j.get()), cJSON_free);
    return raw ? raw.get() : "";
}
bool Decode(const cJSON* j, Settings& s) {
    auto flag = [&](const char* key, bool& b) {
        auto v = cJSON_GetObjectItemCaseSensitive(j, key);
        if (!cJSON_IsBool(v)) return false;
        b = cJSON_IsTrue(v);
        return true;
    };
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
    if ((s.calendar != "outlook" && s.calendar != "caldav") ||
        (s.reminder != "official" && s.reminder != "dida" && s.reminder != "caldav") ||
        !creds("calendar", s.events) || !creds("todo", s.todos) || !flag("mirror", s.mirror) ||
        !flag("delete_tasks", s.remove_tasks) || !flag("delete_events", s.remove_events) ||
        !days("reminder_days", s.tasks_days) || !days("calendar_days", s.events_days))
        return false;
    auto project = text(j, "project"), token = text(j, "token");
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
        esp_http_client_open(c, body.size()))
        return {};
    for (size_t i = 0; i < body.size();) {
        int n = esp_http_client_write(c, body.data() + i, body.size() - i);
        if (n <= 0) return {};
        i += n;
    }
    auto length = esp_http_client_fetch_headers(c);
    if (length > 256 * 1024 || length < -1) return {};
    reply.status = esp_http_client_get_status_code(c);
    char buf[1536];
    auto until = esp_timer_get_time() + 30000000;
    while (esp_timer_get_time() < until) {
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
Transport Bound(const Credentials& c, const std::string& token = {}, bool discovery = false) {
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
    return [auth, collection = c.collection, discovery](const std::string& m, const std::string& url,
                                                        const std::string& b, const std::string& h,
                                                        const std::string& v) -> Reply {
        if (auth.empty() ||
            (!collection.empty() && url != collection && ChildUrl(collection, url) != url &&
             !(discovery && DavLink(collection, url) == url)) ||
            (collection.empty() && !url.starts_with("https://api.dida365.com/open/v1/")))
            return {};
        return Call(auth, m, url, b, h, v);
    };
}
} // namespace
std::shared_mutex& ServiceLock() { return service_mutex; }
void SelectOfficialList(const std::string& id, const std::string& legacy) {
    std::lock_guard lock(config_mutex);
    official_list = id.empty() ? 0 : KeyNumber(id);
    official_scope = id.empty() || id == legacy ? 0 : std::max<uint32_t>(1, KeyNumber(id) & 0x3fffffffu);
    if (current.reminder == "official") reminder_scope = official_scope;
}
void InitSettings() {
    nvs_handle_t h;
    if (nvs_open("agenda_policy", NVS_READONLY, &h) != ESP_OK) return;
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
        current = s;
        Publish(s);
    }
}
std::string SettingsJson() {
    std::lock_guard lock(config_mutex);
    return Encode(current, false);
}
std::string Discover(bool events, std::string& error) {
    std::shared_lock session(service_mutex, std::try_to_lock);
    if (!session) {
        error = "设置正在保存";
        return {};
    }
    Credentials cfg;
    {
        std::lock_guard lock(config_mutex);
        cfg = events ? current.events : current.todos;
    }
    if (cfg.collection.empty() || cfg.password.empty()) {
        error = "先在同步设置保存服务地址、账号和密码";
        return {};
    }
    auto http = Bound(cfg, {}, true);
    const std::string prefix =
        "<d:propfind xmlns:d=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:caldav\"><d:prop>";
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
    auto home = DavLink(base, rows.front().home);
    if (home.empty()) {
        auto principal = DavLink(base, rows.front().principal);
        if (principal.empty() || !prop(principal, "<c:calendar-home-set/>", "0") || rows.size() != 1)
            return {};
        home = DavLink(principal, rows.front().home);
    }
    if (home.empty() ||
        !prop(home, "<d:resourcetype/><d:displayname/><c:supported-calendar-component-set/>", "1"))
        return {};
    Json root(cJSON_CreateObject(), cJSON_Delete);
    auto list = cJSON_AddArrayToObject(root.get(), "collections");
    if (!list) return {};
    std::vector<std::string> choices;
    for (const auto& r : rows) {
        if (!r.calendar || (r.components && !(events ? r.event : r.todo))) continue;
        auto url = DavLink(home, r.href);
        if (url.empty()) continue;
        auto item = cJSON_CreateObject();
        if (!item || !cJSON_AddItemToArray(list, item)) return {};
        cJSON_AddStringToObject(item, "url", url.c_str());
        cJSON_AddStringToObject(item, "name", r.name.c_str());
        choices.push_back(url);
    }
    {
        std::lock_guard lock(config_mutex);
        (events ? discovered_events : discovered_todos) = std::move(choices);
    }
    std::unique_ptr<char, decltype(&cJSON_free)> result(cJSON_PrintUnformatted(root.get()), cJSON_free);
    return result ? result.get() : "";
}
bool SaveSettings(const cJSON* body, std::string& error, planner::MigrationCounts& queued) {
    std::unique_lock session(service_mutex, std::try_to_lock);
    if (!session) {
        error = "请在同步结束后保存";
        return false;
    }
    std::lock_guard lock(config_mutex);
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
    // Consent applies to this save only. An older client sends neither flag.
    const auto tasks = cJSON_GetObjectItemCaseSensitive(body, "copy_old_tasks");
    const auto events = cJSON_GetObjectItemCaseSensitive(body, "copy_old_events");
    if ((tasks && !cJSON_IsBool(tasks)) || (events && !cJSON_IsBool(events))) {
        error = "请选择要同步的旧事项类型";
        return false;
    }
    if (cJSON_IsTrue(tasks) && s.reminder == "official") {
        const auto list = cJSON_GetObjectItemCaseSensitive(body, "official_list");
        if (!official_list || !cJSON_IsNumber(list) || list->valuedouble != official_list) {
            error = "请先绑定目标待办账号，再重新打开同步设置";
            return false;
        }
    }
    ++s.version;
    auto blob = Encode(s, true);
    nvs_handle_t h;
    if (blob.empty() || nvs_open("agenda_policy", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = !nvs_set_str(h, "config", blob.c_str()) && !nvs_commit(h);
    nvs_close(h);
    if (ok) {
        current = s;
        Publish(s);
        discovered_events.clear();
        discovered_todos.clear();
        const auto copied = planner::CopyExisting(cJSON_IsTrue(tasks), cJSON_IsTrue(events), queued);
        if (copied != planner::Result::Saved)
            error = copied == planner::Result::Full ? "设置已保存，设备空间不足，本次旧事项均未加入同步" :
                                                     "设置已保存，旧事项未能加入同步，请重试";

    }
    return ok;
}
bool RunSelected(const std::string& install, int today, std::string& result) {
    Settings cfg;
    {
        std::lock_guard lock(config_mutex);
        cfg = current;
    }

    bool ok = true;
    std::string reminder, event;
    if (cfg.reminder != "official") {
        const auto scope = reminder_scope.load();
        auto offset = time_zone::OffsetMinutes();
        ok = cfg.reminder == "dida"
                 ? SyncDida(cfg.project, scope, install, today, offset, Bound({}, cfg.token), reminder, true)
                 : SyncDav(cfg.todos, false, scope, install, today, offset, Bound(cfg.todos), reminder, true);

        if (reminder.empty()) reminder = "待办同步待重试";
    }
    if (calendar_scope) {
        bool done = SyncDav(cfg.events, true, calendar_scope, install, today, time_zone::OffsetMinutes(),
                            Bound(cfg.events), event, true);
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
