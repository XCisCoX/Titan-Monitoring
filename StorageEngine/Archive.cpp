#include "StorageEngine/Archive.hpp"
#include "StorageEngine/WinSqlite.hpp"
#include <zstd.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>

namespace titan {
namespace {
constexpr int schema_id = 1414091841;
constexpr int schema_version = 5;
constexpr std::size_t maximum_block = 2u * 1024u * 1024u;
constexpr std::size_t target_block = 512u * 1024u;
constexpr std::size_t max_name = 128u * 1024u, max_frames = 256;
constexpr std::uint8_t known_flags = 7;

template<class T>
void encode_one(std::vector<unsigned char>& output, const T& value) {
    const auto* start = reinterpret_cast<const unsigned char*>(&value);
    output.insert(output.end(), start, start + sizeof(T));
}

template<class T>
bool take(std::span<const unsigned char>& input, T& result) {
    if (input.size() < sizeof(result)) return false;
    std::memcpy(&result, input.data(), sizeof(result));
    input = input.subspan(sizeof(result));
    return true;
}

void encode(std::vector<unsigned char>& output, const Event& event) {
    static_assert(std::endian::native == std::endian::little && sizeof(GUID) == 16);
    if (event.name.size() > max_name || event.frames.size() > max_frames)
        throw std::runtime_error("Event exceeds archive record limits");
    const auto kind = static_cast<std::uint8_t>(event.kind);
    const auto flags = static_cast<std::uint8_t>(event.rundown | (event.has_value << 1) | (event.has_duration << 2));
    encode_one(output, kind);
    encode_one(output, flags);
    encode_one(output, event.opcode);
    encode_one(output, event.version);
    encode_one(output, event.wait_reason);
    encode_one(output, event.thread_state);
    encode_one(output, event.id);
    encode_one(output, event.raw);
    encode_one(output, event.related_raw);
    encode_one(output, event.source_sequence);
    encode_one(output, event.source_flags);
    encode_one(output, event.image_stamp);
    encode_one(output, event.source_status);
    encode_one(output, event.cpu_group);
    encode_one(output, event.cpu_number);
    encode_one(output, event.seconds);
    encode_one(output, event.duration_seconds);
    encode_one(output, event.pid);
    encode_one(output, event.tid);
    encode_one(output, event.cpu);
    encode_one(output, event.peer);
    encode_one(output, event.value);
    encode_one(output, event.address);
    encode_one(output, event.provider);
    encode_one(output, event.activity);
    encode_one(output, static_cast<std::uint32_t>(event.name.size()));
    encode_one(output, static_cast<std::uint16_t>(event.frames.size()));
    output.insert(output.end(), event.name.begin(), event.name.end());
    for (auto frame : event.frames) encode_one(output, frame);
}

bool decode(std::span<const unsigned char>& input, Event& event) {
    std::uint8_t kind{}, flags{};
    std::uint32_t name_length{};
    std::uint16_t frame_count{};
    if (!take(input, kind) || kind > static_cast<unsigned>(Kind::pmc_sample) ||
        !take(input, flags) || (flags & ~known_flags) ||
        !take(input, event.opcode) || !take(input, event.version) ||
        !take(input, event.wait_reason) || !take(input, event.thread_state) ||
        !take(input, event.id) || !take(input, event.raw) || !take(input, event.related_raw) ||
        !take(input, event.source_sequence) || !take(input, event.source_flags) || !take(input, event.image_stamp) ||
        !take(input, event.source_status) || !take(input, event.cpu_group) || !take(input, event.cpu_number) ||
        !take(input, event.seconds) || !std::isfinite(event.seconds) ||
        !take(input, event.duration_seconds) || !std::isfinite(event.duration_seconds) ||
        !take(input, event.pid) || !take(input, event.tid) || !take(input, event.cpu) || !take(input, event.peer) ||
        !take(input, event.value) || !take(input, event.address) || !take(input, event.provider) ||
        !take(input, event.activity) || !take(input, name_length) || name_length > max_name ||
        !take(input, frame_count) || frame_count > max_frames ||
        input.size() < name_length + frame_count * sizeof(std::uint64_t)) return false;
    event.kind = static_cast<Kind>(kind);
    event.rundown = (flags & 1) != 0;
    event.has_value = (flags & 2) != 0;
    event.has_duration = (flags & 4) != 0;
    event.name.assign(reinterpret_cast<const char*>(input.data()), name_length);
    input = input.subspan(name_length);
    event.frames.resize(frame_count);
    for (auto& frame : event.frames) if (!take(input, frame)) return false;
    return true;
}

std::wstring reserve(const std::wstring& new_file, std::uint64_t budget) {
    if (budget < maximum_block) throw std::invalid_argument("Archive budget must be at least 2 MiB");
#ifdef _WIN32
    const auto file = CreateFileW(new_file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Cannot create new archive, Windows status " + std::to_string(GetLastError()));
    CloseHandle(file);
#else
    const auto path = utf8(new_file);
    const int file = ::open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (file < 0)
        throw std::runtime_error(std::string("Cannot create new archive: ") + std::strerror(errno));
    ::close(file);
#endif
    return new_file;
}

std::int64_t scalar(sqlite::Connection& db, const char* sql) {
    sqlite::Query query(db, sql);
    if (!query.next()) throw std::runtime_error("Missing archive metadata");
    return query.integer(0);
}
}

class ArchiveWriter::Impl {
public:
    Impl(const std::wstring& path, std::uint64_t limit, bool wrap)
        : db(reserve(path, limit), sqlite::read_write), budget(limit), circular(wrap) {
        db.sql("PRAGMA journal_mode=DELETE; PRAGMA synchronous=FULL; PRAGMA trusted_schema=OFF;");
        const auto header = "PRAGMA application_id=" + std::to_string(schema_id) +
                            "; PRAGMA user_version=" + std::to_string(schema_version) + ";";
        db.sql(header.c_str());
        db.sql("BEGIN IMMEDIATE;"
               "CREATE TABLE chunks(id INTEGER PRIMARY KEY, first REAL NOT NULL, last REAL NOT NULL,"
               "count INTEGER NOT NULL, raw INTEGER NOT NULL, payload BLOB NOT NULL);"
               "CREATE INDEX chunk_time ON chunks(first,last);"
               "CREATE TABLE trace(id INTEGER PRIMARY KEY CHECK(id=1), complete INTEGER NOT NULL,"
               "malformed INTEGER, eventsLost INTEGER, buffersLost INTEGER, ordered INTEGER,"
               "freq INTEGER, origin INTEGER, clock INTEGER, lossKnown INTEGER, evicted INTEGER NOT NULL,"
               "forced INTEGER, late INTEGER, osMajor INTEGER, osMinor INTEGER, osBuild INTEGER,"
               "processors INTEGER, bootTime INTEGER, startTime INTEGER);"
               "INSERT INTO trace(id,complete,evicted) VALUES(1,0,0); COMMIT;");
        staging.reserve(target_block + max_name + max_frames * sizeof(std::uint64_t) + 128);
        compression.reset(ZSTD_createCCtx());
        if (!compression || ZSTD_isError(ZSTD_CCtx_setParameter(compression.get(), ZSTD_c_compressionLevel, 1)) ||
            ZSTD_isError(ZSTD_CCtx_setParameter(compression.get(), ZSTD_c_checksumFlag, 1)))
            throw std::runtime_error("Cannot initialize Zstandard");
    }

