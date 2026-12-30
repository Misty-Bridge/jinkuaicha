#pragma once
#include "../selection/worker.hpp"
#include <deque>
#include <openssl/evp.h>
namespace c5 {
using namespace style::v3;
// A CLI invocation has one writer and one finite budget. Truncation never
// promotes partial input. The scheduler may retry the same immutable records.
inline auto workUntil = steady_clock::time_point::max();
void withinBudget() {
  if (SCOPE == "forward")
    check(steady_clock::now() < workUntil);
}
constexpr string_view LIST = ML05_ROSTER_SHA256;
constexpr string_view NAV = ML05_NAV_SHA256;
constexpr string_view META = ML05_META_SHA256;
constexpr string_view COUNTS = ML05_COUNTS_SHA256;
const F price = {"sh000300", "sh000016", "sh000905", "sh000852",
                 "sz399006", "sh000928", "sh000932", "sh000933"};
const F debt = {"sh000012", "sh000013", "sh000022", "sh000061"};
F ids() {
  F a = price;
  for (auto &k : debt)
    a.push_back(k + ":lag1");
  return a;
}
struct Path {
  fs::path source, state;
};
string trimlf(string s) {
  while (!s.empty() && (s.back() == '\r' || s.back() == '\n'))
    s.pop_back();
  return s;
}
string ymd(string d) {
  if (d.size() == 10) {
    check(d.at(4) == '-' && d.at(7) == '-');
    erase(d, '-');
  }
  stamp(d, true);
  return d;
}
double number(string_view x) {
  double d = 0;
  auto r = from_chars(x.data(), x.data() + x.size(), d);
  check(!x.empty() && r.ec == errc{} && r.ptr == x.data() + x.size() &&
        isfinite(d));
  return d;
}
F fields(const string &s) {
  F result;
  result.reserve(12);
  string item;
  bool quotes = false;
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (c == '"') {
      if (quotes && i + 1 < s.size() && s[i + 1] == '"') {
        item += c;
        ++i;
      } else
        quotes = !quotes;
    } else if (!quotes && c == ',') {
      result.push_back(move(item));
      item.clear();
    } else
      item += c;
  }
  check(!quotes);
  result.push_back(move(item));
  return result;
}
size_t scan(fs::path p, string_view expected, auto row) {
  check(is_regular_file(p) && file_size(p) < 125000000);
  ifstream in(p, ios::binary);
  check(in.good());
  unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),
                                                         EVP_MD_CTX_free);
  check(ctx && EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) == 1);
  string line;
  size_t n = 0;
  while (getline(in, line)) {
    check(line.size() < 16384 && ++n <= 1000000);
    check(EVP_DigestUpdate(ctx.get(), line.data(), line.size()) == 1);
    if (!in.eof())
      check(EVP_DigestUpdate(ctx.get(), "\n", 1) == 1);
    if (line.ends_with('\r'))
      line.pop_back();
    row(fields(line), n);
  }
  unsigned char digest[32];
  unsigned len;
  check(in.eof() && !in.bad() && n > 0 &&
        EVP_DigestFinal_ex(ctx.get(), digest, &len) == 1 && len == 32);
  ostringstream hexed;
  for (auto x : digest)
    hexed << hex << setw(2) << setfill('0') << int(x);
  check(hexed.str() == expected);
  return n;
}
void save(fs::path p, J d, bool replace = false, bool readable = false) {
  d["hash"] = hashOf(d);
  atomicJson(p, d, replace, readable);
}
J metadata(fs::path p) {
  J symbols = J::object();
  int etf = 0, lof = 0;
  scan(p / "monitor.csv", META, [&](const F &r, size_t n) {
    if (n == 1) {
      check(r.at(0) == "code" && r.at(5) == "board");
      return;
    }
    const auto &code = r.at(0);
    check(digits(code, 6) && !symbols.contains(code));
    check(r.at(14) == "2026-09-30" && r.at(16) == "2026-12-29" &&
          r.at(17) == "0" && r.back() == "True");
    auto kind = r.at(5);
    check(kind == "ETF" || kind == "LOF");
    (kind == "ETF" ? etf : lof)++;
    check(sha(r.at(4)) && sha(r.at(10)) && !r.at(2).empty());
    symbols[code] = {{"name", r.at(2)},
                     {"kind", kind},
                     {"stratum", "unverified_market_clock"},
                     {"market", r.at(6)},
                     {"sample_day", "20260930"},
                     {"shares_source", r.at(4)},
                     {"nav_source", r.at(10)},
                     {"shares_received", r.at(3)},
                     {"nav_received", r.at(9)},
                     {"rank", stoi(r.at(22))}};
  });
  check(etf == 100 && lof == 100);
  set<string> seen;
  scan(p / "monitor.txt", LIST, [&](const F &r, size_t) {
    check(r.size() == 1 && symbols.contains(r[0]) && seen.insert(r[0]).second);
  });
  check(seen.size() == 200);
  return symbols;
}
J bootstrap(const Path &p) {
  check(SCOPE == "local");
  auto dst = p.state / "baseline.json";
  if (exists(dst)) {
    auto old = verified(dst);
    check(old.at("roster_hash") == LIST && old.at("nav_hash") == NAV);
    return old;
  }
  auto src = p.source / "funds/monitor20260930";
  auto roster = metadata(src);
  auto base = src / "live";
  map<string, F> expected;
  scan(base / "coverage.csv", COUNTS, [&](const F &r, size_t n) {
    if (n == 1)
      return;
    check(r.size() == 6 && roster.contains(r[0]) && sha(r[5]) &&
          expected.emplace(r[0], r).second);
  });
  check(expected.size() == 200);
  auto db = p.state / "baseline";
  fs::create_directories(db);
  map<string, int> dates;
  string active, at, last;
  size_t count = 0, events = 0, splits = 0, payouts = 0;
  deque<J> keep;
  set<string> done;
  auto flush = [&]() {
    if (active.empty())
      return;
    auto &receipt = expected.at(active);
    check(count == stoul(receipt[3]) && events == stoul(receipt[4]) &&
          last == ymd(receipt[2]));
    check(done.insert(active).second);
    ++dates[last];
    J row = {{"code", active},
             {"version", receipt[5]},
             {"records", count},
             {"events", events},
             {"received_at", at},
             {"last", last},
             {"source_kind", "retrospective"},
             {"first_verified", false},
             {"rows", keep}};
    save(db / (active + ".json"), row, true);
    roster[active]["receipt"] = hashOf(row);
  };
  auto n = scan(base / "train/nav.csv", NAV, [&](const F &r, size_t n) {
    if (n == 1) {
      check(r.size() == 10 && r[0] == "code" && r[9] == "pit");
      return;
    }
    check(r.size() == 10 && r[9] == "0" && expected.contains(r[0]));
    auto &tag = expected.at(r[0]);
    if (r[0] != active) {
      flush();
      active = r[0];
      keep.clear();
      count = events = 0;
      last.clear();
      auto raw = base / "raw" / active;
      at = trimlf(readFile(raw / (tag[5] + ".utc")));
      check(hash256(readFile(raw / (tag[5] + ".js"))) == tag[5] && at == r[7] &&
            utc(at) <= ms());
      check(r[1] == tag[1]);
    }
    check(r[8] == tag[5] && r[6] == at && r[7] == at);
    auto d = ymd(r[1]);
    check(d > last);
    last = d;
    double value = positive(r[2]);
    J ret = r[3].empty() ? J(nullptr) : J(number(r[3]) / 100);
    if (r[5] != "none") {
      ++events;
      if (r[5] == "dividend")
        ++payouts;
      if (r[5] == "split")
        ++splits;
    }
    ++count;
    keep.push_back(J::array({d, value, ret, r[5]}));
    if (keep.size() > 504)
      keep.pop_front();
  });
  flush();
  check(n == 439232 && done.size() == 200);
  J out = {
      {"scope", SCOPE},        {"roster", roster},       {"dates", dates},
      {"nav_count", n - 1},    {"dividend", payouts},    {"split", splits},
      {"roster_hash", LIST},   {"nav_hash", NAV},        {"sealed_ms", ms()},
      {"metadata_hash", META}, {"coverage_hash", COUNTS}};
  save(dst, out);
  return verified(dst);
}
} // namespace c5
