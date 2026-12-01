#pragma once
#include <windows.h>
#include <evntprov.h>
#include <atomic>
#include <cstdint>
#include <string_view>

namespace titan::instrumentation {
inline constexpr GUID provider{0x0dcf92af, 0x4ea2, 0x4fc9, {0xa8,0x6a,0xe9,0xc0,0x23,0xa4,0x4f,0x92}};
enum class Operation : USHORT { begin = 1, end, counter, event };

#if !defined(TITAN_DISABLE_INSTRUMENTATION)
class Provider {
public:
    Provider() noexcept { EventRegister(&provider, nullptr, nullptr, &handle_); }
    ~Provider() { if (handle_) EventUnregister(handle_); }
    Provider(const Provider&) = delete;
    Provider& operator=(const Provider&) = delete;

    [[nodiscard]] std::uint64_t next_id() noexcept {
        return next_.fetch_add(1, std::memory_order_relaxed);
    }

    [[nodiscard]] bool enabled() const noexcept {
        return handle_ && EventProviderEnabled(handle_, 4, 1);
    }

    ULONG emit(Operation op, std::string_view name, std::uint64_t correlation = 0,
               std::uint64_t value = 0, const GUID* activity = nullptr) const noexcept {
        if (!handle_) return ERROR_INVALID_HANDLE;
        if (name.size() > 240) return ERROR_INVALID_PARAMETER;
        const EVENT_DESCRIPTOR descriptor{static_cast<USHORT>(op), 1, 0, 4, 0, 0, 1};
        if (!EventEnabled(handle_, &descriptor)) return ERROR_SUCCESS;
        const auto size = static_cast<std::uint16_t>(name.size());
        EVENT_DATA_DESCRIPTOR data[4]{};
        EventDataDescCreate(&data[0], &correlation, sizeof(correlation));
        EventDataDescCreate(&data[1], &value, sizeof(value));
        EventDataDescCreate(&data[2], &size, sizeof(size));
        EventDataDescCreate(&data[3], size ? name.data() : "", size);
        return activity ? EventWriteTransfer(handle_, &descriptor, activity, nullptr, 4, data)
                        : EventWrite(handle_, &descriptor, 4, data);
    }
private:
    REGHANDLE handle_{};
    std::atomic_uint64_t next_{1};
};

inline Provider& process_provider() {
    static Provider instance;
    return instance;
}

class Scope {
public:
    // The string must outlive the scope. Typical use passes a string literal.
    explicit Scope(std::string_view name)
        : name_(name), provider_(process_provider()) {
        if (!provider_.enabled()) return;
        id_ = provider_.next_id();
        const auto created = EventActivityIdControl(EVENT_ACTIVITY_CTRL_CREATE_ID, &activity_) == ERROR_SUCCESS;
        begun_ = created && provider_.emit(Operation::begin, name_, id_, 0, &activity_) == ERROR_SUCCESS;
    }
    ~Scope() { if (begun_) provider_.emit(Operation::end, name_, id_, 0, &activity_); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
private:
    std::string_view name_;
    Provider& provider_;
    std::uint64_t id_{};
    GUID activity_{};
    bool begun_{};
};
#endif
}

#define TITAN_JOIN_INNER(a, b) a##b
#define TITAN_JOIN(a, b) TITAN_JOIN_INNER(a, b)
#if !defined(TITAN_DISABLE_INSTRUMENTATION)
#define TITAN_SCOPE(name) ::titan::instrumentation::Scope TITAN_JOIN(titan_scope_, __COUNTER__)(name)
#define TITAN_COUNTER(name, value) ::titan::instrumentation::process_provider().emit(::titan::instrumentation::Operation::counter, name, 0, value)
#define TITAN_EVENT(name) ::titan::instrumentation::process_provider().emit(::titan::instrumentation::Operation::event, name)
#define TITAN_BEGIN(name, activity) ::titan::instrumentation::process_provider().emit(::titan::instrumentation::Operation::begin, name, 0, 0, &(activity))
#define TITAN_END(name, activity) ::titan::instrumentation::process_provider().emit(::titan::instrumentation::Operation::end, name, 0, 0, &(activity))
#else
#define TITAN_SCOPE(name) ((void)0)
#define TITAN_COUNTER(name, value) ((void)0)
#define TITAN_EVENT(name) ((void)0)
#define TITAN_BEGIN(name, activity) ((void)0)
#define TITAN_END(name, activity) ((void)0)
#endif

