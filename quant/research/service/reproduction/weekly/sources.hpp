#pragma once
#include "../../daily/fit.hpp"
#include "../../daily/schedule.hpp"
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
namespace weekly {
using namespace c5;
static_assert(SCOPE == "local");
constexpr string_view schema = "ml05.review-week.v1";
// This analyst-only build never emits a grant, a live model or an effective
// time.
constexpr string_view calendarPin = ML05_APPROVAL_SHA256;
constexpr I calendarFrom = ML05_APPROVAL_MS;
constexpr string_view target = "20270104";
const map<int, string> pins = {
    {2025, ML05_CAL_2025_SHA256},
    {2026, ML05_CAL_2026_SHA256},
    {2027, ML05_CAL_2027_SHA256}};
string previous(string day) { return priorDay(Timed(untilMs(day + "150500"))); }
F dates() {
  auto window = calendar(previous(string(target)));
  check(window.size() == 252 && window.back() == "20261231" &&
        marketDay(string(target)) == true);
  return window;
}
J calendarCheck(const J &evidence, I at) {
  namespace cn = jkc::calendar;
  J out = J::object();
  check(evidence.is_object() && evidence.size() == 4);
  auto &consent = evidence.at("calendar_only");
  check(hash256(consent.dump()) == calendarPin &&
        consent.at("reader_sha256") == C5_CALENDAR_SHA256 &&
        consent.at("approved_ms") == calendarFrom && calendarFrom <= at &&
        consent.at("historical_first_seen") == false &&
        consent.at("market_display_permission") == false);
  for (int y = 2025; y <= 2027; ++y) {
    auto key = to_string(y);
    auto &record = evidence.at(key);
    auto pin = label(record, "pin");
    check(pins.at(y) == pin && consent.at("versions").at(key) == pin &&
          consent.at("file_sha256").at(key) == record.at("sha256"));
    auto cal = cn::verify(record.at("file"), y, pin, at);
    check(cal.verified_ms <= calendarFrom);
    size_t open = 0, all = 0;
    for (auto d = cn::as_day(y); d < cn::as_day(y + 1); d += days(1)) {
      auto v = cal.session(cn::ymd(d));
      check(v.has_value() && idx::cn_session(d) == v);
      ++all;
      open += *v;
    }
    out[key] = {{"checked", all},
                {"open", open},
                {"version", cal.version},
                {"verified_ms", cal.verified_ms}};
  }
  return out;
}
J captureCalendar(fs::path root, I at) {
  namespace cn = jkc::calendar;
  J all = J::object();
  const auto &expected = pins;
  auto policy = cn::read_bytes(root / "calendar/approved.json", 8192);
  check(at >= calendarFrom && hash256(policy) == calendarPin);
  auto consent = cn::canonical(policy);
  all["calendar_only"] = consent;
  for (auto &[y, key] : expected) {
    auto file = root / "calendar" / (to_string(y) + ".json");
    auto bytes = cn::read_bytes(file, 65536);
    check(hash256(bytes) == label(consent.at("file_sha256"), to_string(y).c_str()));
    auto doc = cn::canonical(bytes);
    all[to_string(y)] = {
        {"file", move(doc)}, {"pin", key}, {"sha256", hash256(bytes)}};
  }
  return all;
}
using Levels = map<string, double>;
using Archive = map<string, Levels>;
void readArchive(const fs::path &root, const J &m, const string &id, bool bond,
                 Archive &levels, J &proof) {
  auto code = id.substr(2);
  bool sz = id == "sz399006";
  check(m.at("id") == id && m.at("source_code") == code &&
        m.at("basis") == (bond ? "official_bond_level" : "price"));
  auto stem = sz ? "cni" + code : code == "000300" ? "csi300" : "csi" + code;
  auto path = root / (stem + ".json");
  check(file_size(path) <= 8 * 1024 * 1024);
  auto text = readFile(path);
  auto sig = hash256(text);
  check(sig == label(m, "input_sha256"));
  auto receipt = root / (stem + ".receipt.json");
  const auto &received = m.at("received_ms");
  J receiptSha = nullptr;
  if (!received.is_null()) {
    auto envelope = readFile(receipt);
    auto r = J::parse(envelope);
    check(r.at("id") == id && r.at("input_sha256") == sig &&
          r.at("url") == m.at("source") && r.at("source_code") == code &&
          r.at("evidence") == "retrospective");
    check(r.at("received_ms") == received && integer(r, "started_ms") > 0 &&
          integer(r, "started_ms") <= integer(r, "received_ms") &&
          integer(r, "received_ms") <= ms());
    receiptSha = hash256(envelope);
  } else
    check((sz || code == "000300") && !fs::exists(receipt));
  auto doc = J::parse(text);
  auto &payload = doc.at("data");
  if (sz)
    check(doc.at("code") == 200 && payload.at("indexCode") == code &&
          payload.at("indexName") == m.at("name") &&
          payload.at("item").at(0) == "timestamp" &&
          payload.at("item").at(5) == "close");
  else
    check(doc.at("code") == "200");
  auto &rows = sz ? payload.at("data") : payload;
  check(rows.is_array() && !rows.empty() && rows.size() <= 5000);
  auto &values = levels[id];
  auto start = previous(previous(dates().front()));
  for (auto &r : rows) {
    if (!sz)
      check(r.at("indexCode") == code &&
            r.at("indexNameCnAll") == m.at("name"));
    auto d = ymd(sz ? r.at(0).get<string>() : label(r, "tradeDate"));
    check(d >= "20180101" && d <= "20261229");
    if (d < start || marketDay(d) != true)
      continue;
    auto &v = sz ? r.at(5) : r.at("close");
    check(v.is_number());
    auto x = v.get<double>();
    check(isfinite(x) && x > 0 && values.emplace(d, x).second);
  }
  check(!values.empty());
  I checked = ms();
  auto latest = values.rbegin()->first;
  check(bj(checked) >= latest + "150000" &&
        (received.is_null() || bj(received.get<I>()) >= latest + "150000"));
  proof[id] = {{"basis", m.at("basis")},       {"input_sha256", sig},
               {"receipt_sha256", receiptSha}, {"received_ms", received},
               {"validated_ms", checked},      {"last", latest},
               {"levels", values.size()},      {"retrospective", true}};
}

J indexEvidence(const fs::path &root) {
  Archive archive;
  J proof = J::object();
  int matched = 0;
  auto window = dates();
  for (bool bond : {false, true}) {
    auto folder = root / "v1" / (bond ? "bond" : "price");
    auto pin = bond ? debtSeal : priceSeal;
    auto &names = bond ? debt : price;
    auto old = sourceBlock(folder, pin, names);
    check(!old.empty() && old.rbegin()->first == "20261225");
    auto raw = readFile(folder / "manifest.json");
    check(hash256(raw) == pin);
    auto meta = J::parse(raw).at("series");
    check(meta.is_array() && meta.size() == names.size());
    for (size_t i = 0; i < names.size(); i++) {
      auto &id = names[i];
      readArchive(root, meta.at(i), id, bond, archive, proof);
      auto &v = archive.at(id);
      for (auto &date : window) {
        auto d = bond ? previous(date) : date;
        if (d > old.rbegin()->first)
          break;
        auto x = v.at(d) / v.at(previous(d)) - 1;
        check(old.contains(d) && abs(x - old.at(d).at(i)) < 1e-14);
        ++matched;
      }
    }
  }
  return {{"price_manifest", priceSeal},       {"debt_manifest", debtSeal},
          {"frozen_returns_checked", matched}, {"receipts", move(proof)},
          {"levels", move(archive)},           {"validated_ms", ms()}};
}
void inc(J &summary, const string &key, int n = 1) {
  if (summary.is_null())
    summary = J::object();
  summary[key] = summary.value(key, 0) + n;
}
void timing(I at) {
  auto d = bj(at).substr(0, 8);
  check(plusDay(mono(d), 7) == target);
}
struct Features {
  Panel panel;
  J coverage;
};
Features rederive(const J &source, I at) {
  timing(at);
  check(source.at("price_manifest") == priceSeal &&
        source.at("debt_manifest") == debtSeal);
  auto seen = integer(source, "validated_ms");
  check(seen <= at && source.at("receipts").size() == 12 &&
        source.at("levels").size() == 12);
  auto archive = source.at("levels").get<Archive>();
  J receiptTimes = J::object();
  for (auto &[id, v] : archive) {
    auto &r = source.at("receipts").at(id);
    auto valid = integer(r, "validated_ms");
    check(!v.empty() && sha(label(r, "input_sha256")) &&
          r.at("last") == v.rbegin()->first &&
          v.size() == r.at("levels").get<size_t>() && valid <= seen &&
          bj(valid) >= v.rbegin()->first + "150000" &&
          r.at("retrospective") == true);
    if (r.at("received_ms").is_null()) {
      check(r.at("receipt_sha256").is_null() &&
            (id == "sh000300" || id == "sz399006"));
      inc(receiptTimes, "first_validation_only");
    } else {
      check(integer(r, "received_ms") <= valid &&
            sha(label(r, "receipt_sha256")));
      inc(receiptTimes, "raw_receipts");
    }
    for (auto &[d, vv] : v)
      check(marketDay(d) == true && isfinite(vv) && vv > 0);
  }
  Panel panel;
  auto window = dates();
  panel.window_end = window.back();
  J gaps = J::object(), count = J::object(), years = J::object(),
    needs = J::object();
  int compared = 0;
  for (auto &d : window) {
    inc(years, d.substr(0, 4));
    auto gap = F{};
    V row;
    auto lag = previous(d), start = previous(lag);
    for (bool bond : {false, true}) {
      auto &hi = bond ? lag : d;
      auto &lo = bond ? start : lag;
      for (auto &id : bond ? debt : price) {
        auto &v = archive.at(id);
        auto suffix = bond ? ":lag1" : "";
        if (!v.contains(hi) || !v.contains(lo)) {
          gap.push_back(id + suffix);
          if (!v.contains(hi))
            needs[hi][id] =
                bj(at) >= hi + "150000" ? "not_in_archive" : "not_closed";
          if (!v.contains(lo))
            needs[lo][id] =
                bj(at) >= lo + "150000" ? "not_in_archive" : "not_closed";
          continue;
        }
        auto x = v.at(hi) / v.at(lo) - 1;
        check(isfinite(x) && abs(x) < .5);
        row.push_back(x);
        if (hi <= "20261225")
          ++compared;
      }
    }
    string state = bj(at) < d + "150000" ? "not_closed"
                   : !gap.empty()        ? "missing"
                                         : "usable";
    inc(count, state);
    if (state != "usable") {
      gaps[d] = {{"lag", lag}, {"missing_returns", gap}, {"status", state}};
      continue;
    }
    check(row.size() == 12 && bj(seen) >= d + "150000");
    panel.points[d] = {move(row), seen};
    panel.high = d;
  }
  check(compared > 0 && compared == source.at("frozen_returns_checked") &&
        !panel.points.empty());
  auto lookback = previous(previous(window.front()));
  inc(years, previous(window.front()).substr(0, 4));
  inc(years, lookback.substr(0, 4));
  return {move(panel),
          {{"range_start", window.front()},
           {"range_end", window.back()},
           {"levels_start", lookback},
           {"sessions_including_lags", years},
           {"sessions", count},
           {"gaps", gaps},
           {"needed_levels", needs},
           {"timing", receiptTimes}}};
}

J auditFunds(const Path &p, const J &base, const Panel &panel, I at) {
  check(base.at("roster_hash") == LIST && base.at("nav_hash") == NAV &&
        base.at("metadata_hash") == META &&
        base.at("coverage_hash") == COUNTS && base.at("nav_count") == 439231 &&
        base.at("scope") == "local" && base.at("roster").size() == 200 &&
        integer(base, "sealed_ms") <= at);
  I first = at, last = 0;
  auto days = dates();
  J available = J::object(), excluded = J::object(), records = J::object(),
    latest = J::object(), totals = J::object(), counts = J::object();
  int sufficient = 0;
  for (auto &[code, symbol] : base.at("roster").items()) {
    auto receipt = verified(p.state / "baseline" / (code + ".json"));
    auto got = utc(label(receipt, "received_at"));
    check(got > 0 && got <= integer(base, "sealed_ms") &&
          receipt.at("first_verified") == false &&
          receipt.at("source_kind") == "retrospective" &&
          sha(label(receipt, "version")) &&
          symbol.at("receipt") == receipt.at("hash") &&
          receipt.at("rows").size() <= 504);
    first = min(first, got);
    last = max(last, got);
    auto obs = observed(p, base, Book{}, code);
    check(!obs.empty() && receipt.at("last") == obs.rbegin()->first &&
          bj(got).substr(0, 8) >= obs.rbegin()->first);
    inc(latest, obs.rbegin()->first);
    int n = 0;
    for (auto &day : days) {
      auto it = obs.find(day);
      string why;
      const bool waiting = bj(at) < day + "150000";
      if (waiting)
        why = "not_closed";
      else if (it == obs.end())
        why = "missing_nav";
      else if (!it->second.confirmed || !it->second.sameUnit ||
               !isfinite(it->second.ret))
        why = "unusable_return";
      else if (!alignedPair(obs, it)) {
        if (it == obs.begin())
          why = "prior_missing";
        else
          why = marketDay(prev(it)->first) != true ? "prior_off_grid"
                                                   : "prior_missing";
      } else
        why = "aligned";
      inc(records[day], why);
      inc(totals, why);
      if (waiting)
        continue;
      if (why != "aligned")
        inc(excluded, why);
      else if (!panel.points.contains(day))
        inc(excluded, "index_unavailable");
      else {
        ++n;
        inc(excluded, "paired");
      }
    }
    available[code] = n;
    inc(counts, to_string(n));
    sufficient += n >= 126;
  }
  check(first <= last && latest == base.at("dates"));
  return {{"all_records", base.at("nav_count")},
          {"last_disclosure", latest},
          {"first_archive_received_ms", first},
          {"last_archive_received_ms", last},
          {"retrospective", true},
          {"first_release_proven", 0},
          {"count_by_day", records},
          {"observations", totals},
          {"closed_sessions_only", excluded},
          {"fund_pair_histogram", counts},
          {"usable_pairs", available},
          {"at_least_126", sufficient}};
}
} // namespace weekly
