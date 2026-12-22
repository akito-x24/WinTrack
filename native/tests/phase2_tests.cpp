// Phase 2 tests for the portable parts of the Windows-facing modules:
// PWA detection, manifest icons, friendly names, Base64, and the tracker's
// session/limit/soft-lock decision logic (with a fake clock and fake shell host).
#include <atomic>
#include <cstdlib>
#include <thread>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>

#include "base64.h"
#include "browser_pwa.h"
#include "friendly_name.h"
#include "manifest_icons.h"
#include "monitor_loop.h"
#include "tracker.h"

using namespace wintrack;
namespace fs = std::filesystem;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (cond) { ++g_pass; }                                                       \
        else { ++g_fail; std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

static const std::string kId = "abcdefghijklmnopabcdefghijklmnop";

static void setEnv(const char* k, const std::string& v) {
#ifdef _WIN32
    _putenv_s(k, v.c_str());
#else
    setenv(k, v.c_str(), 1);
#endif
}


// Run one test group; an exception is reported as a failure with its message (instead of aborting).
#define RUN(fn)                                                                        \
    do {                                                                               \
        try { fn(); }                                                                  \
        catch (const std::exception& e) { ++g_fail; std::printf("  EXCEPTION in %s: %s\n", #fn, e.what()); } \
        catch (...) { ++g_fail; std::printf("  EXCEPTION in %s: unknown\n", #fn); }    \
    } while (0)

// Temporary folder that deletes itself when it goes out of scope. It is declared BEFORE the databases
// that live inside it, so those are destroyed (closed) first: Windows refuses to delete a file that is
// still open, which used to make the tests abort there.
struct TempDir : fs::path {
    explicit TempDir(fs::path p) : fs::path(std::move(p)) {}
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    ~TempDir() { std::error_code ec; fs::remove_all(*this, ec); }
};

static TempDir tmpDir() {
    fs::path p = fs::temp_directory_path() / ("wintrack_p2_" + std::to_string(std::rand()));
    std::error_code ec;
    fs::remove_all(p, ec);
    fs::create_directories(p);
    return TempDir(std::move(p));
}

static void writeFile(const fs::path& p, const std::string& content) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f << content;
}

// ---------------------------------------------------------------------------

static void testBase64() {
    std::puts("base64");
    auto enc = [](const std::string& s) { return base64Encode(reinterpret_cast<const uint8_t*>(s.data()), s.size()); };
    CHECK(enc("") == "");
    CHECK(enc("f") == "Zg==");
    CHECK(enc("fo") == "Zm8=");
    CHECK(enc("foo") == "Zm9v");
    CHECK(enc("foob") == "Zm9vYg==");
    CHECK(enc("fooba") == "Zm9vYmE=");
    CHECK(enc("foobar") == "Zm9vYmFy");
}

static void testPwaPureHelpers() {
    using namespace pwa;
    std::puts("pwa pure helpers (incl. ported Rust unit tests)");

    // Rust test: extracts_chromium_app_id_from_arguments
    std::string text = "\"chrome.exe\" --profile-directory=\"Profile 1\" --app-id=" + kId;
    CHECK(extractAppId(text) == kId);
    CHECK(extractFlagValue(text, "--profile-directory=") == std::string("Profile 1"));

    // Rust test: parses_stable_identifier
    std::string id = makePwaIdentifier(BrowserKind::Edge, "Profile 1", kId);
    CHECK(id == "wintrack-pwa://edge/Profile%201/" + kId);
    auto parsed = parsePwaIdentifier(id);
    CHECK(parsed && parsed->browser == BrowserKind::Edge && parsed->appId == kId && parsed->profile == "Profile 1");

    // Rust test: title_heuristic_requires_close_match
    CHECK(titleMatchesPwa("YouTube", "YouTube"));
    CHECK(titleMatchesPwa("YouTube - Google Chrome", "YouTube"));
    CHECK(!titleMatchesPwa("Inbox - Gmail - Google Chrome", "YouTube"));
    CHECK(!titleMatchesPwa("", "YouTube"));
    CHECK(!titleMatchesPwa("ab", "ab"));                       // display shorter than 3
    CHECK(titleMatchesPwa("Video - YouTube", "YouTube"));      // ends with " - display"
    CHECK(titleMatchesPwa("YouTube - Home - Microsoft Edge", "YouTube"));

    // identifier edge cases
    CHECK(isPwaIdentifier(id));
    CHECK(isPwaIdentifier(id + "?x=1"));                       // query suffix tolerated
    CHECK(!isPwaIdentifier("C:\\Program Files\\chrome.exe"));
    CHECK(!isPwaIdentifier("wintrack-pwa://firefox/Default/" + kId));
    CHECK(!isPwaIdentifier("wintrack-pwa://chrome/Default/short"));
    CHECK(!isPwaIdentifier("wintrack-pwa://chrome/Default"));  // missing app id
    CHECK(isPwaIdentifier("wintrack-pwa://chrome/Default/" + [] { std::string s = "ABCDEFGHIJKLMNOPABCDEFGHIJKLMNOP"; return s; }()));  // lowercased

    CHECK(urlEncode("Profile 1") == "Profile%201");
    CHECK(urlEncode("a-b_c.d~e") == "a-b_c.d~e");
    CHECK(urlDecode("Profile%201") == std::string("Profile 1"));
    CHECK(urlDecode("100%") == std::string("100%"));           // invalid escape kept
    CHECK(!urlDecode("%FF%FE").has_value());                   // invalid UTF-8 rejected
    CHECK(urlDecode(urlEncode("Profil \xc3\xa9")) == std::string("Profil \xc3\xa9"));

    // flags
    CHECK(extractFlagValue("x --foo=bar baz", "--foo=") == std::string("bar"));
    CHECK(extractFlagValue("x --foo=\"a b\" z", "--foo=") == std::string("a b"));
    CHECK(!extractFlagValue("x --foo= z", "--foo=").has_value());
    CHECK(!extractFlagValue("nothing", "--foo=").has_value());
    CHECK(extractAppId("--app-id=XYZ") == std::string("xyz"));  // flag value is not validated (as in Rust)
    CHECK(!extractAppId("no id here").has_value());
    CHECK(extractAppId("junk;" + kId + ";junk") == kId);
    CHECK(!extractAppId("abcdefghijklmnopabcdefghijklmnopq").has_value());  // 33 chars

    // profile from AUMID
    CHECK(profileFromAppUserModelId("Chrome.UserData.Profile 1." + kId, kId) == std::string("Profile 1"));
    CHECK(profileFromAppUserModelId("Chrome.UserData.Default." + kId, kId) == std::string("Default"));
    CHECK(!profileFromAppUserModelId("Chrome." + kId, kId).has_value());
    CHECK(!profileFromAppUserModelId("Something.Else", kId).has_value());

    // app id from path
    CHECK(appIdFromPath(fs::path("/x/Web Applications/_crx_" + kId + "/manifest.json")) == kId);
    CHECK(appIdFromPath(fs::path("/x/" + kId + "/m.json")) == kId);
    CHECK(!appIdFromPath(fs::path("/x/y/m.json")).has_value());

    // icon path from string
    auto ip = iconPathFromString("\"C:\\Users\\me\\icon.ico\" --foo");
    CHECK(ip && ip->generic_string().find("icon.ico") != std::string::npos);
    CHECK(!iconPathFromString("no icon here").has_value());

    // sizes
    CHECK(largestSizeHint("16x16 32x32 256x128") == 256u);
    CHECK(largestSizeHint("any") == std::nullopt);
    CHECK(largestSizeHint("48x48") == 48u);

    // names
    CHECK(cleanDisplayName("  My App.lnk ") == "My App");
    CHECK(cleanDisplayName("tool.exe.lnk") == "tool");
    CHECK(normalizeTitle("  YouTube - Google Chrome ") == "youtube");
    CHECK(normalizeTitle("Docs - Brave Browser") == "docs");

    // shortcut string scraping (ASCII + UTF-16LE, min length 4)
    std::vector<unsigned char> bytes = {0, 1, 2, 3};   // even prefix: UTF-16 runs must be 2-aligned
    for (char c : std::string("--app-id=abcd")) bytes.push_back(static_cast<unsigned char>(c));
    bytes.push_back(0); bytes.push_back(0); bytes.push_back(0);   // keep total offset even (4+13+3)
    for (char c : std::string("wide-string")) { bytes.push_back(static_cast<unsigned char>(c)); bytes.push_back(0); }
    bytes.push_back(0); bytes.push_back(0);
    auto strs = extractShortcutStrings(bytes);
    bool foundAscii = false, foundWide = false;
    for (auto& s : strs) { if (s == "--app-id=abcd") foundAscii = true; if (s == "wide-string") foundWide = true; }
    CHECK(foundAscii && foundWide);

    CHECK(browserFromProcessName("Chrome.EXE") == BrowserKind::Chrome);
    CHECK(browserFromProcessName("msedge.exe") == BrowserKind::Edge);
    CHECK(browserFromProcessName("brave.exe") == BrowserKind::Brave);
    CHECK(!browserFromProcessName("firefox.exe").has_value());
}

static void testPwaResolution() {
    using namespace pwa;
    std::puts("pwa resolution against fake Start Menu + browser profile");
    auto d = tmpDir();
    setEnv("APPDATA", (d / "roaming").string());
    setEnv("LOCALAPPDATA", (d / "local").string());
    setEnv("PROGRAMDATA", (d / "programdata-empty").string());   // never scan the real machine-wide Start Menu

    // A Start Menu shortcut for a Chrome PWA (binary-ish .lnk containing the launch args).
    fs::path iconFile = d / "icons" / "app.ico";
    writeFile(iconFile, "ICO");
    std::string lnk = std::string("\x4c\x00\x00\x00\x01\x14\x02\x00", 8) +
                      "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe" + std::string(1, '\0') +
                      "--profile-directory=\"Profile 1\" --app-id=" + kId + std::string(1, '\0') +
                      "Chrome.UserData.Profile 1." + kId + std::string(1, '\0') + "\"" + iconFile.string() + "\"";
    fs::path programs = d / "roaming" / "Microsoft" / "Windows" / "Start Menu" / "Programs" / "Chrome Apps";
    writeFile(programs / "Cool App.lnk", lnk);
    // A non-PWA shortcut that must be ignored (no app id).
    writeFile(programs / "Plain Chrome.lnk", "C:\\...\\chrome.exe --new-window");

    // Chrome profile with a registered web app manifest (not in Start Menu).
    fs::path profile = d / "local" / "Google" / "Chrome" / "User Data" / "Profile 1";
    writeFile(profile / "Preferences", "{}");
    std::string id2 = "ponmlkjihgfedcbaponmlkjihgfedcba";
    id2 = "ppppppppppppppppppppppppppppppaa";
    fs::path res = profile / "Web Applications" / "Manifest Resources" / id2;
    writeFile(res / "manifest.json",
              "{\"name\":\"Registered App\",\"icons\":[{\"src\":\"icons/48.png\",\"sizes\":\"48x48\"},"
              "{\"src\":\"icons/192.png\",\"sizes\":\"192x192\"}]}");
    writeFile(res / "icons" / "48.png", "p48");
    writeFile(res / "icons" / "192.png", "p192");

    // 1) by exact AppUserModelID match from the shortcut
    auto r = resolveBrowserPwa(BrowserKind::Chrome, "C:\\chrome.exe",
                               std::string("Chrome.UserData.Profile 1." + kId), "whatever");
    CHECK(r && r->displayName == "Cool App");
    CHECK(r && r->stableIdentifier == "wintrack-pwa://chrome/Profile%201/" + kId);

    // 2) by app id embedded in an AUMID that differs in text
    auto r2 = resolveBrowserPwa(BrowserKind::Chrome, "", std::string("Other.Prefix." + kId), "x");
    CHECK(r2 && r2->displayName == "Cool App");

    // 3) title match against shortcut display name
    auto r3 = resolveBrowserPwa(BrowserKind::Chrome, "", std::nullopt, "Cool App - Google Chrome");
    CHECK(r3 && r3->stableIdentifier == "wintrack-pwa://chrome/Profile%201/" + kId);

    // 4) registered app found only through the profile manifest, matched by title
    auto r4 = resolveBrowserPwa(BrowserKind::Chrome, "", std::nullopt, "Registered App");
    CHECK(r4 && r4->displayName == "Registered App");
    CHECK(r4 && r4->stableIdentifier == "wintrack-pwa://chrome/Profile%201/" + id2);

    // 5) AUMID resolved via browser registration (not in Start Menu)
    auto r5 = resolveBrowserPwa(BrowserKind::Chrome, "", std::string("Chrome.UserData.Profile 1." + id2), "zzz");
    CHECK(r5 && r5->displayName == "Registered App");

    // 6) AUMID with unknown app id still yields an identifier (name = app id)
    std::string id3 = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab";
    auto r6 = resolveBrowserPwa(BrowserKind::Chrome, "", std::string("Chrome.UserData.Default." + id3), "zzz");
    CHECK(r6 && r6->displayName == id3 && r6->stableIdentifier == "wintrack-pwa://chrome/Default/" + id3);

    // 7) plain browser window: no match
    CHECK(!resolveBrowserPwa(BrowserKind::Chrome, "", std::nullopt, "Google - Google Chrome").has_value());
    // other browser has no shortcuts
    CHECK(!resolveBrowserPwa(BrowserKind::Edge, "", std::nullopt, "Cool App").has_value());

    // identifier -> metadata
    std::string ident = "wintrack-pwa://chrome/Profile%201/" + kId;
    CHECK(displayNameForIdentifier(ident) == std::string("Cool App"));
    auto icon = iconPathForIdentifier(ident);
    CHECK(icon && fs::exists(*icon));
    std::string ident2 = "wintrack-pwa://chrome/Profile%201/" + id2;
    auto icon2 = iconPathForIdentifier(ident2);
    CHECK(icon2 && icon2->filename() == "192.png");   // largest manifest icon wins
    CHECK(encodePngIcon(*icon2) == std::string("cDE5Mg=="));  // base64("p192")
    CHECK(!encodePngIcon(*icon).has_value());                  // .ico is not PNG
    CHECK(!displayNameForIdentifier("wintrack-pwa://chrome/Default/" + id3).has_value());
}

static void testManifestIconsAndFriendlyNames() {
    std::puts("manifest icons + friendly names");
    auto d = tmpDir();

    // AppxManifest with scaled variants
    fs::path pkg = d / "WindowsApps" / "Foo_1.0_x64__abc";
    writeFile(pkg / "AppxManifest.xml",
              "<Package><Applications><Application><uap:VisualElements Square44x44Logo=\"Assets\\x.png\" "
              "Square150x150Logo='Assets/big.png' /></Application></Applications>"
              "<Properties><Logo>Assets/store.png</Logo></Properties></Package>");
    writeFile(pkg / "Assets" / "x.scale-100.png", "1");
    writeFile(pkg / "Assets" / "x.scale-200.png", "22222");
    writeFile(pkg / "Assets" / "big.png", "333");
    writeFile(pkg / "Assets" / "notanicon.txt", "zzz");

    auto vals = extractXmlAttributeValues("<a Logo=\"A\" Logo='B' Logo=\"C\">", "Logo");
    CHECK(vals.size() == 3 && vals[0] == "A" && vals[1] == "C" && vals[2] == "B");

    auto cands = windowsAppsManifestIconCandidates((pkg / "Foo.exe").string());
    CHECK(!cands.empty());
    // ascending by size; largest (x.scale-200.png, 5 bytes) is last
    CHECK(cands.back().filename() == "x.scale-200.png");
    for (auto& c : cands) CHECK(c.extension() == ".png");
    CHECK(windowsAppsManifestIconCandidates((d / "nowhere" / "a.exe").string()).empty());

    // friendly names from Start Menu shortcuts
    setEnv("APPDATA", (d / "roaming").string());
    setEnv("PROGRAMDATA", (d / "programdata-empty").string());   // never scan the real machine-wide Start Menu
    fs::path programs = d / "roaming" / "Microsoft" / "Windows" / "Start Menu" / "Programs";
    writeFile(programs / "Dev" / "Visual Studio Code.lnk", "x");
    writeFile(programs / "Notepad Plus.lnk", "x");
    CHECK(scanStartMenuFolder(programs, "code.exe") == std::string("Visual Studio Code"));
    CHECK(!scanStartMenuFolder(programs, "totallyunknown.exe").has_value());

    auto fallback = [](const std::string& p) -> std::optional<std::string> {
        return p.find("legacy") != std::string::npos ? std::optional<std::string>("Legacy Tool") : std::nullopt;
    };
    CHECK(getFriendlyName("C:/apps/code.exe", fallback) == std::string("Visual Studio Code"));
    CHECK(getFriendlyName("C:/apps/legacy.exe", fallback) == std::string("Legacy Tool"));  // version-info fallback
    CHECK(!getFriendlyName("C:/apps/qqqq.exe", fallback).has_value());
    CHECK(!getFriendlyName("C:/apps/legacy.exe", nullptr).has_value());  // null fallback must not crash
}

// ---------------------------------------------------------------------------
// Tracker
// ---------------------------------------------------------------------------

struct FakeHost : IMonitorHost {
    std::vector<std::pair<std::string, std::string>> notifications;
    bool windowExists = false;
    bool openOk = true;
    int opens = 0;
    SoftLockRequest lastRequest;
    void showNotification(const std::string& t, const std::string& b) override { notifications.push_back({t, b}); }
    bool softLockWindowExists() override { return windowExists; }
    bool openSoftLockWindow(const SoftLockRequest& r) override {
        ++opens;
        lastRequest = r;
        if (openOk) windowExists = true;
        return openOk;
    }
};

struct FakeClock {
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    std::string dateTime = "2026-10-31T10:00:00";
    std::string date;
    TrackerClock make() {
        return TrackerClock{[this] { return now; }, [this] { return dateTime; }, [this] { return date; }};
    }
    void advance(int secs) { now += std::chrono::seconds(secs); }
};

static std::string realLocalDate() {
    std::time_t t = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    char buf[16];
    std::strftime(buf, sizeof buf, "%Y-%m-%d", &tmv);
    return buf;
}

static ForegroundApp mkApp(const std::string& name, const std::string& path, const std::string& title = "t") {
    ForegroundApp a;
    a.appName = name; a.executablePath = path; a.windowTitle = title; a.processName = name;
    return a;
}

static void testTrackerSessions() {
    std::puts("tracker: sessions");
    auto d = tmpDir();
    AppState state((d / "t.db").string());
    std::mutex mtx;
    FakeHost host;
    FakeClock clock;
    clock.date = realLocalDate();
    Tracker tr(state, mtx, host, clock.make());

    // app A for 30s, then B for 10s, then nothing
    tr.tick(false, 300, 0, mkApp("a.exe", "C:\\a.exe", "Doc A"));
    CHECK(state.currentApp == std::string("a.exe"));
    CHECK(state.sessionStart == std::string("2026-10-31T10:00:00"));
    clock.advance(30);
    clock.dateTime = "2026-10-31T10:00:30";
    tr.tick(false, 300, 0, mkApp("b.exe", "C:\\b.exe", "Doc B"));
    clock.advance(10);
    clock.dateTime = "2026-10-31T10:00:40";
    tr.tick(false, 300, 0, std::nullopt);
    CHECK(!state.currentApp.has_value());

    auto tl = state.db.getTimeline("2026-10-31");
    CHECK(tl["sessions"].size() == 2);
    CHECK(tl["sessions"][0]["app_name"] == "a");   // ".exe" stripped for display
    CHECK(tl["sessions"][0]["duration_seconds"] == 30);
    CHECK(tl["sessions"][0]["window_title"] == "Doc A");
    CHECK(tl["sessions"][0]["start_time"] == "2026-10-31T10:00:00");
    CHECK(tl["sessions"][0]["end_time"] == "2026-10-31T10:00:30");
    CHECK(tl["sessions"][1]["duration_seconds"] == 10);

    // sub-second sessions are dropped
    tr.tick(false, 300, 0, mkApp("c.exe", "C:\\c.exe"));
    tr.tick(false, 300, 0, std::nullopt);
    CHECK(state.db.getTimeline("2026-10-31")["sessions"].size() == 2);

    // same app across ticks stays one session
    clock.dateTime = "2026-10-31T11:00:00";
    tr.tick(false, 300, 0, mkApp("a.exe", "C:\\a.exe"));
    clock.advance(5);
    tr.tick(false, 300, 0, mkApp("a.exe", "C:\\a.exe"));
    clock.advance(5);
    tr.tick(false, 300, 0, mkApp("b.exe", "C:\\b.exe"));
    CHECK(state.db.getTimeline("2026-10-31")["sessions"].size() == 3);
    CHECK(state.db.getTimeline("2026-10-31")["sessions"][2]["duration_seconds"] == 10);

    // idle ends the session and does not start a new one
    clock.advance(20);
    tr.tick(false, 300, 301, mkApp("b.exe", "C:\\b.exe"));
    CHECK(state.isIdle);
    CHECK(!state.currentApp.has_value());
    CHECK(state.db.getTimeline("2026-10-31")["sessions"].size() == 4);
    // threshold 0 disables idle detection
    tr.tick(false, 0, 99999, mkApp("b.exe", "C:\\b.exe"));
    CHECK(!state.isIdle && state.currentApp == std::string("b.exe"));

    // pause flushes
    clock.advance(7);
    tr.tick(true, 300, 0, mkApp("b.exe", "C:\\b.exe"));
    CHECK(state.db.getTimeline("2026-10-31")["sessions"].size() == 5);

    // WinTrack itself is never tracked
    tr.tick(false, 300, 0, mkApp("WinTrack.exe", "C:\\wintrack.exe"));
    CHECK(!state.currentApp.has_value());

    // ignored apps are treated as no foreground app
    auto [id, ig] = state.db.upsertApp("secret.exe", "C:\\secret.exe");
    (void)ig;
    state.db.setAppIgnored(id, true);
    tr.tick(false, 300, 0, mkApp("secret.exe", "C:\\secret.exe"));
    CHECK(!state.currentApp.has_value());
}

static void testTrackerLimits() {
    std::puts("tracker: limits, reminders, soft lock");
    auto d = tmpDir();
    AppState state((d / "t.db").string());
    std::mutex mtx;
    FakeHost host;
    FakeClock clock;
    clock.date = realLocalDate();
    Tracker tr(state, mtx, host, clock.make());

    auto [id, ig] = state.db.upsertApp("game.exe", "C:\\game.exe");
    (void)ig;
    state.db.updateAppDailyLimit(id, 15);          // 900 s
    state.db.updateAppReminderInterval(id, 5);     // 300 s
    state.db.setAppSoftLockEnabled(id, true);
    // 600 s already used today
    std::string today = realLocalDate();
    state.db.insertSession(id, "t", today + "T08:00:00", today + "T08:10:00", 600, false);

    auto app = mkApp("game.exe", "C:\\game.exe");
    app.monitorBounds = MonitorBounds{0, 0, 1920, 1080};

    tr.tick(false, 300, 0, app);          // total 600 < 900: nothing
    CHECK(host.notifications.empty() && host.opens == 0);

    clock.advance(299);
    tr.tick(false, 300, 0, app);          // 899
    CHECK(host.notifications.empty());

    clock.advance(1);
    tr.tick(false, 300, 0, app);          // 900: limit reached
    CHECK(host.notifications.size() == 1);
    CHECK(host.notifications[0].first == "Daily Limit Reached");
    CHECK(host.notifications[0].second == "game has reached its daily limit.");
    CHECK(host.opens == 1);               // soft lock fired (no extension)
    CHECK(host.lastRequest.appId == id && host.lastRequest.dailyLimitSeconds == 900);
    CHECK(host.lastRequest.currentUsageSeconds == 900);
    CHECK(host.lastRequest.monitorBounds && host.lastRequest.monitorBounds->width == 1920);
    CHECK(state.hasActiveSoftLock(id));

    // limit notification only once per day; reminder only after interval; soft lock not duplicated
    clock.advance(60);
    tr.tick(false, 300, 0, app);
    CHECK(host.notifications.size() == 1);
    CHECK(host.opens == 1);
    clock.advance(240);                   // +300 s since marking -> reminder
    tr.tick(false, 300, 0, app);
    CHECK(host.notifications.size() == 2 && host.notifications[1].first == "Reminder");
    CHECK(host.notifications[1].second == "You're still using game after exceeding its limit.");

    // user grants a 5 min extension and the window closes
    host.windowExists = false;
    state.grantSoftLockExtension(id, today, 600);   // effective limit 1500 s (usage is already 1200 s)
    CHECK(!state.hasActiveSoftLock(id));
    clock.advance(10);
    tr.tick(false, 300, 0, app);          // total < limit+300 -> no new lock
    CHECK(host.opens == 1);
    clock.advance(300);
    tr.tick(false, 300, 0, app);          // beyond extension -> locks again
    CHECK(host.opens == 2);

    // window creation failure clears the active flag so it can retry
    host.windowExists = false;
    state.clearSoftLockActive(id);
    host.openOk = false;
    tr.tick(false, 300, 0, app);
    CHECK(host.opens == 3 && !state.hasActiveSoftLock(id));
    host.openOk = true;
    tr.tick(false, 300, 0, app);
    CHECK(host.opens == 4 && state.hasActiveSoftLock(id));

    // reminder interval 0 disables reminders; soft lock disabled -> no window
    auto [id2, ig2] = state.db.upsertApp("other.exe", "C:\\other.exe");
    (void)ig2;
    state.db.updateAppDailyLimit(id2, 15);
    state.db.updateAppReminderInterval(id2, 0);
    state.db.insertSession(id2, "t", today + "T09:00:00", today + "T09:20:00", 1200, false);
    host.notifications.clear();
    int opensBefore = host.opens;
    tr.tick(false, 300, 0, mkApp("other.exe", "C:\\other.exe"));
    CHECK(host.notifications.size() == 1 && host.notifications[0].first == "Daily Limit Reached");
    clock.advance(1000);
    tr.tick(false, 300, 0, mkApp("other.exe", "C:\\other.exe"));
    CHECK(host.notifications.size() == 1);   // no reminders
    CHECK(host.opens == opensBefore);        // soft lock off

    // extensions from previous days are discarded
    state.softLockExtensions[{id, "2000-01-01"}] = 999;
    tr.tick(false, 300, 0, mkApp("other.exe", "C:\\other.exe"));
    bool oldGone = true;
    for (auto& [k, v] : state.softLockExtensions) if (k.second == "2000-01-01") oldGone = false;
    CHECK(oldGone);
}


static void testNotificationToggle() {
    std::puts("tracker: honours the notifications setting");
    auto d = tmpDir();
    AppState state((d / "t.db").string());
    std::mutex mtx;
    FakeHost host;
    FakeClock clock;
    clock.date = realLocalDate();
    Tracker tr(state, mtx, host, clock.make());

    auto [id, ig] = state.db.upsertApp("game.exe", "C:\\game.exe");
    (void)ig;
    state.db.updateAppDailyLimit(id, 15);
    state.db.updateAppReminderInterval(id, 5);
    state.db.setAppSoftLockEnabled(id, true);
    std::string today = realLocalDate();
    state.db.insertSession(id, "t", today + "T08:00:00", today + "T08:15:00", 900, false);   // already at the limit

    state.db.updateSettings(json{{"notification_enabled", false}});
    auto app = mkApp("game.exe", "C:\\game.exe");
    tr.tick(false, 300, 0, app);
    CHECK(host.notifications.empty());          // switched off: nothing shown
    CHECK(host.opens == 1);                     // ...but soft lock is not a notification and still fires
    clock.advance(600);
    tr.tick(false, 300, 0, app);
    CHECK(host.notifications.empty());          // reminders are silenced too

    state.db.updateSettings(json{{"notification_enabled", true}});
    tr.tick(false, 300, 0, app);
    CHECK(host.notifications.size() >= 1 && host.notifications[0].first == "Daily Limit Reached");  // not lost: it was never marked as sent
    size_t n = host.notifications.size();
    tr.tick(false, 300, 0, app);
    bool limitAgain = false;
    for (size_t i = 1; i < host.notifications.size(); ++i) if (host.notifications[i].first == "Daily Limit Reached") limitAgain = true;
    CHECK(!limitAgain && host.notifications.size() >= n);   // and it is sent only once
}

static void testSoftLockRequestTarget() {
    std::puts("tracker: soft-lock request carries the target window");
    auto d = tmpDir();
    AppState state((d / "t.db").string());
    std::mutex mtx;
    FakeHost host;
    FakeClock clock;
    clock.date = realLocalDate();
    Tracker tr(state, mtx, host, clock.make());
    std::string today = realLocalDate();

    auto [id, ig] = state.db.upsertApp("notepad.exe", "C:\\Windows\\notepad.exe");
    (void)ig;
    state.db.updateAppDailyLimit(id, 15);
    state.db.setAppSoftLockEnabled(id, true);
    state.db.insertSession(id, "t", today + "T08:00:00", today + "T08:15:00", 900, false);
    auto app = mkApp("notepad.exe", "C:\\Windows\\notepad.exe");
    app.windowHandle = 0x1234; app.processId = 42;
    tr.tick(false, 300, 0, app);
    CHECK(host.opens == 1);
    CHECK(host.lastRequest.windowHandle == 0x1234 && host.lastRequest.processId == 42);
    CHECK(!host.lastRequest.targetIsPwa && host.lastRequest.processName == "notepad.exe");

    host.windowExists = false;
    state.clearSoftLockActive(id);
    std::string pwaId = "wintrack-pwa://chrome/Default/abcdefghijklmnopabcdefghijklmnop";
    auto [id2, ig2] = state.db.upsertApp("YouTube", pwaId);
    (void)ig2;
    state.db.updateAppDailyLimit(id2, 15);
    state.db.setAppSoftLockEnabled(id2, true);
    state.db.insertSession(id2, "t", today + "T09:00:00", today + "T09:15:00", 900, false);
    auto pwaApp = mkApp("YouTube", pwaId);
    pwaApp.processName = "chrome.exe"; pwaApp.windowHandle = 0x9999; pwaApp.processId = 7;
    tr.tick(false, 300, 0, pwaApp);
    CHECK(host.opens == 2 && host.lastRequest.targetIsPwa);
    CHECK(host.lastRequest.windowHandle == 0x9999 && host.lastRequest.processName == "chrome.exe");
}

static void testFlushSession() {
    std::puts("tracker: flushSession (exit / suspend / shutdown)");
    auto d = tmpDir();
    AppState state((d / "t.db").string());
    std::mutex mtx;
    FakeHost host;
    FakeClock clock;
    clock.date = realLocalDate();
    Tracker tr(state, mtx, host, clock.make());

    tr.tick(false, 300, 0, mkApp("a.exe", "C:\\a.exe", "Doc"));
    CHECK(state.currentApp == std::string("a.exe"));
    tr.flushSession();                                  // < 1 s: nothing is written, session is dropped
    CHECK(!state.currentApp.has_value() && !state.sessionStart.has_value());
    CHECK(state.db.getTimeline("2026-10-31")["sessions"].empty());

    clock.dateTime = "2026-10-31T10:00:00";
    tr.tick(false, 300, 0, mkApp("a.exe", "C:\\a.exe", "Doc"));
    clock.advance(30);
    clock.dateTime = "2026-10-31T10:00:30";
    tr.flushSession();                                  // the app is closed mid-session
    auto tl = state.db.getTimeline("2026-10-31");
    CHECK(tl["sessions"].size() == 1);                  // the in-progress time is no longer lost
    CHECK(tl["sessions"][0]["duration_seconds"] == 30);
    CHECK(tl["sessions"][0]["end_time"] == "2026-10-31T10:00:30");
    CHECK(!state.currentApp.has_value());

    tr.flushSession();                                  // idempotent
    CHECK(state.db.getTimeline("2026-10-31")["sessions"].size() == 1);

    tr.tick(false, 300, 0, mkApp("a.exe", "C:\\a.exe", "Doc"));
    CHECK(state.currentApp == std::string("a.exe"));    // tracking resumes normally afterwards
}

static void testFlushConcurrent() {
    std::puts("tracker: flushSession from another thread while ticking (no data race)");
    auto d = tmpDir();
    AppState state((d / "t.db").string());
    std::mutex mtx;
    FakeHost host;
    Tracker tr(state, mtx, host);                       // real clock: thread-safe
    std::atomic<bool> stop{false};
    std::thread flusher([&] { while (!stop) { tr.flushSession(); std::this_thread::yield(); } });
    for (int i = 0; i < 400; ++i) {
        tr.tick(false, 300, 0, mkApp(i % 2 ? "a.exe" : "b.exe", i % 2 ? "C:\\a.exe" : "C:\\b.exe"));
        if (i % 7 == 0) tr.tick(false, 300, 0, std::nullopt);
    }
    stop = true;
    flusher.join();
    CHECK(true);   // the real assertion is "TSan reports nothing" (see sanitizer run)
}

static void testMonitorLoopThread() {
    std::puts("monitor loop thread");
    auto d = tmpDir();
    AppState state((d / "t.db").string());
    std::mutex mtx;
    FakeHost host;
    Tracker tr(state, mtx, host);   // real clock

    std::atomic<int> calls{0};
    MonitorProviders prov;
    prov.foreground = [&]() -> std::optional<ForegroundApp> { ++calls; return mkApp("loop.exe", "C:\\loop.exe"); };
    prov.idleSeconds = [] { return uint64_t{0}; };

    MonitorLoop loop(state, mtx, tr, prov);
    loop.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(1400));   // polling interval is clamped to >= 1000 ms
    auto t0 = std::chrono::steady_clock::now();
    loop.stop();
    auto stopMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(calls.load() >= 1);
    CHECK(stopMs < 500);                       // stop() interrupts the sleep promptly
    {
        std::lock_guard<std::mutex> lock(mtx);
        CHECK(state.currentApp == std::string("loop.exe"));
    }
    loop.stop();                               // idempotent
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::srand(static_cast<unsigned>(std::time(nullptr)));
    RUN(testBase64);
    RUN(testPwaPureHelpers);
    RUN(testPwaResolution);
    RUN(testManifestIconsAndFriendlyNames);
    RUN(testTrackerSessions);
    RUN(testTrackerLimits);
    RUN(testNotificationToggle);
    RUN(testSoftLockRequestTarget);
    RUN(testFlushSession);
    RUN(testFlushConcurrent);
    RUN(testMonitorLoopThread);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
