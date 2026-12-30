#pragma once
#include "resume.hpp"
namespace c5 {
Archive journal(const Path &p, const J &cfg) {
  auto series = universe(cfg);
  return {p.state / "archive" / series, series};
}
void expose(const Path &p, J page, I permitted) {
  page["permitted_until_ms"] = permitted;
  save(p.state / "public/current.json", move(page), true, true);
}
void refuse(const Path &p) {
  save(p.state / "public/failed.json", {{"blocked_ms", ms()}}, true, true);
}
void accept(const Path &p) { fs::remove(p.state / "public/failed.json"); }
void stampChanges(const Path &p, const J &g, J &feed) {
  if (SCOPE != "forward")
    return;
  auto funds = p.source / "funds";
  feed["policy_hash"] = hash256(readFile(funds / "policy.json"));
  feed["inputs"] = hashOf(g);
  if (feed.contains("trade_version"))
    feed["trades_hash"] = hash256(readFile(p.source / "trades/grant.json"));
}
void finalEvidence(const Path &p, const J &g, J &feed, const Timed &t) {
  if (SCOPE != "forward")
    return;
  check(feed.at("inputs") == hashOf(g) &&
        feed.at("policy_hash") ==
            hash256(readFile(p.source / "funds/policy.json")));
  header07(p, g, feed.at("header07"), t.at);
  auto p7 = load(p.source / "funds/policy.json");
  check(p7.at("authorized") == true && integer(p7, "expires_ms") > t.at);
  if (feed.contains("indices"))
    try {
      check10(p, feed.at("index_header"));
      checkEnvelopeCalendar(p, g, feed.at("index_header"),
                            checkSlot(p, g, t, ms()), ms());
    } catch (...) {
      feed.erase("indices");
      feed["index_state"] = "input_changed";
    }
  if (feed.contains("trade_version"))
    try {
      auto path = p.source / "trades";
      check(feed.at("trades_hash") == hash256(readFile(path / "grant.json")));
      auto grant = load(path / "grant.json");
      check(grant.at("series") == feed.at("series") &&
            grant.at("allow_derived_display") == true &&
            grant.at("allow_price_display") == true &&
            integer(grant, "expires_ms") > t.at);
      auto latest = load(path / (t.slot.substr(0, 4) + ".json"));
      integrity(latest);
      check(latest.at("version") == feed.at("trade_version"));
    } catch (...) {
      for (auto &v : feed.at("funds"))
        v.erase("trade");
      feed["trade_state"] = "input_changed";
    }
}
void screenState(J &doc, const J &feed, const Timed &t) {
  I nav = t.cutoff + 600000;
  if (feed.contains("indices"))
    for (auto &row : feed.at("indices").at("columns"))
      nav = min(nav, integer(row, "expires_ms"));
  for (auto &f : doc.at("funds")) {
    auto c = label(f, "code");
    if (!feed.at("funds").contains(c))
      continue;
    auto &src = feed.at("funds").at(c);
    if (src.contains("actions"))
      f["nav_until_ms"] = min(nav, integer(src.at("actions"), "expires_ms"));
    if (f.contains("price"))
      f["price_until_ms"] =
          min(t.cutoff + 600000, integer(src.at("trade"), "expires_ms"));
  }
}
J decide(const Path &p, const J &cfg, const J &g, const Timed &t,
         optional<I> paperClock = {}) {
  check(SCOPE != "local" && t.supported() && (!paperClock || SCOPE == "paper"));
  checkGrant(g, cfg, t.at);
  checkSlot(p, g, t, t.at);
  auto db = journal(p, cfg);
  if (SCOPE == "forward" && exists(db.event(t)))
    return resume(p, db, t, g, ms());
  check(!exists(db.event(t)));
  auto extras = db.read(db.dir / "sealed" / (t.point() + ".json"));
  check(extras.at("generation") == db.generation() &&
        extras.at("point") == t.point() &&
        integer(extras, "ready_ms") < t.cutoff &&
        extras.at("policy") == hashOf(g));
  auto feed = move(extras.at("feed"));
  finalEvidence(p, g, feed, t);
  disclosed(db, t, feed);
  auto week = mono(t.day);
  auto m = effective(p, cfg, g, week, t.at);
  J prev;
  if (!m.is_null())
    prev = effective(p, cfg, g, plusDay(week, -7), t.at);
  auto pack = unpack(p, cfg, m, prev);
  string proof;
  auto hs = db.restore(t, proof);
  auto outcome = compute(cfg, feed, pack.model, t, db.series, hs);
  auto &event = outcome.event;
  applyDisclosures(feed, event, t);
  barriers(feed, event);
  separate(event);
  event["prepared"] = proof;
  event["packet"] = extras.at("hash");
  event["policy"] = hashOf(g);
  if (g.at("publish_forecasts") != true) {
    for (auto &v : event.at("funds")) {
      if (v.contains("cls")) {
        v["internal_nav"] = v.at("nav");
        v["internal_side"] = v.at("direction");
        v["nav"] = "unqualified";
        if (v.contains("price"))
          v["direction"] = "unqualified";
        v["nav_eligible"] = v["direction_eligible"] = false;
      }
    }
  }
  event["sealed_ms"] = paperClock.value_or(ms());
  check(integer(event, "sealed_ms") >= t.at);
  check(integer(event, "sealed_ms") < t.cutoff + 5000);
  if (SCOPE == "forward") {
    check(g == load(p.source / "selection-grant.json"));
    checkGrant(g, cfg, ms());
  }
  if (!m.is_null())
    check(!gone(p, label(m, "hash")));
  auto page = fromEvent(cfg, event, m, pack.styles, extras.at("recent"),
                        event.at("sealed_ms"));
  if (SCOPE == "forward")
    page["receipt"] = feed.at("header07").at("head_sha256");
  if (!prev.is_null())
    page["prior_model"] = prev.at("hash");
  screenState(page, feed, t);
  precommit(db, t, event, sanctioned(p, g, page));
  if (SCOPE == "forward") {
    auto now = ms();
    check(now >= integer(event, "sealed_ms") && now < t.cutoff + 5000);
  }
  db.save(db.event(t), event);
  return resume(p, db, t, g, paperClock.value_or(ms()));
}
struct Source {
  J funds, index, quotes;
  Book book;
  bool ready07 = false, ready10 = false;
  J flags = J::object();
};
Source sync(const Path &p, const J &cfg, const J &g, optional<Timed> t,
            bool training) {
  auto db = journal(p, cfg);
  Source s;
  try {
    check(sync07(p, g));
    s.book = chain(p, cfg, db.series, ms());
    s.funds = fresh07(p, g, ms());
    take07(p, g, s.funds, s.book, ms());
    ingest(db, p, cfg, g, s.book, s.funds, ms());
    fallback(p, cfg, baseOf(p), g, s.book, s.funds);
    s.ready07 = true;
  } catch (...) {
    s.funds = nullptr;
    s.flags["funds"] = "failed";
  }
  try {
    check(sync10(p, g));
    if (t)
      s.index = fresh10(p, g, "prepare", t->slot.substr(0, 4));
    else if (training)
      s.index = fresh10(p, g, "history", lastClose(ms()));
    s.ready10 = true;
  } catch (...) {
    s.index = nullptr;
    s.flags["indices"] = "failed";
  }
  if (t)
    try {
      s.quotes = latestQuotes(p, cfg, *t, ms());
    } catch (...) {
      s.quotes = nullptr;
      s.flags["trades"] = "missing";
    }
  return s;
}
J live(const Path &p, const J &cfg, const J &base, const J &g, string cmd,
       string slot) {
  auto wall = ms();
  checkGrant(g, cfg, wall);
  auto ident = makeIdentity(p, cfg);
  auto db = journal(p, cfg);
  if (cmd == "agenda")
    return agenda(p, g, wall);
  if (cmd == "run") {
    cmd = command(wall, g, slot);
    if (cmd == "sync") {
      if (auto t = interrupted(p, db, wall)) {
        auto restored = resume(p, db, *t, g, wall);
        return {{"scope", SCOPE},
                {"command", "recover"},
                {"recovered", restored.at("clock")}};
      }
    }
  }
  if (cmd == "recover") {
    auto t = recoverable(db, wall);
    if (t) {
      auto view = resume(p, db, *t, g, wall);
      return {{"recovered", view.at("clock")}, {"scope", SCOPE}};
    }
    cmd = "sync";
  }
  J result = {{"scope", SCOPE}, {"series", db.series}, {"command", cmd}};
  if (cmd == "init")
    return ident;

  if (cmd == "decide") {
    auto page = decide(p, cfg, g, Timed(wall));
    result["decision"] = page.at("clock");
    return result;
  }
  bool training = cmd == "stage" || cmd == "roll";
  check(training || cmd == "sync" || cmd == "prepare");
  auto room = allowance(ms(), training);
  if (room < 1000) {
    result["status"] = "blocked";
    result["reason"] = "decision_window";
    return result;
  }
  workUntil = steady_clock::now() + milliseconds(room);
  optional<Timed> target;
  if (cmd == "prepare") {
    auto cutoff = untilMs(bj(wall).substr(0, 8) + slot + "00");
    target = Timed(cutoff);
    check(target->supported() && wall < cutoff);
    checkSlot(p, g, *target, wall);
  }
  auto s = sync(p, cfg, g, target, training);
  result["receipts"] = s.book.count;
  result["flags"] = s.flags;
  if (!s.ready07) {
    refuse(p);
    result["status"] = "blocked";
    return result;
  }
  if (target) {
    auto at = ms();
    if (!s.index.is_null())
      try {
        checkEnvelopeCalendar(p, g, s.index, checkSlot(p, g, *target, at), at);
      } catch (...) {
        s.index = nullptr;
        result["flags"]["indices"] = "calendar_conflict";
      }
    auto feed = feedAt(p, cfg, *target, s.funds, s.index, s.quotes, at, at);
    reconcile(s.book, feed, *target, at);
    receipt07(feed, s.funds);
    stampChanges(p, g, feed);
    feed.erase("version");
    feed["version"] = hash256(feed.dump());
    prepare(db, cfg, g, *target, move(feed), ms());
    result["ready"] = target->point();
    return result;
  }
  if (training) {
    if (!s.ready10 || g.at("auto_train") != true) {
      result["status"] = "blocked";
      return result;
    }
    check10(p, s.index);
    auto day = lastClose(ms());
    auto days = calendar(day);
    check(days.size() == 252);
    auto first = priorDay(Timed(untilMs(days[0] + "150500")));
    first = priorDay(Timed(untilMs(first + "150500")));
    auto expected = calendarGate(p, g, ms(), first, day);
    calendarGate(p, g, ms(), day, plusDay(mono(bj(ms()).substr(0, 8)), 13));
    checkEnvelopeCalendar(p, g, s.index, expected, ms());
    auto panel = values(s.index, day, cfg, ms());
    auto candidate = stage(p, cfg, base, s.book, panel, ms());
    result["fit"] = candidate.at("stats");
    result["candidate"] = candidate.at("hash");
    result["window_end"] = candidate.at("window_end");
    result["last_features_day"] = candidate.at("max_day");
    result["missing_tail_sessions"] = candidate.at("missing_tail_sessions");
    if (cmd == "roll") {
      if (panel.high != day) {
        result["status"] = "blocked";
        result["flags"]["indices"] = "incomplete_history_tail";
        return result;
      }
      check(g == load(p.source / "selection-grant.json"));
      check10(p, s.index);
      take07(p, g, s.funds, s.book, ms());
      check(integer(s.index, "expires_ms") > ms());
      auto ack =
          promote(p, cfg, g, candidate, ms(), integer(s.index, "expires_ms"));
      result["release"] = ack.at("hash");
    }
  } else {
    auto current = p.state / "public/current.json";
    auto at = ms();
    J old;
    if (exists(current))
      try {
        old = verified(current);
      } catch (...) {
      }
    if (old.is_null() || old.at("mode") == "reference" ||
        integer(old, "generated_ms") + 600000 < at ||
        old.value("receipt", string{}) != s.book.head ||
        exists(p.state / "public/failed.json")) {
      auto fallback = verified(p.state / "public/confirmed.json");
      save(current, move(fallback), true, true);
      accept(p);
    }
  }
  return result;
}
J research(const Path &p) {
  auto base = bootstrap(p);
  auto cfg = profile(base);
  auto ident = makeIdentity(p, cfg);
  auto panel = localPanel(p, ms());
  auto book = chain(p, cfg, label(ident, "series"), ms());
  auto candidate = stage(p, cfg, base, book, panel, ms());
  auto page = reference(p, cfg, base, book, candidate, ms());
  expose(p, move(page), integer(candidate, "sealed_ms") + 14LL * 86400000);
  accept(p);
  return {{"scope", SCOPE},
          {"records", base.at("nav_count")},
          {"nav_days", base.at("dates")},
          {"receipts", book.count},
          {"index_days", panel.points.size()},
          {"training_end", candidate.at("max_day")},
          {"fit", candidate.at("stats")},
          {"start", candidate.at("from")},
          {"sealed", candidate.at("release")},
          {"candidate", candidate.at("hash")},
          {"series", ident.at("series")}};
}
} // namespace c5
