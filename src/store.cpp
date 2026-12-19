// SQLite persistence (see store.h). As in fondos-openbank, the database is
// opened per operation: there's no long-lived connection to manage.
// journal_mode stays at the default DELETE so that, at rest, the data is
// exactly one file (no -wal/-shm side files).
#include "store.h"
#include <sqlite3.h>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace {

constexpr int kSchemaVersion = 1;

const char* kSchema = R"SQL(
CREATE TABLE IF NOT EXISTS meta(
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);
-- one row per symbol and session; the chart symbol and EUR/USD live side by
-- side, so changing the configured symbol starts from an empty history
CREATE TABLE IF NOT EXISTS candles(
    symbol TEXT NOT NULL,                  -- Yahoo ticker ("GC=F", "EURUSD=X")
    date   TEXT NOT NULL,                  -- YYYY-MM-DD
    open   REAL NOT NULL,
    high   REAL NOT NULL,
    low    REAL NOT NULL,
    close  REAL NOT NULL,
    PRIMARY KEY(symbol, date)
) WITHOUT ROWID;
)SQL";

// RAII connection + prepared statement helpers (as in fondos-openbank)
class Db {
public:
    // create=false: fail if the file doesn't exist
    Db(const std::string& path, bool create) {
        std::error_code ec;
        if (!create && !fs::exists(path, ec)) return;
        if (create) {
            fs::path dir = fs::path(path).parent_path();
            if (!dir.empty()) fs::create_directories(dir, ec);
        }
        int flags = SQLITE_OPEN_READWRITE | (create ? SQLITE_OPEN_CREATE : 0);
        if (sqlite3_open_v2(path.c_str(), &db_, flags, nullptr) != SQLITE_OK) {
            sqlite3_close(db_);
            db_ = nullptr;
            return;
        }
        sqlite3_busy_timeout(db_, 30000);
        if (!exec(kSchema)) {
            sqlite3_close(db_);
            db_ = nullptr;
            return;
        }
        exec(("INSERT OR IGNORE INTO meta(key,value) VALUES('schema_version','" +
              std::to_string(kSchemaVersion) + "')").c_str());
    }
    ~Db() { sqlite3_close(db_); }
    Db(const Db&) = delete;
    Db& operator=(const Db&) = delete;
    bool ok() const { return db_ != nullptr; }
    sqlite3* get() const { return db_; }
    bool exec(const char* sql) {
        return sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
    }

private:
    sqlite3* db_ = nullptr;
};

class Stmt {
public:
    Stmt(const Db& db, const char* sql) {
        if (sqlite3_prepare_v2(db.get(), sql, -1, &st_, nullptr) != SQLITE_OK) st_ = nullptr;
    }
    ~Stmt() { sqlite3_finalize(st_); }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    bool ok() const { return st_ != nullptr; }
    Stmt& bind(int i, double v) {
        sqlite3_bind_double(st_, i, v);
        return *this;
    }
    Stmt& bind(int i, const std::string& v) {
        sqlite3_bind_text(st_, i, v.c_str(), (int)v.size(), SQLITE_TRANSIENT);
        return *this;
    }
    bool step() { return sqlite3_step(st_) == SQLITE_ROW; }
    // run a write statement once, then reset for re-use with new bindings
    bool run() {
        int rc = sqlite3_step(st_);
        sqlite3_reset(st_);
        sqlite3_clear_bindings(st_);
        return rc == SQLITE_DONE;
    }
    double d(int c) const { return sqlite3_column_double(st_, c); }
    std::string s(int c) const {
        const unsigned char* t = sqlite3_column_text(st_, c);
        return t ? (const char*)t : "";
    }

private:
    sqlite3_stmt* st_ = nullptr;
};

