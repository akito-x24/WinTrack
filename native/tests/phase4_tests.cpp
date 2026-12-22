// Phase 4/5 tests: soft-lock window lifecycle (coordinator), launch URL, tray actions.
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <thread>

#include "soft_lock.h"

using namespace wintrack;
namespace fs = std::filesystem;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (cond) { ++g_pass; }                                                       \
        else { ++g_fail; std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)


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
    fs::path p = fs::temp_directory_path() / ("wintrack_p4_" + std::to_string(std::rand()));
    std::error_code ec;
    fs::remove_all(p, ec);
    fs::create_directories(p);
    return TempDir(std::move(p));
}

static SoftLockRequest mkReq(int64_t id) {
    SoftLockRequest r;
    r.appId = id; r.displayName = "My App & Co"; r.processName = "chrome.exe";
    r.currentUsageSeconds = 900; r.dailyLimitSeconds = 900;
    return r;
}

static void testPath() {
    std::puts("soft lock launch path");
    CHECK(buildSoftLockPath(mkReq(3)) ==
          "/index.html?softlock=1&appId=3&app=My%20App%20%26%20Co&process=chrome.exe&currentUsage=900&dailyLimit=900");
    SoftLockRequest r = mkReq(7);
    r.displayName = "Caf\xc3\xa9 \"x\"";
    CHECK(buildSoftLockPath(r).find("&app=Caf%C3%A9%20%22x%22&") != std::string::npos);
}

static void testCoordinator() {
    std::puts("soft lock coordinator");
    auto d = tmpDir();
    AppState state((d / "t.db").string());
    std::mutex mtx;

    std::vector<std::function<void()>> uiQueue;   // simulated UI thread
    bool postOk = true, openOk = true;
    int opened = 0;
    SoftLockRequest lastReq;
    SoftLockCoordinator c(state, mtx,
        [&](std::function<void()> f) { if (!postOk) return false; uiQueue.push_back(std::move(f)); return true; },
        [&](const SoftLockRequest& r) { ++opened; lastReq = r; return openOk; });
    auto runUi = [&] { auto q = std::move(uiQueue); uiQueue.clear(); for (auto& f : q) f(); };

    // open() is non-blocking and may be called while the caller holds the AppState mutex
    state.markSoftLockActive(5);
    {
        std::lock_guard<std::mutex> lock(mtx);          // the Tracker holds this while calling open()
        CHECK(c.open(mkReq(5)));
        CHECK(c.exists());                               // pending counts as existing (prevents duplicates)
        CHECK(!c.open(mkReq(6)));                        // second request refused while pending
    }
    CHECK(opened == 0);                                  // nothing happens until the UI thread runs
    runUi();
    CHECK(opened == 1 && lastReq.appId == 5 && c.exists() && state.hasActiveSoftLock(5));
    CHECK(!c.open(mkReq(6)));                            // still open

    c.onWindowDestroyed();                               // user clicked a button -> window destroyed
    CHECK(!c.exists());
    CHECK(!state.hasActiveSoftLock(5));
    CHECK(state.activeSoftLockAppIds.empty());           // clears ALL ids, like the Rust handlers

    // window creation fails on the UI thread -> flag and active id are released so it can retry
    state.markSoftLockActive(8);
    openOk = false;
    CHECK(c.open(mkReq(8)));
    runUi();
    CHECK(!c.exists() && !state.hasActiveSoftLock(8));
    openOk = true;
    state.markSoftLockActive(8);
    CHECK(c.open(mkReq(8)));
    runUi();
    CHECK(c.exists() && opened == 3);
    c.onWindowDestroyed();

    // the UI queue is gone (shutting down): open() reports failure and does not stick
    postOk = false;
    CHECK(!c.open(mkReq(9)));
    CHECK(!c.exists());
    postOk = true;

    // an exception while creating the window is treated as failure
    SoftLockCoordinator thrower(state, mtx,
        [&](std::function<void()> f) { f(); return true; },
        [&](const SoftLockRequest&) -> bool { throw std::runtime_error("boom"); });
    state.markSoftLockActive(11);
    CHECK(thrower.open(mkReq(11)));
    CHECK(!thrower.exists() && !state.hasActiveSoftLock(11));
}

