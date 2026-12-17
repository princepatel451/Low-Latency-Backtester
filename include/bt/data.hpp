#pragma once
#include <cstdio>
#include <string>
#include <vector>

#include "bt/types.hpp"

namespace bt {

// Deterministic synthetic L3 stream (seeded, platform independent).
std::vector<MarketEvent> generate(std::size_t n, std::uint64_t seed = 1);

// CSV columns: ts,type(A|R|T),order_id,side(B|S),price_ticks,qty
void save_csv(const std::string& path, const std::vector<MarketEvent>& events);
std::vector<MarketEvent> load_csv(const std::string& path);

// Streaming reader; throws std::runtime_error on malformed rows or time going backwards.
class CsvReader {
public:
    explicit CsvReader(const std::string& path);
    ~CsvReader();
    CsvReader(const CsvReader&) = delete;
    CsvReader& operator=(const CsvReader&) = delete;
    bool next(MarketEvent& e);

private:
    std::FILE* file_;
    std::size_t line_ = 0;
    Time last_ts_ = 0;
};

}  // namespace bt