// one line of the old CSV cache (date,open,high,low,close); false on the
// header, junk or an unusable bar (same rules as the old loadCsv)
bool parseCsvLine(const std::string& line, Candle& k) {
    char date[16];
    if (sscanf(line.c_str(), "%10[0-9-],%lf,%lf,%lf,%lf", date, &k.open, &k.high, &k.low,
               &k.close) != 5)
        return false;
    k.date = date;
    return dateToDays(k.date) >= 0 && k.close > 0;
}

}  // namespace

std::string dbPathFor(const std::string& dataDir) { return dataDir + "/msgold.db"; }

// ---- candles --------------------------------------------------------------------

bool saveCandles(const std::string& dbPath, const std::string& symbol,
                 const std::vector<Candle>& candles) {
    Db db(dbPath, true);
    if (!db.ok() || !db.exec("BEGIN IMMEDIATE")) return false;
    Stmt del(db, "DELETE FROM candles WHERE symbol=?");
    Stmt ins(db,
             "INSERT OR REPLACE INTO candles(symbol,date,open,high,low,close) "
             "VALUES(?,?,?,?,?,?)");
    bool ok = del.ok() && ins.ok() && del.bind(1, symbol).run();
    for (size_t k = 0; ok && k < candles.size(); k++)
        ok = ins.bind(1, symbol).bind(2, candles[k].date).bind(3, candles[k].open)
                 .bind(4, candles[k].high).bind(5, candles[k].low).bind(6, candles[k].close)
                 .run();
    if (!ok) {
        db.exec("ROLLBACK");
        return false;
    }
    return db.exec("COMMIT");
}

std::vector<Candle> loadCandles(const std::string& dbPath, const std::string& symbol) {
    std::vector<Candle> out;
    Db db(dbPath, false);
    if (!db.ok()) return out;
    Stmt q(db, "SELECT date,open,high,low,close FROM candles WHERE symbol=? ORDER BY date");
    if (!q.ok()) return out;
    q.bind(1, symbol);
    while (q.step()) {
        Candle k;
        k.date = q.s(0);
        k.open = q.d(1);
        k.high = q.d(2);
        k.low = q.d(3);
        k.close = q.d(4);
        if (dateToDays(k.date) < 0 || k.close <= 0) continue;
        out.push_back(std::move(k));
    }
    return out;
}

// ---- one-time import of the old CSV caches ---------------------------------------

bool migrateLegacyCaches(const std::string& dbPath,
                         const std::vector<std::pair<std::string, std::string>>& csvCaches,
                         std::string* summary) {
    std::error_code ec;
    if (fs::exists(dbPath, ec)) return false;  // already on SQLite
    std::vector<std::pair<std::string, std::vector<Candle>>> jobs;
    for (const auto& c : csvCaches) {
        std::ifstream f(c.first);
        if (!f) continue;
        std::vector<Candle> bars;
        std::string line;
        while (std::getline(f, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            Candle k;
            if (parseCsvLine(line, k)) bars.push_back(std::move(k));
        }
        if (!bars.empty()) jobs.push_back({c.second, std::move(bars)});
    }
    if (jobs.empty()) return false;

    bool ok = false;
    long long total = 0;
    {
        Db db(dbPath, true);
        ok = db.ok() && db.exec("BEGIN IMMEDIATE");
        Stmt ins(db,
                 "INSERT OR REPLACE INTO candles(symbol,date,open,high,low,close) "
                 "VALUES(?,?,?,?,?,?)");
        ok = ok && ins.ok();
        for (const auto& j : jobs)
            for (const auto& k : j.second) {
                ok = ok && ins.bind(1, j.first).bind(2, k.date).bind(3, k.open).bind(4, k.high)
                             .bind(5, k.low).bind(6, k.close).run();
                total++;
            }
        ok = ok && db.exec("COMMIT");
        if (!ok && db.ok()) db.exec("ROLLBACK");
    }
    if (!ok) {
        fs::remove(dbPath, ec);  // don't leave a half-made db that blocks a retry
        return false;
    }
    if (summary)
        *summary = "Importadas " + std::to_string(total) + " sesiones de las cachés CSV a " +
                   dbPath;
    return true;
}