static void testCoordinatorThreads() {
    std::puts("soft lock coordinator: monitor thread vs UI thread (no deadlock)");
    auto d = tmpDir();
    AppState state((d / "t.db").string());
    std::mutex mtx;

    std::mutex qm;
    std::vector<std::function<void()>> q;
    std::atomic<bool> stop{false};
    std::atomic<int> opened{0};
    SoftLockCoordinator* cp = nullptr;
    SoftLockCoordinator c(state, mtx,
        [&](std::function<void()> f) { std::lock_guard<std::mutex> l(qm); q.push_back(std::move(f)); return true; },
        [&](const SoftLockRequest&) { ++opened; return true; });
    cp = &c;

    // "UI thread": drains tasks (which lock the AppState mutex) and destroys the window afterwards
    std::thread ui([&] {
        while (!stop) {
            std::vector<std::function<void()>> local;
            { std::lock_guard<std::mutex> l(qm); local.swap(q); }
            for (auto& f : local) { f(); cp->onWindowDestroyed(); }
            std::this_thread::yield();
        }
    });
    // "monitor thread": repeatedly takes the mutex and calls open() like the Tracker does
    for (int i = 0; i < 2000; ++i) {
        std::lock_guard<std::mutex> lock(mtx);
        c.open(mkReq(1));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    stop = true;
    ui.join();
    CHECK(opened.load() > 0);
}

static void testCloseStrategy() {
    std::puts("close strategy: never terminates shared processes");
    SoftLockRequest r;
    r.processName = "notepad.exe";
    CHECK(chooseCloseStrategy(r) == CloseStrategy::CloseWindowThenTerminate);
    r.processName = "NOTEPAD.EXE";
    CHECK(chooseCloseStrategy(r) == CloseStrategy::CloseWindowThenTerminate);

    for (const char* shared : {"chrome.exe", "Chrome.EXE", "msedge.exe", "brave.exe", "firefox.exe", "opera.exe",
                               "vivaldi.exe", "ApplicationFrameHost.exe", "RuntimeBroker.exe", "WWAHost.exe"}) {
        r.processName = shared;
        r.targetIsPwa = false;
        CHECK(chooseCloseStrategy(r) == CloseStrategy::CloseWindowOnly);
    }
    r.processName = "someunknownhost.exe";
    r.targetIsPwa = true;                                     // any PWA: only its window
    CHECK(chooseCloseStrategy(r) == CloseStrategy::CloseWindowOnly);
}

static void testCloseTarget() {
    std::puts("close target: only the soft-locked window, never by image name");
    auto d = tmpDir();
    AppState state((d / "t.db").string());
    std::mutex mtx;
    std::vector<std::function<void()>> uiQueue;
    SoftLockCoordinator c(state, mtx,
        [&](std::function<void()> f) { uiQueue.push_back(std::move(f)); return true; },
        [&](const SoftLockRequest&) { return true; });
    auto runUi = [&] { auto q = std::move(uiQueue); uiQueue.clear(); for (auto& f : q) f(); };

    int calls = 0;
    SoftLockRequest got;
    CloseStrategy gotStrategy{};
    auto doClose = [&](const SoftLockRequest& t, CloseStrategy s) { ++calls; got = t; gotStrategy = s; };

    CHECK(!c.closeTarget("notepad.exe", doClose));            // no soft lock yet: nothing may be closed
    CHECK(calls == 0);

    SoftLockRequest req;
    req.appId = 5; req.displayName = "Notepad"; req.processName = "notepad.exe";
    req.windowHandle = 0xABC; req.processId = 77;
    CHECK(c.open(req));
    runUi();

    CHECK(!c.closeTarget("other.exe", doClose));              // different process name: refused
    CHECK(!c.closeTarget("", doClose));
    CHECK(calls == 0);
    CHECK(c.closeTarget("NOTEPAD.exe", doClose));             // case-insensitive match
    CHECK(calls == 1 && got.windowHandle == 0xABC && got.processId == 77);
    CHECK(gotStrategy == CloseStrategy::CloseWindowThenTerminate);

    c.onWindowDestroyed();                                    // window gone -> no stale target
    CHECK(!c.closeTarget("notepad.exe", doClose));
    CHECK(calls == 1);

    SoftLockRequest pwaReq;                                   // browser PWA: never terminate the browser
    pwaReq.appId = 6; pwaReq.processName = "chrome.exe"; pwaReq.windowHandle = 0x55; pwaReq.processId = 9;
    pwaReq.targetIsPwa = true;
    CHECK(c.open(pwaReq));
    runUi();
    CHECK(c.closeTarget("chrome.exe", doClose));
    CHECK(calls == 2 && got.windowHandle == 0x55 && gotStrategy == CloseStrategy::CloseWindowOnly);
    c.onWindowDestroyed();

    SoftLockCoordinator c2(state, mtx,                        // window creation fails: target must not linger
        [&](std::function<void()> f) { f(); return true; },
        [&](const SoftLockRequest&) { return false; });
    CHECK(c2.open(req));
    CHECK(!c2.closeTarget("notepad.exe", doClose));
    SoftLockCoordinator c3(state, mtx, [&](std::function<void()>) { return false; }, [&](const SoftLockRequest&) { return true; });
    CHECK(!c3.open(req));                                     // post fails: same
    CHECK(!c3.closeTarget("notepad.exe", doClose));
    CHECK(calls == 2);
}

static void testTrayActions() {
    std::puts("tray actions");
    auto d = tmpDir();
    AppState state((d / "t.db").string());
    std::mutex mtx;
    int opens = 0, exits = 0;
    auto open = [&] { ++opens; }; auto ex = [&] { ++exits; };

    applyTrayAction(TrayAction::Pause, state, mtx, open, ex);
    CHECK(state.paused && opens == 0 && exits == 0);
    applyTrayAction(TrayAction::Resume, state, mtx, open, ex);
    CHECK(!state.paused);
    applyTrayAction(TrayAction::Open, state, mtx, open, ex);
    CHECK(opens == 1 && exits == 0);
    applyTrayAction(TrayAction::Exit, state, mtx, open, ex);
    CHECK(exits == 1);
    applyTrayAction(TrayAction::Open, state, mtx, nullptr, nullptr);   // null callbacks tolerated
    applyTrayAction(TrayAction::Exit, state, mtx, nullptr, nullptr);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::srand(static_cast<unsigned>(std::time(nullptr)));
    RUN(testPath);
    RUN(testCoordinator);
    RUN(testCoordinatorThreads);
    RUN(testCloseStrategy);
    RUN(testCloseTarget);
    RUN(testTrayActions);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
