// Port of src-tauri/src/export/mod.rs
#pragma once
#include <string>

#include "database.h"

namespace wintrack {

// Writes sessions in [startDate, endDate] to outputPath as "csv" or "json".
// Returns outputPath. Throws DbError on failure (message shown in the UI).
std::string exportData(Database& db, const std::string& format, const std::string& startDate,
                       const std::string& endDate, const std::string& outputPath);

// Exposed for tests: RFC 4180 field quoting identical to Rust csv (QuoteStyle::Necessary).
std::string csvField(const std::string& value);

}  // namespace wintrack
