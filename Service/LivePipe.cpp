#include "Service/LivePipe.hpp"
#include "Collector/LiveFeed.hpp"
#include "CorrelationEngine/Scheduling.hpp"
#include "Shared/Utf.hpp"
#include <sddl.h>
#include <wtsapi32.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace titan {
namespace {
struct Handle {
    HANDLE value{};
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

struct Local {
    HLOCAL value{};
    ~Local() { if (value) LocalFree(value); }
};

Local reader_acl(DWORD session) {
    Handle token;
    if (!WTSQueryUserToken(session, &token.value)) return {};
    DWORD size{};
    GetTokenInformation(token.value, TokenLogonSid, nullptr, 0, &size);
    if (!size || size > 65536) return {};
    std::vector<unsigned char> data(size);
    if (!GetTokenInformation(token.value, TokenLogonSid, data.data(), size, &size)) return {};
    const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(data.data());
    if (groups->GroupCount != 1) return {};
    wchar_t* text{};
    if (!ConvertSidToStringSidW(groups->Groups[0].Sid, &text)) return {};
    Local sid{text};
    const auto acl = std::wstring(L"D:P(A;;GA;;;SY)(A;;GR;;;") + text + L")";
    PSECURITY_DESCRIPTOR descriptor{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(), SDDL_REVISION_1,
                                                               &descriptor, nullptr)) return {};
    return Local{descriptor};
}

bool finish_io(HANDLE pipe, OVERLAPPED& operation, std::stop_token stop, DWORD session, bool connect) {
    while (!stop.stop_requested() && WTSGetActiveConsoleSessionId() == session) {
        const auto result = WaitForSingleObject(operation.hEvent, connect ? 250 : 1500);
        if (result == WAIT_OBJECT_0) {
            DWORD transferred{};
            return GetOverlappedResult(pipe, &operation, &transferred, FALSE) != FALSE;
        }
        if (!connect || result != WAIT_TIMEOUT) break;
    }
    CancelIoEx(pipe, &operation);
    DWORD transferred{};
    GetOverlappedResult(pipe, &operation, &transferred, TRUE);
    return false;
}

bool send(HANDLE pipe, HANDLE wake, const void* data, DWORD size, std::stop_token stop, DWORD session) {
    if (size == 0) return true;
    ResetEvent(wake);
    OVERLAPPED operation{};
    operation.hEvent = wake;
    DWORD transferred{};
    if (WriteFile(pipe, data, size, &transferred, &operation)) return transferred == size;
    return GetLastError() == ERROR_IO_PENDING && finish_io(pipe, operation, stop, session, false);
}

void brief_wait(std::stop_token stop) {
    std::mutex mutex;
    std::condition_variable_any wait;
    std::unique_lock lock(mutex);
    wait.wait_for(lock, stop, std::chrono::milliseconds(400), [] { return false; });
}

std::wstring executable_path(const Event& event, std::int64_t frequency) {
    if (event.kind != Kind::process_start || event.pid <= 4 || event.pid == unknown_id ||
        event.name.empty() || frequency <= 0 || event.raw <= 0) return {};
    Handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, event.pid)};
    if (!process.value) return {};
    FILETIME creation{}, exit{}, kernel{}, user{}, now_filetime{};
    LARGE_INTEGER now{};
    if (!GetProcessTimes(process.value, &creation, &exit, &kernel, &user) ||
        !QueryPerformanceCounter(&now) || now.QuadPart < event.raw) return {};
    GetSystemTimePreciseAsFileTime(&now_filetime);
    const auto ticks = [](FILETIME t) { return (std::uint64_t{t.dwHighDateTime} << 32) | t.dwLowDateTime; };
    const auto current = ticks(now_filetime), started = ticks(creation);
    if (started > current) return {};
    const double trace_age = static_cast<double>(now.QuadPart - event.raw) / static_cast<double>(frequency);
    if (static_cast<double>(current - started) / 10'000'000. < trace_age) return {};
    wchar_t path[1024]{};
    DWORD size = static_cast<DWORD>(std::size(path));
    if (!QueryFullProcessImageNameW(process.value, 0, path, &size)) return {};
    const auto file = std::wstring_view(path, size);
    const auto separator = file.find_last_of(L"/\\");
    const auto base = file.substr(separator == std::wstring_view::npos ? 0 : separator + 1);
    const auto ascii_lower = [](std::string value) {
        for (auto& ch : value) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        return value;
    };
    if (ascii_lower(utf8(base)) != ascii_lower(event.name)) return {};
    return std::wstring(file);
}
}

