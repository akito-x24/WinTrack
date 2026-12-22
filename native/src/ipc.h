// JSON message protocol between the React UI and the host (see frontend/src/utils/bridge.ts).
//   UI   -> host : {"id":N,"cmd":"name","args":{...}}
//   host -> UI   : {"id":N,"ok":true,"result":...}  |  {"id":N,"ok":false,"error":"message"}
#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "commands.h"

namespace wintrack {

class IpcDispatcher {
public:
    // Handler for `native_*` commands (dialogs, autostart, window control...). Throws on error.
    using NativeHandler = std::function<json(const std::string& cmd, const json& args)>;

    explicit IpcDispatcher(CommandRouter& router, NativeHandler native = {});

    // Processes one raw message and returns the reply JSON. Returns an empty string when the
    // message is malformed and has no usable id (nothing can be answered). Never throws.
    // Safe to call from any worker thread.
    std::string process(const std::string& rawMessage);

private:
    CommandRouter& router_;
    NativeHandler native_;
};

// Single worker thread executing queued jobs in order. Keeps command execution (which may wait on
// the AppState mutex or do disk I/O) off the UI thread.
class WorkQueue {
public:
    WorkQueue();
    ~WorkQueue();  // drains pending jobs, then joins
    WorkQueue(const WorkQueue&) = delete;
    WorkQueue& operator=(const WorkQueue&) = delete;
    void post(std::function<void()> job);

private:
    void run();
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    bool stopping_ = false;
    std::thread thread_;
};

}  // namespace wintrack
