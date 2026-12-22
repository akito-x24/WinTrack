#include "ipc.h"

namespace wintrack {

namespace {
std::string dumpSafe(const json& j) {
    // Never throw on invalid UTF-8 coming from the OS (window titles, paths): replace instead.
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}
}  // namespace

IpcDispatcher::IpcDispatcher(CommandRouter& router, NativeHandler native)
    : router_(router), native_(std::move(native)) {}

std::string IpcDispatcher::process(const std::string& rawMessage) {
    json msg = json::parse(rawMessage, nullptr, /*allow_exceptions=*/false);
    if (msg.is_discarded() || !msg.is_object()) return {};
    auto idIt = msg.find("id");
    if (idIt == msg.end() || !idIt->is_number_integer()) return {};
    const json id = *idIt;

    auto fail = [&](const std::string& error) {
        return dumpSafe(json{{"id", id}, {"ok", false}, {"error", error}});
    };

    auto cmdIt = msg.find("cmd");
    if (cmdIt == msg.end() || !cmdIt->is_string()) return fail("Missing command name");
    const std::string cmd = cmdIt->get<std::string>();
    json args = json::object();
    if (auto a = msg.find("args"); a != msg.end() && !a->is_null()) args = *a;

    try {
        json result;
        if (cmd.rfind("native_", 0) == 0) {
            if (!native_) throw CommandError("Command " + cmd + " not found");
            result = native_(cmd, args);
        } else {
            result = router_.invoke(cmd, args);
        }
        return dumpSafe(json{{"id", id}, {"ok", true}, {"result", result}});
    } catch (const std::exception& e) {
        return fail(e.what());
    } catch (...) {
        return fail("Unknown error");
    }
}

WorkQueue::WorkQueue() : thread_([this] { run(); }) {}

WorkQueue::~WorkQueue() {
    {
        std::lock_guard<std::mutex> lock(m_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void WorkQueue::post(std::function<void()> job) {
    {
        std::lock_guard<std::mutex> lock(m_);
        if (stopping_) return;
        jobs_.push_back(std::move(job));
    }
    cv_.notify_one();
}

void WorkQueue::run() {
    while (true) {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lock(m_);
            cv_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
            if (jobs_.empty()) return;  // stopping and drained
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        try { job(); } catch (...) {}
    }
}

}  // namespace wintrack