class LivePipe::Impl {
public:
    Impl() : worker_([this](std::stop_token stop) { serve(stop); }) {}

    void submit_modules(std::int64_t raw, std::vector<Event> modules) {
        std::lock_guard lock(snapshot_mutex_);
        snapshot_raw_ = raw;
        snapshot_ = std::move(modules);
        snapshot_ready_.store(true, std::memory_order_release);
    }

    bool take_inventory_request() { return inventory_requested_.exchange(false, std::memory_order_acq_rel); }

    void publish(const Event& event, const TraceStats& stats) {
        if (event.kind == Kind::pool_allocate || event.kind == Kind::pool_free ||
            event.kind == Kind::irp_call || event.kind == Kind::irp_return || event.kind == Kind::pmc_sample) return;
        if (stats.events_lost > last_events_lost_ || stats.buffers_lost > last_buffers_lost_ ||
            event.kind == Kind::loss) {
            last_events_lost_ = stats.events_lost;
            last_buffers_lost_ = stats.buffers_lost;
            inventory_requested_.store(true, std::memory_order_release);
            if (event.kind != Kind::loss) {
                Event gap;
                gap.kind = Kind::loss;
                gap.raw = event.raw;
                gap.seconds = event.seconds;
                gap.name = "System logger reported loss";
                publish_record(gap, stats);
            }
        }
        if (event.kind != Kind::loss && snapshot_ready_.load(std::memory_order_acquire)) {
            std::vector<Event> modules;
            std::int64_t raw{};
            {
                std::lock_guard lock(snapshot_mutex_);
                if (event.raw >= snapshot_raw_ && stats.clock_frequency > 0) {
                    raw = snapshot_raw_;
                    modules.swap(snapshot_);
                    snapshot_ready_.store(false, std::memory_order_release);
                }
            }
            if (!modules.empty()) reconcile(raw, std::move(modules), stats);
        }
        publish_record(event, stats);
    }

private:
    void reconcile(std::int64_t raw, std::vector<Event> modules, const TraceStats& stats) {
        const auto seconds = static_cast<double>(raw - stats.origin) / stats.clock_frequency;
        const auto same_name = [](std::string_view a, std::string_view b) {
            const auto fold = [](char ch) { return ch >= 'A' && ch <= 'Z' ? ch + 'a' - 'A' : ch; };
            return std::ranges::equal(a, b, [&](char x, char y) { return fold(x) == fold(y); });
        };
        std::vector<Event> absent;
        {
            std::lock_guard lock(mutex_);
            for (const auto& [key, active] : images_) {
                if (active.raw > raw) continue;
                const auto found = std::ranges::lower_bound(modules, key.second, {}, &Event::address);
                if (found != modules.end() && found->address == key.second &&
                    same_name(found->name, active.name) && found->value == active.value) continue;
                Event event{};
                event.kind = Kind::image_unload;
                event.pid = 0;
                event.raw = raw;
                event.seconds = seconds;
                event.address = key.second;
                event.name = active.name;
                event.source_flags = reconciled_image_flag;
                absent.push_back(std::move(event));
            }
        }
        for (const auto& event : absent) publish_record(event, stats);
        for (auto& event : modules) {
            if (correlation_.kernel_images().at_base(event.address)) continue;
            event.raw = raw;
            event.seconds = seconds;
            event.source_flags = reconciled_image_flag;
            publish_record(event, stats);
        }
    }