    void append(const Event& event) {
        if (!std::isfinite(event.seconds)) throw std::runtime_error("Invalid archive event time");
        if (!count) first = last = event.seconds;
        first = (std::min)(first, event.seconds);
        last = (std::max)(last, event.seconds);
        encode(staging, event);
        if (++count == 4096 || staging.size() >= target_block) flush();
    }

    void flush() {
        if (!count) return;
        packed.resize(ZSTD_compressBound(staging.size()));
        const auto written = ZSTD_compress2(compression.get(), packed.data(), packed.size(),
                                             staging.data(), staging.size());
        if (ZSTD_isError(written) || written > budget)
            throw std::runtime_error("Archive compression or chunk budget failure");
        if (!circular && written > budget - retained)
            throw std::runtime_error("Archive compressed budget reached");

        std::uint64_t new_retained = retained, new_evicted = evicted;
        db.sql("BEGIN IMMEDIATE;");
        try {
            while (written > budget - new_retained) {
                std::int64_t id;
                {
                    sqlite::Query oldest(db, "SELECT id,length(payload),count FROM chunks ORDER BY id LIMIT 1");
                    if (!oldest.next()) throw std::runtime_error("Archive retention state invalid");
                    id = oldest.integer(0);
                    new_retained -= static_cast<std::uint64_t>(oldest.integer(1));
                    new_evicted += static_cast<std::uint64_t>(oldest.integer(2));
                }
                sqlite::Query remove(db, "DELETE FROM chunks WHERE id=?");
                remove.bind_integer(1, id);
                remove.next();
            }
            {
                sqlite::Query insert(db, "INSERT INTO chunks(first,last,count,raw,payload) VALUES(?,?,?,?,?)");
                insert.bind_real(1, first);
                insert.bind_real(2, last);
                insert.bind_integer(3, count);
                insert.bind_integer(4, static_cast<std::int64_t>(staging.size()));
                insert.bind_blob(5, packed.data(), static_cast<int>(written));
                insert.next();
            }
            {
                sqlite::Query update(db, "UPDATE trace SET evicted=? WHERE id=1");
                update.bind_integer(1, static_cast<std::int64_t>(new_evicted));
                update.next();
            }
            db.sql("COMMIT;");
        } catch (...) {
            db.api.exec(db.db, "ROLLBACK;", nullptr, nullptr, nullptr);
            throw;
        }
        retained = new_retained + written;
        evicted = new_evicted;
        staging.clear();
        count = 0;
    }

