#include "Collector/Trace.hpp"
#include "Collector/ETW/HardwareSources.hpp"
#include "Collector/LiveFeed.hpp"
#include "Collector/SymbolEngine/Symbols.hpp"
#include "CorrelationEngine/Scheduling.hpp"
#include "CorrelationEngine/DriverProfiler.hpp"
#include "MetricsEngine/Statistics.hpp"
#include "SDK/TitanInstrumentation.hpp"
#include "Shared/Utf.hpp"
#include "StorageEngine/Archive.hpp"
#include <objbase.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <regex>
#include <thread>

namespace {
std::stop_source stop_source;
BOOL WINAPI console(DWORD type) {
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
    stop_source.request_stop();
    return TRUE;
}

std::string json(std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    std::string result = "\"";
    for (unsigned char ch : value) {
        if (ch == '"' || ch == '\\') result += '\\';
        if (ch < 32) {
            result += "\\u00";
            result += hex[ch >> 4];
            result += hex[ch & 15];
        } else {
            result += static_cast<char>(ch);
        }
    }
    return result + '"';
}

std::string csv(std::string_view value) {
    std::string result = "\"";
    for (char ch : value) {
        if (ch == '"') result += '"';
        result += ch;
    }
    return result + '"';
}

std::string guid(const GUID& value) {
    wchar_t result[40]{};
    StringFromGUID2(value, result, static_cast<int>(std::size(result)));
    return titan::utf8(result);
}

bool integer(std::wstring_view input, unsigned& result) {
    const auto text = titan::utf8(input);
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

enum class Format { summary, csv, json, perfetto };

struct Arguments {
    titan::TraceOptions trace;
    std::wstring archive_input, archive_output, symbol_dir, compare;
    std::string workload;
    unsigned seconds{15}, pid{titan::unknown_id}, excluded_pid{titan::unknown_id};
    std::vector<std::regex> process_rules, exclusions;
    bool statistics{};
    bool findings{};
    bool driver_report{}, boot_analysis{};
    Format format{};
};

int usage() {
    std::cerr << "Usage: TitanCLI [--input trace.etl | --record new.etl | --service-feed] [--seconds N]\n"
                 " [--archive new.titan | --archive-input trace.titan]\n"
                 " [--symbol-dir DIRECTORY]\n"
                 " [--mode lightweight|balanced|deep|custom] [--stacks] [--pool] [--driver-io]\n"
                 " [--collectors cpu,scheduler,disk,file,network,interrupt,registry,vm] [--buffer-kb N] [--max-buffers N]\n"
                 " [--circular] [--max-mb N] [--reorder-ms N] | --hardware-sources\n"
                 " [--driver-report] [--compare baseline.etl|baseline.titan] [--workload LABEL] [--boot-analysis]\n"
                 " [--user-only] [--provider {GUID}] [--sdk] [--pid N] [--exclude-pid N]\n"
                 " [--process REGEX] [--exclude-process REGEX]\n"
                 " [--stats] [--findings] [--format summary|csv|json|perfetto]\n";
    return 2;
}

bool parse(int argc, wchar_t** argv, Arguments& args) {
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view key = argv[i];
        if (key == L"--user-only") args.trace.system = false;
        else if (key == L"--service-feed") args.trace.service_feed = true;
        else if (key == L"--stacks") args.trace.stack_sampling = true;
        else if (key == L"--pool") args.trace.pool_tracing = true;
        else if (key == L"--driver-io") args.trace.driver_io = true;
        else if (key == L"--driver-report") args.driver_report = true;
        else if (key == L"--boot-analysis") args.boot_analysis = args.driver_report = true;
        else if (key == L"--sdk") args.trace.providers.push_back(titan::instrumentation::provider);
        else if (key == L"--circular") args.trace.circular = true;
        else if (key == L"--stats") args.statistics = true;
        else if (key == L"--findings") args.findings = true;
        else {
            if (++i == argc) return false;
            const std::wstring_view value = argv[i];
            if (key == L"--input") args.trace.input = value;
            else if (key == L"--record") args.trace.recording = value;
            else if (key == L"--archive") args.archive_output = value;
            else if (key == L"--archive-input") args.archive_input = value;
            else if (key == L"--symbol-dir") args.symbol_dir = value;
            else if (key == L"--compare") { args.compare = value; args.driver_report = true; }
            else if (key == L"--workload") { if (value.size() > 1024) return false; args.workload = titan::utf8(value); }
            else if (key == L"--seconds") {
                if (!integer(value, args.seconds) || !args.seconds || args.seconds > 86400) return false;
            } else if (key == L"--pid") {
                if (!integer(value, args.pid) || args.pid == titan::unknown_id) return false;
            } else if (key == L"--exclude-pid") {
                if (!integer(value, args.excluded_pid) || args.excluded_pid == titan::unknown_id) return false;
            } else if (key == L"--process" || key == L"--exclude-process") {
                if (value.empty() || value.size() > 256) return false;
                auto& rules = key == L"--process" ? args.process_rules : args.exclusions;
                if (rules.size() >= 32) return false;
                try {
                    rules.emplace_back(titan::utf8(value), std::regex::ECMAScript | std::regex::icase);
                } catch (const std::regex_error&) {
                    return false;
                }
            } else if (key == L"--max-mb") {
                if (!integer(value, args.trace.max_recording_mb) || !args.trace.max_recording_mb) return false;
            } else if (key == L"--reorder-ms") {
                if (!integer(value, args.trace.reorder_ms) || args.trace.reorder_ms > 10'000) return false;
            } else if (key == L"--buffer-kb") {
                if (!integer(value, args.trace.buffer_kb) || args.trace.buffer_kb < 16 || args.trace.buffer_kb > 256)
                    return false;
            } else if (key == L"--max-buffers") {
                if (!integer(value, args.trace.max_buffers) || args.trace.max_buffers < 8 || args.trace.max_buffers > 1024)
                    return false;
            } else if (key == L"--collectors") {
                auto& collectors = args.trace.custom;
                collectors = {false, false, false, false, false, false, false, false};
                if (value != L"none") {
                    if (value.empty() || value.back() == L',') return false;
                    auto rest = value;
                    while (!rest.empty()) {
                        const auto comma = rest.find(L',');
                        const auto name = rest.substr(0, comma);
                        if (name == L"cpu") collectors.cpu = true;
                        else if (name == L"scheduler") collectors.scheduler = true;
                        else if (name == L"disk") collectors.disk = true;
                        else if (name == L"file") collectors.files = true;
                        else if (name == L"network") collectors.network = true;
                        else if (name == L"interrupt") collectors.interrupts = true;
                        else if (name == L"registry") collectors.registry = true;
                        else if (name == L"vm") collectors.virtual_memory = true;
                        else return false;
                        if (comma == std::wstring_view::npos) break;
                        rest.remove_prefix(comma + 1);
                    }
                }
            } else if (key == L"--provider") {
                GUID id{};
                if (FAILED(CLSIDFromString(argv[i], &id))) return false;
                args.trace.providers.push_back(id);
            } else if (key == L"--mode") {
                using Mode = titan::TraceOptions::Mode;
                if (value == L"lightweight") args.trace.mode = Mode::lightweight;
                else if (value == L"balanced") args.trace.mode = Mode::balanced;
                else if (value == L"deep") args.trace.mode = Mode::deep;
                else if (value == L"custom") args.trace.mode = Mode::custom;
                else return false;
            } else if (key == L"--format") {
                if (value == L"summary") args.format = Format::summary;
                else if (value == L"csv") args.format = Format::csv;
                else if (value == L"json") args.format = Format::json;
                else if (value == L"perfetto") args.format = Format::perfetto;
                else return false;
            } else return false;
        }
    }
    if (!args.symbol_dir.empty() && args.archive_input.empty() && args.trace.input.empty()) return false;
    if (args.boot_analysis && args.trace.input.empty() && args.archive_input.empty()) return false;
    if (args.trace.service_feed && (!args.trace.input.empty() || !args.trace.recording.empty() ||
        !args.archive_input.empty() || !args.archive_output.empty() || args.trace.stack_sampling ||
        args.trace.pool_tracing || args.trace.driver_io || !args.trace.providers.empty())) return false;
    if (args.driver_report && args.format == Format::perfetto) return false;
    return args.archive_input.empty() ||
        (args.trace.input.empty() && args.trace.recording.empty() && args.archive_output.empty());
}

template<class T>
void optional_value(std::optional<T> value, const char* unavailable = "null") {
    if (value) std::cout << *value;
    else std::cout << unavailable;
}

std::optional<double> boot_delay(const titan::TraceStats& trace) {
    if (trace.boot_filetime > 0 && trace.start_filetime >= trace.boot_filetime)
        return (trace.start_filetime - trace.boot_filetime) / 10'000'000.;
    return {};
}

std::optional<double> p99(const titan::DriverLatency& timing) {
    return timing.recent ? std::optional(timing.recent->p99 * 1e6) : std::nullopt;
}

void print_driver_report(const Arguments& args, const titan::DriverReport& report, const titan::TraceStats& trace,
                         const titan::DriverReport* baseline, titan::Symbols* symbols) {
    using titan::DriverUsage;
    const auto status = [](const DriverUsage& d) {
        if (d.lifecycle_uncertain) return "uncertain";
        if (d.active) return "observed mapped";
        if (d.image && d.image->unload_seconds) return "observed unloaded";
        return "unavailable";
    };
    const auto os = trace.os_major ? std::to_string(trace.os_major) + "." + std::to_string(trace.os_minor) +
        "." + std::to_string(trace.os_build) : std::string{};
    const auto sample_share = [&](const DriverUsage& d) -> std::optional<double> {
        if (!d.sampled_window) return {};
        return 100. * d.samples / report.delivered_samples;
    };
    const auto base_match = [&](const DriverUsage& d) -> const DriverUsage* {
        if (!baseline) return nullptr;
        const auto previous = std::ranges::lower_bound(baseline->drivers, d.path, {}, &DriverUsage::path);
        return previous != baseline->drivers.end() && previous->path == d.path ? &*previous : nullptr;
    };
    const auto cpu_delta = [&](const DriverUsage& d) -> std::optional<double> {
        const auto* previous = base_match(d);
        if (report.partial || !baseline || baseline->partial || !previous || !previous->cpu_windows ||
            !d.cpu_windows || !baseline->logical_processors || baseline->logical_processors != report.logical_processors ||
            !report.sampling_interval_100ns || report.sampling_interval_100ns != baseline->sampling_interval_100ns) return {};
        return d.cpu_windows->mean - previous->cpu_windows->mean;
    };
    if (args.format == Format::csv)
        std::cout << "path,status,image_size,pe_stamp,window_s,samples,sample_share_pct,capacity_pct,"
                     "exclusive_cpu_s,inclusive_samples,dpc_count,dpc_p99_us,isr_count,isr_p99_us,irp_dispatch,"
                     "irp_return_p99_us,paged_b,nonpaged_b,pool_allocated_b,pool_freed_b,os,logical_processors,"
                     "sample_interval_100ns,loss_known,events_lost,buffers_lost,partial,workload,baseline_cpu_delta_pp\n";
    else if (args.format == Format::json) {
        std::cout << "{\"schema\":1,\"workload\":" << json(args.workload)
                  << ",\"source\":" << json(args.trace.service_feed ? "LocalSystem feed" :
                      (args.archive_input.empty() ? (args.trace.input.empty() ? "live ETW" : "ETL") : "TITAN archive"))
                  << ",\"osVersion\":" << (os.empty() ? "null" : json(os)) << ",\"logicalProcessors\":";
        optional_value(report.logical_processors ? std::optional(report.logical_processors) :
                       (trace.logical_processors ? std::optional<std::uint64_t>(trace.logical_processors) : std::nullopt));
        std::cout << ",\"sampleInterval100ns\":";
        optional_value(report.sampling_interval_100ns ? std::optional(report.sampling_interval_100ns) : std::nullopt);
        std::cout << ",\"bootAnalysis\":" << (args.boot_analysis ? "true" : "false") << ",\"bootToSessionStartSeconds\":";
        optional_value(boot_delay(trace));
        std::cout << ",\"observedFromSeconds\":" << report.observed_start
                  << ",\"observedThroughSeconds\":" << report.observed_end
                  << ",\"windowSeconds\":" << report.window_seconds
                  << ",\"clockFrequency\":" << trace.clock_frequency
                  << ",\"startFiletime\":" << (trace.start_filetime ? json(std::to_string(trace.start_filetime)) : "null")
                  << ",\"monitoringOverheadPct\":null,\"partial\":" << (report.partial ? "true" : "false")
                  << ",\"eventsLost\":";
        optional_value(trace.loss_known ? std::optional(trace.events_lost) : std::nullopt);
        std::cout << ",\"buffersLost\":";
        optional_value(trace.loss_known ? std::optional(trace.buffers_lost) : std::nullopt);
        std::cout << ",\"unassignedCpuSamples\":" << report.unassigned_samples
                  << ",\"poolRecords\":" << report.pool_records << ",\"poolUnassigned\":" << report.pool_unknown
                  << ",\"unmatchedPoolFrees\":" << report.unmatched_frees << ",\"correlationDrops\":" << report.correlation_drops
                  << ",\"ambiguousStackKeys\":" << report.ambiguous_stack_keys
                  << ",\"unmatchedIrpReturns\":" << report.unmatched_returns
                  << ",\"provenance\":{\"cpu\":\"sampled ETW PerfInfo\",\"interrupts\":\"ETW routine elapsed time\","
                     "\"pool\":\"stack-inferred ETW owner and correlated pool lifetime\","
                     "\"irp\":\"ETW dispatch call to return\"},\"drivers\":[";
    } else {
        std::cout << report.drivers.size() << " kernel image paths observed over "
                  << report.observed_end - report.observed_start << " s. "
                  << report.kernel_samples << " exclusive kernel samples, "
                  << report.unassigned_samples << " samples without module attribution.\n";
        if (args.boot_analysis) {
            std::cout << "ETL header interval from boot to session start (seconds) ";
            optional_value(boot_delay(trace), "unavailable");
            std::cout << '\n';
        }
    }
    bool first = true;
    for (const auto& d : report.drivers) {
        const auto dispatches = d.irp.count ? std::optional(d.irp.count) : std::nullopt;
        const auto pool = [&](std::uint64_t value) { return d.pool.allocations ? std::optional(value) : std::nullopt; };
        const auto count = [](const titan::DriverLatency& m) { return m.count ? std::optional(m.count) : std::nullopt; };
        if (args.format == Format::csv) {
            std::cout << csv(d.path) << ',' << csv(status(d)) << ',';
            optional_value(d.image ? std::optional(d.image->size) : std::nullopt, "");
            std::cout << ',';
            optional_value(d.image && d.image->stamp ? std::optional(d.image->stamp) : std::nullopt, "");
            std::cout << ',' << report.window_seconds << ',';
            optional_value(sample_share(d) ? std::optional(d.samples) : std::nullopt, "");
            std::cout << ','; optional_value(sample_share(d), "");
            std::cout << ','; optional_value(d.current_capacity, "");
            std::cout << ','; optional_value(d.estimated_cpu_seconds, "");
            std::cout << ','; optional_value(d.inclusive_samples ? std::optional(d.inclusive_samples) : std::nullopt, "");
            std::cout << ','; optional_value(count(d.dpc), "");
            std::cout << ','; optional_value(p99(d.dpc), "");
            std::cout << ','; optional_value(count(d.isr), "");
            std::cout << ','; optional_value(p99(d.isr), "");
            std::cout << ','; optional_value(dispatches, "");
            std::cout << ','; optional_value(p99(d.irp), "");
            std::cout << ','; optional_value(pool(d.pool.paged), "");
            std::cout << ','; optional_value(pool(d.pool.nonpaged), "");
            std::cout << ','; optional_value(pool(d.pool.bytes_allocated), "");
            std::cout << ','; optional_value(pool(d.pool.bytes_freed), "");
            std::cout << ',' << csv(os) << ',';
            if (report.logical_processors || trace.logical_processors)
                std::cout << (report.logical_processors ? report.logical_processors : trace.logical_processors);
            std::cout << ',';
            if (report.sampling_interval_100ns) std::cout << report.sampling_interval_100ns;
            std::cout << ',' << trace.loss_known << ',';
            if (trace.loss_known) std::cout << trace.events_lost;
            std::cout << ',';
            if (trace.loss_known) std::cout << trace.buffers_lost;
            std::cout << ',' << report.partial << ',' << csv(args.workload) << ',';
            optional_value(cpu_delta(d), "");
            std::cout << '\n';
        } else if (args.format == Format::json) {
            if (!first) std::cout << ',';
            first = false;
            std::cout << "\n{\"path\":" << json(d.path) << ",\"status\":" << json(status(d)) << ",\"imageSize\":";
            optional_value(d.image ? std::optional(d.image->size) : std::nullopt);
            std::cout << ",\"peStamp\":";
            optional_value(d.image && d.image->stamp ? std::optional(d.image->stamp) : std::nullopt);
            std::cout << ",\"loadSecond\":";
            optional_value(d.image && !d.image->rundown ? std::optional(d.image->first_seconds) : std::nullopt);
            std::cout << ",\"unloadSecond\":"; optional_value(d.image ? d.image->unload_seconds : std::nullopt);
            std::cout << ",\"sessionExclusiveSamples\":";
            optional_value(d.session_samples ? std::optional(d.session_samples) : std::nullopt);
            std::cout << ",\"sampleSharePct\":"; optional_value(sample_share(d));
            std::cout << ",\"capacityPct\":"; optional_value(d.current_capacity);
            std::cout << ",\"capacityCoverageSeconds\":";
            optional_value(d.current_capacity ? std::optional(d.capacity_window_seconds) : std::nullopt);
            std::cout << ",\"exclusiveCpuSeconds\":"; optional_value(d.estimated_cpu_seconds);
            std::cout << ",\"inclusiveSamples\":"; optional_value(d.inclusive_samples ? std::optional(d.inclusive_samples) : std::nullopt);
            std::cout << ",\"windowMeanCpuPct\":"; optional_value(d.cpu_windows ? std::optional(d.cpu_windows->mean) : std::nullopt);
            std::cout << ",\"baselineCpuDeltaPp\":"; optional_value(cpu_delta(d));
            std::cout << ",\"dpcCount\":"; optional_value(count(d.dpc));
            std::cout << ",\"dpcP99Us\":"; optional_value(p99(d.dpc));
            std::cout << ",\"isrCount\":"; optional_value(count(d.isr));
            std::cout << ",\"isrP99Us\":"; optional_value(p99(d.isr));
            std::cout << ",\"irpDispatches\":"; optional_value(dispatches);
            std::cout << ",\"irpReturnP99Us\":"; optional_value(p99(d.irp));
            std::cout << ",\"pagedBytes\":"; optional_value(pool(d.pool.paged));
            std::cout << ",\"nonpagedBytes\":"; optional_value(pool(d.pool.nonpaged));
            std::cout << ",\"poolAllocatedBytes\":"; optional_value(pool(d.pool.bytes_allocated));
            std::cout << ",\"poolFreedBytes\":"; optional_value(pool(d.pool.bytes_freed));
            std::cout << ",\"poolBytesAllocatedPerSecond\":"; optional_value(d.pool.allocated_per_second);
            std::cout << ",\"poolBytesFreedPerSecond\":"; optional_value(d.pool.freed_per_second);
            std::cout << ",\"hardwareSourceSamples\":{";
            bool first_counter = true;
            for (const auto& [source, samples] : d.pmc_sources) {
                if (!first_counter) std::cout << ',';
                first_counter = false;
                std::cout << '"' << source << "\":" << samples;
            }
            std::cout << '}';
            if (const auto* previous = base_match(d); previous && !report.partial && !baseline->partial) {
                const auto difference = [](std::optional<double> current, std::optional<double> old) {
                    return current && old ? std::optional(*current - *old) : std::nullopt;
                };
                std::cout << ",\"baseline\":{\"peStamp\":";
                optional_value(previous->image && previous->image->stamp ? std::optional(previous->image->stamp) : std::nullopt);
                std::cout << ",\"dpcP99UsDelta\":"; optional_value(difference(p99(d.dpc), p99(previous->dpc)));
                std::cout << ",\"isrP99UsDelta\":"; optional_value(difference(p99(d.isr), p99(previous->isr)));
                std::cout << ",\"irpDispatchP99UsDelta\":"; optional_value(difference(p99(d.irp), p99(previous->irp)));
                std::cout << ",\"poolAllocationRateDelta\":"; optional_value(difference(
                    d.pool.allocated_per_second, previous->pool.allocated_per_second));
                std::cout << '}';
            }
            std::cout << ",\"hotspots\":[";
            bool first_hotspot = true;
            for (const auto& hit : d.hotspots) {
                if (!first_hotspot) std::cout << ',';
                first_hotspot = false;
                std::cout << "{\"rva\":" << hit.rva << ",\"stamp\":" << hit.stamp
                          << ",\"exclusive\":" << hit.exclusive << ",\"inclusive\":" << hit.inclusive;
                if (symbols) if (const auto symbol = symbols->resolve(d.path, hit.stamp, hit.size, hit.rva))
                    std::cout << ",\"symbol\":" << json(symbol->name) << ",\"displacement\":" << symbol->displacement
                              << ",\"symbolSource\":" << json(symbol->export_only ? "PE export" : "PDB");
                std::cout << '}';
            }
            std::cout << "]}";
        } else if (d.session_samples || d.dpc.count || d.isr.count || args.boot_analysis) {
            std::cout << d.path << "  " << status(d);
            if (d.session_samples) std::cout << "  " << d.session_samples << " samples";
            if (d.dpc.timed) std::cout << "  DPC " << d.dpc.total * 1000 << " ms";
            if (d.isr.timed) std::cout << "  ISR " << d.isr.total * 1000 << " ms";
            if (args.boot_analysis && d.image && !d.image->rundown)
                std::cout << "  observed load " << d.image->first_seconds << " s";
            if (const auto delta = cpu_delta(d)) std::cout << "  CPU change " << *delta << " pp";
            std::cout << '\n';
        }
    }
    if (args.format == Format::json) std::cout << "\n]}\n";
}

class Presenter {
public:
    explicit Presenter(const Arguments& args) : args_(args) {
        if (!args.symbol_dir.empty()) symbols_ = std::make_unique<titan::Symbols>(args.symbol_dir);
        std::cout << std::setprecision(17);
        if (args_.driver_report) {
            profiler_ = std::make_unique<titan::DriverProfiler>();
            return;
        }
        if (args_.format == Format::csv)
            std::cout << "raw,related_raw,seconds,kind,quality,pid,tid,cpu,opcode,version,event_id,provider,activity,value,module,symbol,symbol_source,name\n";
        if (args_.format == Format::perfetto) std::cout << "{\"traceEvents\":[\n";
        if (args_.format == Format::json) std::cout << "[\n";
    }

    void consume(const titan::Event& e, const titan::TraceStats& trace) {
        const auto observation = correlation_.consume(e);
        if (profiler_) {
            profiler_->consume(e, observation, correlation_.kernel_images(), trace);
            return;
        }
        auto pid = observation.running ? observation.running->process.id : e.pid;
        if (pid == titan::unknown_id && e.tid != titan::unknown_id &&
            (e.kind == titan::Kind::sample || e.kind == titan::Kind::disk_read ||
             e.kind == titan::Kind::disk_write || e.kind == titan::Kind::thread_ready))
            pid = correlation_.process_for_thread(e.tid, e.raw);
        const auto [process_included, process_excluded] = process_selection(e, pid);
        if ((args_.excluded_pid != titan::unknown_id && pid == args_.excluded_pid) ||
            process_excluded ||
            ((args_.pid != titan::unknown_id || !args_.process_rules.empty()) &&
             !(pid != titan::unknown_id && pid == args_.pid) && !process_included)) return;
        ++selected_;
        if (args_.findings) investigate(e, observation);
        if (args_.statistics) {
            if (observation.ready_seconds) ready_.add(*observation.ready_seconds);
            if (observation.instrumented_seconds) instrumented_.add(*observation.instrumented_seconds);
            if (e.kind == titan::Kind::dpc && e.has_duration) dpc_.add(e.duration_seconds);
            if (e.kind == titan::Kind::isr && e.has_duration) isr_.add(e.duration_seconds);
            if (e.kind == titan::Kind::driver && e.has_duration) delivery_.add(e.duration_seconds);
            if (e.kind == titan::Kind::sample) {
                ++samples_;
                if (!observation.module.empty()) {
                    if (module_samples_.size() < 4096 || module_samples_.contains(observation.module))
                        ++module_samples_[observation.module];
                    else ++module_overflow_;
                }
            }
        }
        if (observation.running && observation.running->thread.id != 0) {
            scheduled_ += observation.running->end - observation.running->begin;
            ++intervals_;
        }
        const auto kind = titan::kind_name(e.kind);
        std::optional<titan::Symbol> symbol;
        if (symbols_ && !observation.module.empty()) {
            ++symbol_attempts_;
            symbol = symbols_->resolve(observation.module, observation.module_stamp,
                observation.module_size, observation.module_rva);
            if (symbol) ++symbol_resolved_;
        }
        if (args_.format == Format::csv) {
            std::cout << e.raw << ',';
            if (e.related_raw) std::cout << e.related_raw;
            std::cout << ',' << e.seconds << ',' << csv(kind) << ',' << titan::record_quality(e) << ','
                      << optional_id(e.pid, "") << ','
                      << optional_id(e.tid, "") << ',' << optional_id(e.cpu, "") << ',' << unsigned(e.opcode) << ','
                      << unsigned(e.version) << ',' << e.id << ',' << guid(e.provider) << ',' << guid(e.activity) << ',';
            if (e.has_value) std::cout << e.value;
            std::cout << ',' << csv(observation.module) << ',' << csv(symbol ? symbol->name : "") << ','
                      << (symbol ? (symbol->export_only ? "PE export" : "PDB") : "") << ',' << csv(e.name) << '\n';
        } else if (args_.format == Format::json) {
            if (!first_) std::cout << ",\n";
            first_ = false;
            std::cout << "{\"raw\":\"" << e.raw << "\",\"seconds\":" << e.seconds << ",\"kind\":" << json(kind)
                      << ",\"quality\":" << json(titan::record_quality(e))
                      << ",\"pid\":" << optional_id(e.pid, "null") << ",\"tid\":" << optional_id(e.tid, "null")
                      << ",\"cpu\":" << optional_id(e.cpu, "null") << ",\"opcode\":" << unsigned(e.opcode)
                      << ",\"version\":" << unsigned(e.version) << ",\"eventId\":" << e.id
                      << ",\"provider\":" << json(guid(e.provider)) << ",\"activity\":" << json(guid(e.activity))
                      << ",\"relatedRaw\":" << (e.related_raw ? json(std::to_string(e.related_raw)) : "null")
                      << ",\"name\":" << json(e.name) << ",\"module\":" << json(observation.module)
                      << ",\"value\":" << (e.has_value ? std::to_string(e.value) : "null")
                      << ",\"durationSeconds\":";
            if (e.has_duration) std::cout << e.duration_seconds;
            else std::cout << "null";
            std::cout << ",\"instrumentedWallSeconds\":";
            if (observation.instrumented_seconds) std::cout << *observation.instrumented_seconds;
            else std::cout << "null";
            if (e.kind == titan::Kind::driver) {
                std::cout << ",\"driverSequence\":\"" << e.source_sequence
                          << "\",\"driverFlags\":" << e.source_flags << ",\"driverStatus\":" << e.source_status
                          << ",\"cpuGroup\":" << e.cpu_group << ",\"groupCpu\":" << e.cpu_number;
            }
            if (symbol) {
                std::cout << ",\"symbol\":" << json(symbol->name) << ",\"symbolDisplacement\":"
                          << symbol->displacement << ",\"symbolSource\":"
                          << json(symbol->export_only ? "PE export" : "PDB");
            }
            std::cout << "}";
        } else if (args_.format == Format::perfetto) {
            if (!first_) std::cout << ",\n";
            first_ = false;
            if (const auto& interval = observation.running) {
                std::cout << "{\"ph\":\"X\",\"name\":\"Running (reconstructed)\",\"pid\":"
                          << (interval->process.id == titan::unknown_id ? 0 : interval->process.id)
                          << ",\"tid\":" << interval->thread.id << ",\"ts\":" << interval->begin * 1e6
                          << ",\"dur\":" << (interval->end - interval->begin) * 1e6
                          << ",\"args\":{\"cpu\":" << interval->cpu << "}}";
            } else if (observation.instrumented_seconds) {
                const auto duration = *observation.instrumented_seconds;
                std::cout << "{\"ph\":\"X\",\"name\":" << json(e.name)
                          << ",\"pid\":" << (e.pid == titan::unknown_id ? 0 : e.pid)
                          << ",\"tid\":" << (e.tid == titan::unknown_id ? 0 : e.tid)
                          << ",\"ts\":" << (e.seconds - duration) * 1e6 << ",\"dur\":" << duration * 1e6 << "}";
            } else {
                std::cout << "{\"ph\":\"i\",\"s\":\"g\",\"name\":" << json(kind)
                          << ",\"pid\":" << (e.pid == titan::unknown_id ? 0 : e.pid)
                          << ",\"tid\":" << (e.tid == titan::unknown_id ? 0 : e.tid)
                          << ",\"ts\":" << e.seconds * 1e6 << ",\"args\":{\"name\":" << json(e.name) << "}}";
            }
        }
        if (!std::cout) throw std::ios_base::failure("export failed");
    }

    void finish(const titan::TraceStats& s, const titan::DriverReport* baseline) {
        if (profiler_) {
            profiler_->finish(correlation_.kernel_images());
            print_driver_report(args_, profiler_->report(s), s, baseline, symbols_.get());
            return;
        }
        if (args_.format == Format::perfetto) std::cout << "\n]}\n";
        if (args_.format == Format::json) std::cout << "\n]\n";
        std::cerr << "events=" << s.events << " selected=" << selected_ << " malformed=" << s.malformed
                  << " clock=" << s.clock_type << " frequency=" << s.clock_frequency << " origin=" << s.origin
                  << " out_of_order=" << s.out_of_order << " gaps=" << correlation_.gaps();
        if (s.loss_known) std::cerr << " events_lost=" << s.events_lost << " buffers_lost=" << s.buffers_lost;
        else std::cerr << " events_lost=unavailable buffers_lost=unavailable";
        if (s.partial_recording) std::cerr << " archive=partial";
        if (s.retention_evicted) std::cerr << " retention_evicted=" << s.retention_evicted;
        if (s.reorder_forced) std::cerr << " reorder_forced=" << s.reorder_forced;
        if (s.late_delivered) std::cerr << " late_delivered=" << s.late_delivered;
        if (symbols_) std::cerr << " symbols_resolved=" << symbol_resolved_ << " symbol_attempts=" << symbol_attempts_;
        if (findings_ > 50) std::cerr << " additional_findings=" << findings_ - 50;
        if (intervals_) std::cerr << " reconstructed_scheduled_seconds=" << scheduled_
                                  << " intervals=" << intervals_;
        std::cerr << '\n';
        if (args_.statistics) {
            ready_.print("RECONSTRUCTED ready delay");
            instrumented_.print("DIRECTLY MEASURED instrumented wall duration");
            dpc_.print("DIRECTLY MEASURED DPC elapsed duration");
            isr_.print("DIRECTLY MEASURED ISR elapsed duration");
            delivery_.print("DIRECTLY MEASURED callback to ETW delivery");
            print_samples();
        }
    }

private:
    void investigate(const titan::Event& e, const titan::Observation& observed) {
        using titan::Kind;
        const char* rule = nullptr;
        double duration = 0;
        if (e.kind == Kind::loss) rule = "ETW loss marker";
        else if (observed.gap) rule = "Scheduler or correlation discontinuity";
        else if (observed.ready_seconds && *observed.ready_seconds >= .005) {
            rule = "Ready delay at or above 5 ms";
            duration = *observed.ready_seconds;
        } else if ((e.kind == Kind::dpc || e.kind == Kind::isr) && e.has_duration && e.duration_seconds >= .0001) {
            rule = "DPC or ISR elapsed duration at or above 100 us";
            duration = e.duration_seconds;
        } else if (observed.instrumented_seconds && *observed.instrumented_seconds >= .1) {
            rule = "Instrumented elapsed duration at or above 100 ms";
            duration = *observed.instrumented_seconds;
        }
        if (!rule || ++findings_ > 50) return;
        std::cerr << "Finding " << rule << " raw=" << e.raw << " provider=" << guid(e.provider)
                  << " eventId=" << e.id << " opcode=" << unsigned(e.opcode);
        if (duration) std::cerr << " seconds=" << duration;
        std::cerr << '\n';
    }

    struct Series {
        std::vector<double> seconds;
        std::uint64_t total{};

        void add(double value) {
            ++total;
            if (seconds.size() < 100'000) seconds.push_back(value);
        }

        void print(const char* label) const {
            if (const auto distribution = titan::distribution(seconds)) {
                const auto& d = *distribution;
                std::cerr << label << " seconds n=" << seconds.size() << " observed=" << total
                          << (seconds.size() < total ? " partial prefix" : "")
                          << " exact nearest-rank min=" << d.minimum << " max=" << d.maximum
                          << " mean=" << d.mean << " pop_stddev=" << d.population_stddev
                          << " p50=" << d.p50 << " p75=" << d.p75 << " p90=" << d.p90
                          << " p95=" << d.p95 << " p99=" << d.p99 << " p99.9=" << d.p999 << '\n';
            }
        }
    };

    void print_samples() const {
        if (!samples_) return;
        std::vector<std::pair<std::uint64_t, std::string_view>> ranked;
        std::uint64_t known = module_overflow_;
        for (const auto& [module, count] : module_samples_) {
            ranked.emplace_back(count, module);
            known += count;
        }
        std::ranges::sort(ranked, std::greater<>{});
        std::cerr << "SAMPLED leaf instruction module total=" << samples_
                  << " attributed=" << known << " unknown=" << samples_ - known << '\n';
        for (std::size_t i = 0; i < (std::min)(ranked.size(), std::size_t{20}); ++i)
            std::cerr << ranked[i].first << ' ' << json(ranked[i].second) << '\n';
    }

    struct Selection {
        std::int64_t raw{};
        bool include{}, exclude{};
    };

    std::pair<bool, bool> process_selection(const titan::Event& event, std::uint32_t pid) {
        if (args_.process_rules.empty() && args_.exclusions.empty()) return {};
        if (event.kind == titan::Kind::loss) selected_processes_.clear();
        if (event.kind == titan::Kind::process_start && pid != titan::unknown_id &&
            (!event.rundown || !selected_processes_.contains(pid))) {
            const auto limited = event.name.substr(0, 256);
            const auto matches = [&](const auto& rules) {
                return !limited.empty() && std::ranges::any_of(rules, [&](const auto& pattern) {
                    return std::regex_search(limited, pattern);
                });
            };
            if (selected_processes_.size() == 65536 && !selected_processes_.contains(pid))
                selected_processes_.clear();
            selected_processes_[pid] = Selection{event.raw, matches(args_.process_rules), matches(args_.exclusions)};
        }
        const auto match = selected_processes_.find(pid);
        if (match == selected_processes_.end() || event.raw < match->second.raw) return {};
        const auto result = std::pair{match->second.include, match->second.exclude};
        if (event.kind == titan::Kind::process_end) selected_processes_.erase(match);
        return result;
    }

    static std::string optional_id(std::uint32_t id, const char* missing) {
        return id == titan::unknown_id ? missing : std::to_string(id);
    }
    const Arguments& args_;
    titan::Correlation correlation_;
    std::unique_ptr<titan::DriverProfiler> profiler_;
    std::unique_ptr<titan::Symbols> symbols_;
    std::uint64_t symbol_attempts_{}, symbol_resolved_{};
    std::uint64_t findings_{};
    std::unordered_map<std::uint32_t, Selection> selected_processes_;
    std::unordered_map<std::string, std::uint64_t> module_samples_;
    Series ready_, instrumented_, dpc_, isr_, delivery_;
    std::uint64_t samples_{}, module_overflow_{};
    std::uint64_t selected_{}, intervals_{};
    double scheduled_{};
    bool first_{true};
};
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--hardware-sources") {
        std::vector<titan::HardwareSource> sources;
        if (const auto status = titan::query_hardware_sources(sources)) {
            std::cerr << "Hardware profile source discovery returned Windows status " << status << '\n';
            return 1;
        }
        if (sources.empty()) std::cout << "No hardware profile sources reported by Windows.\n";
        for (const auto& source : sources)
            std::cout << source.id << '\t' << source.name << '\t' << source.minimum_interval
                      << '\t' << source.maximum_interval << '\n';
        return 0;
    }
    Arguments args;
    if (!parse(argc, argv, args)) return usage();
    SetConsoleCtrlHandler(console, TRUE);
    std::jthread timer;
    if (args.trace.input.empty() && args.archive_input.empty()) {
        timer = std::jthread([&](std::stop_token token) {
            std::mutex mutex;
            std::unique_lock lock(mutex);
            std::condition_variable_any signal;
            signal.wait_for(lock, token, std::chrono::seconds(args.seconds), [] { return false; });
            if (!token.stop_requested()) stop_source.request_stop();
        });
    }
    titan::TraceStats stats;
    DWORD status = ERROR_SUCCESS;
    try {
        std::unique_ptr<titan::ArchiveWriter> archive;
        if (!args.archive_output.empty()) {
            archive = std::make_unique<titan::ArchiveWriter>(args.archive_output,
                std::uint64_t{args.trace.max_recording_mb} * 1024 * 1024, args.trace.circular);
        }
        Presenter view(args);
        std::exception_ptr failure;
        const auto sink = [&](const titan::Event& event) {
            try {
                if (archive) archive->append(event);
                view.consume(event, stats);
            } catch (...) {
                failure = std::current_exception();
                throw;
            }
        };
        if (args.trace.service_feed) {
            status = titan::live::consume(sink, stop_source.get_token(), stats);
        } else if (!args.archive_input.empty()) {
            stats = titan::replay_archive(args.archive_input, sink, stop_source.get_token(), -INFINITY, INFINITY, &stats);
        } else {
            status = titan::run_trace(args.trace, sink, stop_source.get_token(), stats);
        }
        if (failure) std::rethrow_exception(failure);
        if (archive && status == ERROR_SUCCESS && (args.trace.input.empty() || !stop_source.stop_requested()))
            archive->finish(stats);
        std::optional<titan::DriverReport> baseline;
        if (!args.compare.empty() && status == ERROR_SUCCESS) {
            titan::Correlation correlation;
            titan::DriverProfiler profile;
            titan::TraceStats evidence;
            const auto collect = [&](const titan::Event& e) {
                const auto observation = correlation.consume(e);
                profile.consume(e, observation, correlation.kernel_images(), evidence);
            };
            const auto extension = std::filesystem::path(args.compare).extension().wstring();
            if (CompareStringOrdinal(extension.c_str(), -1, L".titan", -1, TRUE) == CSTR_EQUAL)
                evidence = titan::replay_archive(args.compare, collect, stop_source.get_token(), -INFINITY, INFINITY, &evidence);
            else {
                titan::TraceOptions options;
                options.input = args.compare;
                const auto error = titan::run_trace(options, collect, stop_source.get_token(), evidence);
                if (error != ERROR_SUCCESS) throw std::runtime_error("Baseline ETL could not be read, Windows status " + std::to_string(error));
            }
            profile.finish(correlation.kernel_images());
            baseline = profile.report(evidence);
        }
        view.finish(stats, baseline ? &*baseline : nullptr);
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        status = ERROR_GEN_FAILURE;
    }
    SetConsoleCtrlHandler(console, FALSE);
    if (status != ERROR_SUCCESS) std::cerr << "Trace failed, Windows status " << status << '\n';
    return status == ERROR_SUCCESS && std::cout ? 0 : 1;
}