    void publish_record(const Event& event, const TraceStats& stats) {
        auto observation = correlation_.consume(event);
        const auto process_path = executable_path(event, stats.clock_frequency);
        const bool lifetime = event.kind >= Kind::process_start && event.kind <= Kind::image_unload;
        std::lock_guard lock(mutex_);
        meta_.magic_number = live::magic;
        meta_.version = live::revision;
        meta_.origin = stats.origin;
        meta_.frequency = stats.clock_frequency;
        meta_.clock_type = stats.clock_type;
        meta_.loss_known = stats.loss_known;
        meta_.events_lost = stats.events_lost;
        meta_.buffers_lost = stats.buffers_lost;
        if (event.kind == Kind::loss) {
            processes_.clear();
            threads_.clear();
            images_.clear();
            profile_interval_.reset();
        }
        if (event.kind == Kind::profile_interval) profile_interval_ = event;
        if (!connected_ && !lifetime) return;
        Event shared = event;
        shared.frames.clear();
        shared.address = 0;
        if (!process_path.empty()) shared.name = utf8(process_path);
        shared.attributed_module = std::move(observation.module);
        shared.attributed_kernel = observation.kernel_module;
        if (observation.module_size <= UINT32_MAX && observation.module_rva < observation.module_size) {
            shared.attributed_module_size = static_cast<std::uint32_t>(observation.module_size);
            shared.attributed_module_rva = static_cast<std::uint32_t>(observation.module_rva);
            shared.attributed_module_stamp = observation.module_stamp;
        }
        if (lifetime) update_lifetime(event, shared);
        if (connected_) {
            if (queue_.size() == 8192) ++meta_.delivery_lost;
            else queue_.push_back(std::move(shared));
            activity_.notify_one();
        }
    }

    void update_lifetime(const Event& event, Event& shared) {
        switch (event.kind) {
        case Kind::process_start:
            if (processes_.size() < 16384 && (!event.rundown || !processes_.contains(event.pid)))
                processes_.insert_or_assign(event.pid, shared);
            break;
        case Kind::process_end:
            processes_.erase(event.pid);
            break;
        case Kind::thread_start:
            if (threads_.size() < 65536 && (!event.rundown || !threads_.contains(event.tid)))
                threads_.insert_or_assign(event.tid, shared);
            break;
        case Kind::thread_end:
            threads_.erase(event.tid);
            break;
        case Kind::image_load: {
            if (event.pid != 0) break;
            const auto* image = correlation_.kernel_images().at_base(event.address);
            if (!image || (!event.rundown && image->first_raw != event.raw)) break;
            const auto key = std::pair{event.pid, event.address};
            auto at = images_.find(key);
            if (at == images_.end() && images_.size() == 16384) break;
            shared.address_opaque = true;
            shared.address = at != images_.end() && event.rundown ? at->second.address : ++image_id_;
            if (at == images_.end() || !event.rundown) images_.insert_or_assign(key, shared);
            break;
        }
        case Kind::image_unload: {
            if (event.pid != 0 || event.rundown || correlation_.kernel_images().at_base(event.address)) break;
            const auto at = images_.find({event.pid, event.address});
            if (at != images_.end()) {
                shared.address_opaque = true;
                shared.address = at->second.address;
                images_.erase(at);
            }
            break;
        }
        default:
            break;
        }
    }