    sqlite::Connection db;
    std::uint64_t budget, retained{}, evicted{};
    bool circular;
    std::vector<unsigned char> staging, packed;
    unsigned count{};
    double first{}, last{};
    struct FreeCompression {
        void operator()(ZSTD_CCtx* value) const noexcept { ZSTD_freeCCtx(value); }
    };
    std::unique_ptr<ZSTD_CCtx, FreeCompression> compression;
};

ArchiveWriter::ArchiveWriter(const std::wstring& file, std::uint64_t budget, bool circular)
    : impl_(std::make_unique<Impl>(file, budget, circular)) {}
ArchiveWriter::~ArchiveWriter() = default;

void ArchiveWriter::append(const Event& event) { impl_->append(event); }

void ArchiveWriter::finish(const TraceStats& stats, bool complete) {
    impl_->flush();
    sqlite::Query query(impl_->db, "UPDATE trace SET complete=?,malformed=?,eventsLost=?,buffersLost=?,"
        "ordered=?,freq=?,origin=?,clock=?,lossKnown=?,forced=?,late=?,osMajor=?,osMinor=?,osBuild=?,"
        "processors=?,bootTime=?,startTime=? WHERE id=1");
    query.bind_integer(1, complete);
    query.bind_integer(2, static_cast<std::int64_t>(stats.malformed));
    query.bind_integer(3, static_cast<std::int64_t>(stats.events_lost));
    query.bind_integer(4, static_cast<std::int64_t>(stats.buffers_lost));
    query.bind_integer(5, static_cast<std::int64_t>(stats.out_of_order));
    query.bind_integer(6, stats.clock_frequency);
    query.bind_integer(7, stats.origin);
    query.bind_integer(8, stats.clock_type);
    query.bind_integer(9, stats.loss_known);
    query.bind_integer(10, static_cast<std::int64_t>(stats.reorder_forced));
    query.bind_integer(11, static_cast<std::int64_t>(stats.late_delivered));
    query.bind_integer(12, stats.os_major);
    query.bind_integer(13, stats.os_minor);
    query.bind_integer(14, stats.os_build);
    query.bind_integer(15, stats.logical_processors);
    query.bind_integer(16, stats.boot_filetime);
    query.bind_integer(17, stats.start_filetime);
    query.next();
}

void ArchiveWriter::attach_file(const std::string& name, const std::wstring& path) {
    if (name.empty() || name.size() > 255 || name == "." || name == ".." ||
        name.find_first_of("/\\:") != std::string::npos)
        throw std::invalid_argument("Invalid attachment name");
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read packet log attachment");
    impl_->db.sql("CREATE TABLE IF NOT EXISTS attachments(name BLOB NOT NULL,part INTEGER NOT NULL,"
                  "raw INTEGER NOT NULL,payload BLOB NOT NULL,PRIMARY KEY(name,part));");
    std::vector<char> raw(target_block);
    std::vector<unsigned char> packed(ZSTD_compressBound(raw.size()));
    std::int64_t part{};
    impl_->db.sql("BEGIN IMMEDIATE;");
    try {
        do {
            input.read(raw.data(), static_cast<std::streamsize>(raw.size()));
            const auto bytes = static_cast<std::size_t>(input.gcount());
            if (input.bad() || (input.fail() && !input.eof())) throw std::runtime_error("Cannot read packet log");
            const auto size = ZSTD_compress(packed.data(), packed.size(), raw.data(), bytes, 1);
            if (ZSTD_isError(size)) throw std::runtime_error("Cannot compress packet log");
            sqlite::Query row(impl_->db, "INSERT INTO attachments VALUES(?,?,?,?)");
            row.bind_blob(1, name.data(), static_cast<int>(name.size()));
            row.bind_integer(2, part++);
            row.bind_integer(3, static_cast<std::int64_t>(bytes));
            row.bind_blob(4, packed.data(), static_cast<int>(size));
            row.next();
        } while (!input.eof());
        impl_->db.sql("COMMIT;");
    } catch (...) { impl_->db.sql("ROLLBACK;"); throw; }
}

std::vector<std::string> archive_attachments(const std::wstring& path) {
    sqlite::Connection db(path, sqlite::read_only);
    if (scalar(db, "PRAGMA application_id;") != schema_id) throw std::runtime_error("Invalid TITAN archive");
    sqlite::Query table(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name='attachments'");
    if (!table.next()) return {};
    std::vector<std::string> result;
    sqlite::Query rows(db, "SELECT DISTINCT name FROM attachments ORDER BY name");
    while (rows.next()) {
        const auto size = db.api.bytes(rows.query, 0);
        if (size <= 0 || size > 255) throw std::runtime_error("Invalid attachment name");
        result.emplace_back(static_cast<const char*>(db.api.blob(rows.query, 0)), size);
    }
    return result;
}

void extract_archive_attachment(const std::wstring& path, const std::string& name,
                                const std::wstring& new_file) {
    sqlite::Connection db(path, sqlite::read_only);
    if (scalar(db, "PRAGMA application_id;") != schema_id) throw std::runtime_error("Invalid TITAN archive");
    sqlite::Query rows(db, "SELECT part,raw,payload FROM attachments WHERE name=? ORDER BY part");
    rows.bind_blob(1, name.data(), static_cast<int>(name.size()));
    if (!rows.next()) throw std::runtime_error("Attachment not found");
    reserve(new_file, maximum_block);
    try {
        std::ofstream output(std::filesystem::path(new_file), std::ios::binary);
        if (!output) throw std::runtime_error("Cannot open attachment destination");
        std::int64_t part{};
        do {
            const auto raw = rows.integer(1);
            const auto size = db.api.bytes(rows.query, 2);
            if (rows.integer(0) != part++ || raw < 0 || raw > static_cast<std::int64_t>(target_block) ||
                size <= 0 || size > static_cast<int>(ZSTD_compressBound(target_block)))
                throw std::runtime_error("Invalid attachment block");
            std::vector<char> bytes(static_cast<std::size_t>(raw));
            const auto decoded = ZSTD_decompress(bytes.data(), bytes.size(), db.api.blob(rows.query, 2), size);
            if (ZSTD_isError(decoded) || decoded != bytes.size()) throw std::runtime_error("Corrupt attachment block");
            output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            if (!output) throw std::runtime_error("Cannot write attachment");
        } while (rows.next());
        output.close();
        if (!output) throw std::runtime_error("Cannot finish attachment");
    } catch (...) {
        std::error_code error;
        std::filesystem::remove(std::filesystem::path(new_file), error);
        throw;
    }
}

TraceStats replay_archive(const std::wstring& path, const std::function<void(const Event&)>& sink,
                          std::stop_token token, double from, double to, TraceStats* progress) {
    if (std::isnan(from) || std::isnan(to) || from > to) throw std::invalid_argument("Invalid archive time range");
    sqlite::Connection db(path, sqlite::read_only);
    db.sql("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; BEGIN;");
    const auto version = scalar(db, "PRAGMA user_version;");
    if (scalar(db, "PRAGMA application_id;") != schema_id || (version != 4 && version != schema_version))
        throw std::runtime_error("Unsupported TITAN archive schema");
    TraceStats result;
    {
        sqlite::Query meta(db, "SELECT complete,malformed,eventsLost,buffersLost,ordered,"
                               "freq,origin,clock,lossKnown,evicted,forced,late FROM trace WHERE id=1");
        if (!meta.next()) throw std::runtime_error("Missing archive metadata");
        result.partial_recording = meta.integer(0) == 0;
        result.malformed = static_cast<std::uint64_t>(meta.integer(1));
        result.events_lost = static_cast<std::uint64_t>(meta.integer(2));
        result.buffers_lost = static_cast<std::uint64_t>(meta.integer(3));
        result.out_of_order = static_cast<std::uint64_t>(meta.integer(4));
        result.clock_frequency = meta.integer(5);
        result.origin = meta.integer(6);
        result.clock_type = static_cast<unsigned>(meta.integer(7));
        result.loss_known = !result.partial_recording && meta.integer(8) != 0;
        result.retention_evicted = static_cast<std::uint64_t>(meta.integer(9));
        result.reorder_forced = static_cast<std::uint64_t>(meta.integer(10));
        result.late_delivered = static_cast<std::uint64_t>(meta.integer(11));
    }
    if (version == schema_version) {
        sqlite::Query meta(db, "SELECT osMajor,osMinor,osBuild,processors,bootTime,startTime FROM trace WHERE id=1");
        if (!meta.next()) throw std::runtime_error("Missing trace system metadata");
        result.os_major = static_cast<std::uint32_t>(meta.integer(0));
        result.os_minor = static_cast<std::uint32_t>(meta.integer(1));
        result.os_build = static_cast<std::uint32_t>(meta.integer(2));
        result.logical_processors = static_cast<std::uint32_t>(meta.integer(3));
        result.boot_filetime = meta.integer(4);
        result.start_filetime = meta.integer(5);
    }
    if (progress) *progress = result;
    sqlite::Query chunks(db, "SELECT count,raw,payload FROM chunks WHERE first<=? AND last>=? ORDER BY id");
    chunks.bind_real(1, to);
    chunks.bind_real(2, from);
    std::vector<unsigned char> data;
    while (!token.stop_requested() && chunks.next()) {
        const auto n = chunks.integer(0);
        const auto length = chunks.integer(1);
        const auto* blob = db.api.blob(chunks.query, 2);
        const auto bytes = db.api.bytes(chunks.query, 2);
        if (n <= 0 || n > 4096 || length <= 0 || length > maximum_block ||
            bytes <= 0 || bytes > ZSTD_compressBound(maximum_block) || !blob)
            throw std::runtime_error("Archive chunk metadata outside bounds");
        data.resize(static_cast<std::size_t>(length));
        const auto decoded = ZSTD_decompress(data.data(), data.size(), blob, static_cast<std::size_t>(bytes));
        if (ZSTD_isError(decoded) || decoded != data.size()) throw std::runtime_error("Corrupt archive chunk");
        std::span<const unsigned char> input(data);
        for (auto i = std::int64_t{}; i < n; ++i) {
            if (token.stop_requested()) return result;
            Event event;
            if (!decode(input, event)) throw std::runtime_error("Invalid record inside archive chunk");
            if (event.seconds >= from && event.seconds <= to) {
                sink(event);
                ++result.events;
            }
        }
        if (!input.empty()) throw std::runtime_error("Unexpected trailing archive bytes");
    }
    return result;
}
}

