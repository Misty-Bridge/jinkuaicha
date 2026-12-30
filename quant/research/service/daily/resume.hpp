#pragma once
#include "govern.hpp"
namespace c5 {
void done(const fs::path &dir) { fs::remove(dir / "public/failed.json"); }
// A controller may retry publication, never valuation, after a power loss.
// A prepared view is inert until the matching immutable decision exists.
void precommit(Archive &db, const Timed &t, const J &event, J screen) {
  auto rescue = db.body();
  rescue["view"] = move(screen);
  rescue["point"] = t.point();
  rescue["event"] = hashOf(event);
  db.save(db.dir / "prepared-view" / (t.point() + ".json"), move(rescue), true);
}
J resume(const Path &p, Archive &db, const Timed &t, const J &g, I at) {
  check(t.supported() && at >= t.cutoff && at < t.cutoff + 600000);
  auto event = db.read(db.event(t));
  stripe(event, db.series, t.slot);
  auto pending = db.read(db.dir / "prepared-view" / (t.point() + ".json"));
  check(event.at("point") == t.point() && event.at("policy") == hashOf(g) &&
        pending.at("event") == event.at("hash") &&
        pending.at("point") == t.point());
  auto view = move(pending.at("view"));
  check(integer(view, "generated_ms") == integer(event, "sealed_ms") &&
        integer(view, "generated_ms") <= at &&
        integer(view, "permitted_until_ms") > at);
  check(view.at("series") == db.series && view.at("strategy") == PRIMARY);
  if (event.contains("model")) {
    check(!gone(p, label(event, "model")) &&
          event.at("model") == view.at("model").at("version"));
  }
  if (SCOPE == "forward") {
    auto raw = readFile(p.source / "selection-grant.json");
    check(view.at("permit_sha256") == hash256(raw) && g == J::parse(raw));
    check(view.at("calendar_version") == approval(p));
    auto packet = db.read(db.dir / "sealed" / (t.point() + ".json"));
    check(event.at("packet") == packet.at("hash"));
    auto &f = packet.at("feed");
    header07(p, g, f.at("header07"), at);
    bool estimated = false, trade = false;
    for (auto &row : view.at("funds")) {
      trade |= row.contains("price");
      estimated |= row.at("nav").at("status") == "accepted" ||
                   row.at("direction") == "premium" ||
                   row.at("direction") == "discount";
    }
    if (estimated) {
      check(f.contains("indices"));
      check10(p, f.at("index_header"));
    }
    if (trade) {
      check(f.contains("trade_version") &&
            f.at("trades_hash") ==
                hash256(readFile(p.source / "trades/grant.json")));
      auto tip = load(tradeTip(p, t));
      integrity(tip);
      check(tip.at("version") == f.at("trade_version"));
    }
  }
  auto dest = p.state / "public/current.json";
  if (exists(dest)) {
    J old;
    try {
      old = verified(dest);
    } catch (...) {
    }
    if (!old.is_null())
      check(integer(old, "generated_ms") <= integer(view, "generated_ms"));
  }
  save(dest, view, true, true);
  done(p.state);
  return view;
}
optional<Timed> recoverable(Archive &db, I at) {
  auto day = bj(at).substr(0, 8);
  for (auto s : {"103000", "113000", "143000", "150500"}) {
    Timed t(untilMs(day + s));
    if (t.supported() && at >= t.cutoff && at < t.cutoff + 600000 &&
        exists(db.event(t)))
      return t;
  }
  return nullopt;
}
// A restart may finish a previously committed publication. It must never
// recompute a missed point, replace newer confirmed information or reopen a
// different strategy's decision. Work is bounded by the same expiry as resume.
optional<Timed> interrupted(const Path &p, Archive &db, I at) {
  auto t = recoverable(db, at);
  if (!t)
    return nullopt;
  if (SCOPE == "forward") {
    auto packet = db.read(db.dir / "sealed" / (t->point() + ".json"));
    auto &h = packet.at("feed").at("header07");
    check(h.at("sequence").is_number_integer() && h.at("sequence") >= 0 &&
          h.at("sequence") <= 30000);
    if (exists(p.source / "funds/events" /
               receiptName(h.at("sequence").get<I>() + 1)))
      return nullopt;
    auto confirmed = p.state / "public/confirmed.json";
    if (exists(confirmed) &&
        verified(confirmed).at("receipt") != h.at("head_sha256"))
      return nullopt;
  }
  auto dest = p.state / "public/current.json";
  if (exists(dest)) {
    auto view = verified(dest);
    auto saved = integer(view, "generated_ms");
    if (saved >= t->cutoff) {
      auto event = db.read(db.event(*t));
      const auto issued = integer(event, "sealed_ms");
      if (saved > issued ||
          (saved == issued && !exists(p.state / "public/failed.json")))
        return nullopt;
    }
  }
  return t;
}
void monotonic(const Path &p, I at) {
  auto path = p.state / "clock.json";
  if (exists(path)) {
    auto old = verified(path);
    check(integer(old, "last_ms") <= at && old.at("scope") == SCOPE);
  }
  save(path, {{"last_ms", at}, {"scope", SCOPE}}, true);
}
I allowance(I at, bool training) {
  I span = training ? 180000 : 60000;
  string d = bj(at).substr(0, 8);
  if (marketDay(d) == true) {
    for (auto slot : {"103000", "113000", "143000", "150500"}) {
      I delta = untilMs(d + slot) - at;
      if (delta > -5000)
        span = min<I>(span, max<I>(0, delta - 5000));
    }
  }
  return span;
}
string command(I at, const J &g, string &slot) {
  Timed t(at);
  if (t.supported())
    return "decide";
  auto d = floor<days>(stamp(t.day, true));
  auto active = idx::cn_session(d);
  if (active == true)
    for (auto candidate : {"1030", "1130", "1430", "1505"}) {
      auto until = untilMs(t.day + candidate + "00") - at;
      if (until > 0 && until <= 120000) {
        slot = candidate;
        return "prepare";
      }
    }
  if (active.has_value() && g.at("auto_train") == true && t.slot >= "180000" &&
      t.slot < "190000") {
    if (weekday(d).iso_encoding() >= 6 && g.at("auto_publish") == true)
      return "roll";
    return "stage";
  }
  return "sync";
}
// A read-only timetable for the host service manager. No timers, cron jobs,
// future approval times, or mutable overrides of the actual system clock.
J agenda(const Path &p, const J &g, I at) {
  string day = bj(at).substr(0, 8);
  auto open = marketDay(day);
  check(open.has_value());
  auto dates = calendarGate(p, g, at, day, day);
  auto events = J::array();
  auto put = [&](I deadline, string intent) {
    events.push_back(
        {{"at", bj(deadline)}, {"action", intent}, {"future", at < deadline}});
  };
  if (*open)
    for (auto k : {"103000", "113000", "143000", "150500"}) {
      auto t = untilMs(day + k);
      put(t - 110000, "prepare");
      put(t - 35000, "prepare");
      put(t, "decide");
      events.back()["publication_check"] = bj(t + 7000);
      events.back()["latest_restore_exclusive"] = bj(t + 600000);
    }
  auto evening = untilMs(day + "180500");
  string slot;
  put(evening, command(evening, g, slot));
  return {{"scope", SCOPE},          {"as_of", bj(at)},
          {"zone", "Asia/Shanghai"}, {"market_open", *open},
          {"calendar", dates},       {"events", events}};
}
} // namespace c5