    void serve(std::stop_token stop) noexcept {
        try {
            Handle wake{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
            if (!wake.value) return;
            while (!stop.stop_requested()) {
                const auto session = WTSGetActiveConsoleSessionId();
                if (session == 0xFFFFFFFFu) { brief_wait(stop); continue; }
                Local acl = reader_acl(session);
                if (!acl.value) { brief_wait(stop); continue; }
                SECURITY_ATTRIBUTES security{sizeof(security), acl.value, FALSE};
                const auto name = live::pipe_name(session);
                Handle pipe{CreateNamedPipeW(name.c_str(),
                    PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_REJECT_REMOTE_CLIENTS,
                    1, 256 * 1024, 0, 0, &security)};
                if (pipe.value == INVALID_HANDLE_VALUE) { brief_wait(stop); continue; }

                ResetEvent(wake.value);
                OVERLAPPED operation{};
                operation.hEvent = wake.value;
                if (!ConnectNamedPipe(pipe.value, &operation)) {
                    const auto error = GetLastError();
                    if (error != ERROR_PIPE_CONNECTED &&
                        (error != ERROR_IO_PENDING || !finish_io(pipe.value, operation, stop, session, true))) continue;
                }
                ULONG client_session{};
                if (!GetNamedPipeClientSessionId(pipe.value, &client_session) || client_session != session) continue;
                stream(pipe.value, wake.value, stop, session);
                std::lock_guard lock(mutex_);
                connected_ = false;
                queue_.clear();
            }
        } catch (...) {
            std::lock_guard lock(mutex_);
            connected_ = false;
            queue_.clear();
        }
    }

    void stream(HANDLE pipe, HANDLE wake, std::stop_token stop, DWORD session) {
        std::vector<Event> inventory;
        const auto refresh_inventory = [&] {
            inventory.clear();
            if (profile_interval_) inventory.push_back(*profile_interval_);
            const auto copy = [&](const auto& source) {
                for (const auto& entry : source) {
                    inventory.push_back(entry.second);
                    inventory.back().rundown = true;
                }
            };
            copy(processes_);
            copy(threads_);
            copy(images_);
        };
        {
            std::lock_guard lock(mutex_);
            connected_ = true;
            meta_.delivery_lost = 0;
            refresh_inventory();
        }
        // Rundown processes precede threads, so the client can establish associations.
        std::size_t next{};
        std::vector<unsigned char> bytes;
        std::vector<Event> events;
        events.reserve(live::batch_limit);
        std::uint64_t announced_loss{};
        while (!stop.stop_requested() && WTSGetActiveConsoleSessionId() == session) {
            live::Header header{};
            {
                std::unique_lock lock(mutex_);
                activity_.wait_for(lock, stop, std::chrono::milliseconds(250), [&] {
                    return meta_.origin > 0 && (next < inventory.size() || !queue_.empty());
                });
                if (meta_.origin <= 0) continue;
                // Finish any inventory already on the wire before replacing it after queue overflow.
                if (next == inventory.size() && announced_loss != meta_.delivery_lost) {
                    meta_.delivery_lost += queue_.size();
                    queue_.clear();
                    refresh_inventory();
                    next = 0;
                    announced_loss = meta_.delivery_lost;
                }
                header = meta_;
                header.delivery_lost = announced_loss;
                events.clear();
                while (events.size() < live::batch_limit && next < inventory.size())
                    events.push_back(std::move(inventory[next++]));
                while (events.size() < live::batch_limit && !queue_.empty()) {
                    events.push_back(std::move(queue_.front()));
                    queue_.pop_front();
                }
            }
            bytes.clear();
            for (const auto& event : events) live::encode(bytes, event);
            header.count = static_cast<std::uint32_t>(events.size());
            header.bytes = static_cast<std::uint32_t>(bytes.size());
            if (!send(pipe, wake, &header, sizeof(header), stop, session) ||
                !send(pipe, wake, bytes.data(), header.bytes, stop, session)) return;
        }
    }

    Correlation correlation_;
    std::mutex snapshot_mutex_;
    std::vector<Event> snapshot_;
    std::int64_t snapshot_raw_{};
    std::atomic_bool snapshot_ready_{}, inventory_requested_{true};
    std::uint64_t last_events_lost_{}, last_buffers_lost_{};
    std::mutex mutex_;
    std::condition_variable_any activity_;
    bool connected_{};
    std::uint64_t image_id_{};
    live::Header meta_{};
    std::unordered_map<std::uint32_t, Event> processes_, threads_;
    std::map<std::pair<std::uint32_t, std::uint64_t>, Event> images_;
    std::deque<Event> queue_;
    std::optional<Event> profile_interval_;
    std::jthread worker_;
};

LivePipe::LivePipe() : impl_(std::make_unique<Impl>()) {}
LivePipe::~LivePipe() = default;
void LivePipe::publish(const Event& event, const TraceStats& stats) { impl_->publish(event, stats); }
void LivePipe::submit_modules(std::int64_t raw, std::vector<Event> modules) {
    impl_->submit_modules(raw, std::move(modules));
}
bool LivePipe::take_inventory_request() { return impl_->take_inventory_request(); }
}

