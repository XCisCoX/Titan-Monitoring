#pragma once
#include "Shared/Utf.hpp"
#include <cstdint>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace titan {
namespace sqlite {
struct Db;
struct Statement;
using Destruct = void (*)(void*);
constexpr int ok = 0, row = 100, done = 101;
constexpr int read_only = 1, read_write = 2;

class Api {
public:
    Api() {
#ifdef _WIN32
        library_ = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library_) throw std::runtime_error("Windows system SQLite is unavailable");
#else
        library_ = dlopen("libsqlite3.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!library_) library_ = dlopen("libsqlite3.so", RTLD_NOW | RTLD_LOCAL);
        if (!library_) throw std::runtime_error("System SQLite is unavailable");
#endif
        try {
            load(open, "sqlite3_open_v2");
            load(close, "sqlite3_close");
            load(exec, "sqlite3_exec");
            load(prepare, "sqlite3_prepare_v2");
            load(finalize, "sqlite3_finalize");
            load(step, "sqlite3_step");
            load(integer, "sqlite3_column_int64");
            load(bytes, "sqlite3_column_bytes");
            load(blob, "sqlite3_column_blob");
            load(bind_double, "sqlite3_bind_double");
            load(bind_int, "sqlite3_bind_int64");
            load(bind_blob, "sqlite3_bind_blob");
            load(message, "sqlite3_errmsg");
        } catch (...) {
            unload();
            throw;
        }
    }

    ~Api() { unload(); }
    Api(const Api&) = delete;
    Api& operator=(const Api&) = delete;

    int (*open)(const char*, Db**, int, const char*){};
    int (*close)(Db*){};
    int (*exec)(Db*, const char*, int (*)(void*, int, char**, char**), void*, char**){};
    int (*prepare)(Db*, const char*, int, Statement**, const char**){};
    int (*finalize)(Statement*){};
    int (*step)(Statement*){};
    std::int64_t (*integer)(Statement*, int){};
    int (*bytes)(Statement*, int){};
    const void* (*blob)(Statement*, int){};
    int (*bind_double)(Statement*, int, double){};
    int (*bind_int)(Statement*, int, std::int64_t){};
    int (*bind_blob)(Statement*, int, const void*, int, Destruct){};
    const char* (*message)(Db*){};

private:
    template<class T>
    void load(T& address, const char* name) {
#ifdef _WIN32
        address = reinterpret_cast<T>(GetProcAddress(static_cast<HMODULE>(library_), name));
#else
        address = reinterpret_cast<T>(dlsym(library_, name));
#endif
        if (!address) throw std::runtime_error(std::string("SQLite export unavailable: ") + name);
    }

    void unload() noexcept {
        if (!library_) return;
#ifdef _WIN32
        FreeLibrary(static_cast<HMODULE>(library_));
#else
        dlclose(library_);
#endif
        library_ = nullptr;
    }

    void* library_{};
};

class Connection {
public:
    Connection(const std::wstring& path, int mode) {
        const auto status = api.open(utf8(path).c_str(), &db, mode, nullptr);
        if (status != ok) {
            if (db) api.close(db);
            throw std::runtime_error("Cannot open archive, SQLite status " + std::to_string(status));
        }
    }
    ~Connection() { api.close(db); }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    void sql(const char* statement) { check(api.exec(db, statement, nullptr, nullptr, nullptr)); }
    void check(int status) {
        if (status != ok) throw std::runtime_error(std::string("Archive SQLite: ") + api.message(db));
    }

    Api api;
    Db* db{};
};

class Query {
public:
    Query(Connection& connection, const char* statement) : connection_(connection) {
        connection.check(connection.api.prepare(connection.db, statement, -1, &query, nullptr));
    }
    ~Query() { connection_.api.finalize(query); }
    Query(const Query&) = delete;
    Query& operator=(const Query&) = delete;

    bool next() {
        const auto status = connection_.api.step(query);
        if (status == row) return true;
        if (status == done) return false;
        connection_.check(status);
        return false;
    }

    std::int64_t integer(int col) const { return connection_.api.integer(query, col); }
    void bind_integer(int n, std::int64_t v) { connection_.check(connection_.api.bind_int(query, n, v)); }
    void bind_real(int n, double v) { connection_.check(connection_.api.bind_double(query, n, v)); }
    void bind_blob(int n, const void* p, int size) {
        connection_.check(connection_.api.bind_blob(query, n, p, size, nullptr));
    }
    Statement* query{};
private:
    Connection& connection_;
};
}
}

