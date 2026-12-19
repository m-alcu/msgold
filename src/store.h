#pragma once
// SQLite persistence: everything msgold keeps on disk lives in one database
// file (msgold.db) - the daily candle history of the charted symbol and of
// EUR/USD. Replaces the old plain-CSV caches; migrateLegacyCaches() does the
// one-time import of those files. Same approach as fondos-openbank's store.
#include <string>
#include <utility>
#include <vector>
#include "gold.h"

std::string dbPathFor(const std::string& dataDir);  // <dataDir>/msgold.db

// replaces every bar stored for `symbol` with `candles`, in one transaction
bool saveCandles(const std::string& dbPath, const std::string& symbol,
                 const std::vector<Candle>& candles);
// the bars stored for `symbol`, oldest first; empty when it has none
std::vector<Candle> loadCandles(const std::string& dbPath, const std::string& symbol);

// One-time import of the old CSV caches (date,open,high,low,close): when
// `dbPath` doesn't exist yet, every {csvPath, symbol} pair whose file exists
// is written into a new database under its symbol. The CSV files are left
// untouched. Returns true if an import happened; *summary describes it.
bool migrateLegacyCaches(const std::string& dbPath,
                         const std::vector<std::pair<std::string, std::string>>& csvCaches,
                         std::string* summary);