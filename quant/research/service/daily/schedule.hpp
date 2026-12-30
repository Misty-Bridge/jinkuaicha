#pragma once
#include "store.hpp"
#ifdef C5_CALENDAR
#include <calendar_reader.hpp>
#endif
namespace c5 {
J verifyYear(const fs::path &root, int year, const string &pin, I at) {
#ifdef C5_CALENDAR
  namespace cn = jkc::calendar;
  auto approved = cn::load(root, year, pin, at);
  size_t open = 0, total = 0;
  for (auto d = cn::as_day(year); d < cn::as_day(year + 1); d += days(1)) {
    auto yes = approved.session(cn::ymd(d));
    require(yes.has_value() && idx::cn_session(d) == yes);
    ++total;
    open += *yes;
  }
  return {{"year", year},
          {"version", approved.version},
          {"verified_ms", approved.verified_ms},
          {"total", total},
          {"open", open}};
#else
  (void)root;
  (void)year;
  (void)pin;
  (void)at;
  throw runtime_error("unverified calendar");
#endif
}
string approval(const Path &p) {
  return hash256(readFile(p.source / "calendar/approved.json"));
}
J calendarGate(const Path &p, const J &g, I at, string from, string through) {
  if (SCOPE != "forward")
    return J::object();
  auto wire = readFile(p.source / "calendar/approved.json");
  check(hash256(wire) == label(g, "calendar_approval_sha256"));
  auto v = J::parse(wire);
  check(v.at("schema") == "cn.exchange.approval.v1" &&
        v.at("versions").is_object());
  if (v.contains("approved_ms"))
    check(integer(v, "approved_ms") <= at);
  if (v.contains("reader_sha256")) {
#ifdef C5_CALENDAR_SHA256
    check(v.at("reader_sha256") == C5_CALENDAR_SHA256);
#else
    throw runtime_error("unbound calendar reader");
#endif
  }
  auto lo = stoi(from.substr(0, 4)), hi = stoi(through.substr(0, 4));
  check(lo <= hi && hi - lo <= 3);
  J checked = J::object();
  for (int year = lo; year <= hi; year++) {
    auto key = to_string(year);
    auto pin = label(v.at("versions"), key.c_str());
    if (v.contains("file_sha256")) {
      auto path = p.source / "calendar" / (key + ".json");
      check(file_size(path) <= 65536 &&
            hash256(readFile(path)) == label(v.at("file_sha256"), key.c_str()));
    }
    verifyYear(p.source, year, pin, at);
    checked[key] = pin;
  }
  return checked;
}
J checkSlot(const Path &p, const J &g, const Timed &t, I at) {
  if (SCOPE != "forward")
    return J::object();
  check(t.supported());
  auto d = floor<days>(stamp(t.point()));
  int count = 0;
  for (int i = 0; i < 36 && count < 2; ++i) {
    auto ok = idx::cn_session(--d);
    check(ok.has_value());
    count += *ok;
  }
  check(count == 2);
  return calendarGate(p, g, at, dayKey(d), t.day);
}
void checkEnvelopeCalendar(const Path &p, const J &g, const J &e,
                           const J &expected, I at) {
  if (SCOPE != "forward")
    return;
  check(e.at("calendar_approval_sha256") == g.at("calendar_approval_sha256") &&
        approval(p) == label(g, "calendar_approval_sha256"));
  const auto &used = e.at("calendar_versions");
  check(used.is_object() && used.size() <= 4);
  for (auto &[year, v] : expected.items())
    check(used.at(year) == v);
  for (auto &[year, v] : used.items()) {
    check(digits(year, 4));
    if (!expected.contains(year))
      check(calendarGate(p, g, at, year, year).at(year) == v);
  }
}
} // namespace c5
