#pragma once
#include "quotes.hpp"
#include "release.hpp"
#include "schedule.hpp"
namespace c5 {
void header07(const Path &p, const J &g, const J &doc, I at) {
  if (SCOPE != "forward")
    return;
  check(doc.at("identity_hash") ==
        hash256(readFile(p.state / "identity.json")));
  auto db = p.source / "funds";
  check(doc.at("policy_hash") == hash256(readFile(db / "policy.json")));
  auto grant = load(db / "policy.json");
  check(grant.at("scope") == "forward" && grant.at("authorized") == true &&
        grant.at("derive") == true && grant.at("display") == true);
  check(grant.at("series") == g.at("series") &&
        grant.at("roster_hash") == LIST);
  check(integer(grant, "not_before_ms") <= at &&
        integer(grant, "expires_ms") > at);
  check(doc.at("sequence").is_number_integer());
  I seq = doc.at("sequence");
  check(seq >= 0 && seq <= 30000 &&
        !exists(db / "events" / receiptName(seq + 1)));
  if (seq > 0) {
    auto last = load(db / "events" / receiptName(seq));
    integrity(last);
    check(last.at("version") == doc.at("head_sha256"));
  } else
    check(doc.at("head_sha256") == string(64, '0'));
  string day = bj(at).substr(0, 8);
  checkEnvelopeCalendar(p, g, doc, calendarGate(p, g, at, day, day), at);
}
void take07(const Path &p, const J &g, const J &doc, const Book &book, I at) {
  header07(p, g, doc, at);
  check(doc.at("sequence") == book.count && doc.at("head_sha256") == book.head);
  if (doc.contains("latest_nav")) {
    auto &latest = doc.at("latest_nav");
    check(latest.is_object());
    for (auto &[code, item] : latest.items()) {
      auto &all = book.updated.at(code);
      auto day = label(item, "day");
      auto &record = all.at(day);
      check(record.confirmed && item.at("same_unit") == record.sameUnit &&
            item.at("unit") == "CNY_per_share" && marketDay(day).has_value() &&
            item.at("session") == *marketDay(day));
      check(integer(item, "validated_ms") == record.at &&
            item.at("version") == record.version);
      check(positive(label(item, "nav")) == record.value &&
            val(item, "value") == record.value);
    }
  }
}
void receipt07(J &feed, const J &doc) {
  auto &h = feed["header07"];
  for (auto k : {"identity_hash", "policy_hash", "sequence", "head_sha256",
                 "calendar_versions", "calendar_approval_sha256"})
    h[k] = doc.at(k);
}
// 07 may export only the prior exchange close. Compare against all
// validated observations and never silently ignore a later civil-date NAV.
void reconcile(const Book &book, J &feed, const Timed &t, I at) {
  for (const auto &[code, observations] : book.updated) {
    auto cursor = observations.upper_bound(t.day);
    while (cursor != observations.begin()) {
      --cursor;
      const auto &[day, r] = *cursor;
      if (r.at > at)
        continue;
      auto &item = feed["funds"][code];
      if (item.is_null())
        item = J::object();
      check(item.is_object());
      if (!r.confirmed) {
        for (auto key : {"anchor", "actions", "trade"})
          item.erase(key);
        item["barrier"] = "unverified_unit";
        item["retracted"] = true;
        break;
      }
      check(r.value > 0 && isfinite(r.value) && sha(r.version) &&
            bj(r.at).substr(0, 8) >= day);
      J v = {{"day", day},
             {"visible_ms", r.at},
             {"version", r.version},
             {"value", r.value}};
      if (day == t.day) {
        item["confirmed_today"] = v;
        item.erase("actions");
        if (!r.sameUnit)
          item.erase("trade");
        break;
      }
      if (item.contains("anchor")) {
        auto &old = item.at("anchor");
        check(old.at("day") <= day);
        if (old.at("day") == day)
          check(old.at("version") == v.at("version") &&
                old.at("value") == v.at("value"));
      }
      item["anchor"] = v;
      auto barrier = anchorBarrier(day);
      if (!r.sameUnit)
        barrier = "unverified_unit";
      if (!barrier.empty()) {
        item["barrier"] = barrier;
        // No same-interval action / factor proof. Do not quote a nominal
        // difference against an unverified pre/post-event basis.
        item.erase("actions");
        item.erase("trade");
      }
      break;
    }
  }
}
void barriers(const J &feed, J &event) {
  for (auto &[code, r] : feed.at("funds").items()) {
    if (!r.contains("barrier") || r.contains("confirmed_today"))
      continue;
    auto &v = event.at("funds").at(code);
    check(!v.contains("cls") && !v.contains("price") && !v.contains("score"));
    v["barrier"] = r.at("barrier");
    v["nav"] = "input_missing";
    v["direction"] = "input_missing";
    v["nav_eligible"] = v["direction_eligible"] = false;
  }
}
void disclosed(Archive &db, const Timed &t, J &feed) {
  auto path = db.dir / "labels" / (t.day + ".json");
  if (!exists(path))
    return;
  auto observations = db.read(path);
  for (auto &[code, r] : observations.at("funds").items()) {
    auto clock = integer(r, "known_ms");
    if (clock > t.cutoff)
      continue;
    auto &item = feed["funds"][code];
    if (item.is_null())
      item = J::object();
    check(item.is_object());
    if (item.value("retracted", false))
      continue;
    item.erase("actions");
    item["disclosed"] = true;
    if (!item.contains("confirmed_today"))
      item["confirmed_today"] = {{"day", t.day},
                                 {"value", positive(label(r, "nav"))},
                                 {"visible_ms", clock},
                                 {"version", r.at("version")}};
  }
}
void applyDisclosures(const J &feed, J &event, const Timed &t) {
  for (auto &[code, v] : feed.at("funds").items()) {
    if (!v.contains("confirmed_today") && !v.value("disclosed", false))
      continue;
    auto &r = event.at("funds").at(code);
    check(!r.contains("cls"));
    const auto &obs = v.at("confirmed_today");
    check(obs.at("day") == t.day && integer(obs, "visible_ms") <= t.cutoff &&
          sha(label(obs, "version")));
    r["anchor"] = val(obs, "value");
    r["anchor_day"] = t.day;
    r["anchor_version"] = obs.at("version");
    r["barrier"] = "disclosed";
    r["nav"] = "disclosed";
    r["nav_eligible"] = false;
    r["direction"] = "disclosed";
    r["direction_eligible"] = false;
  }
}
void attachPolicy(const Path &p, const J &g, J &view, I &deadline) {
  if (SCOPE != "forward")
    return;
  check(g == load(p.source / "selection-grant.json") &&
        g.at("allow_confirmed_display") == true);
  auto permission = [&](const string &name, const string &path) {
    auto bytes = readFile(p.source / path);
    check(!bytes.empty() && bytes.size() <= 65536);
    view["grants"][name] = hash256(bytes);
    return J::parse(bytes);
  };
  const auto funds = permission("funds", "funds/policy.json");
  check(funds.at("authorized") == true && funds.at("display") == true &&
        funds.at("derive") == true && funds.at("series") == g.at("series"));
  deadline = min(deadline, integer(funds, "expires_ms"));
  if (view.contains("model")) {
    deadline = min(deadline,
                   integer(permission("indices", "indices/authorization.json"),
                           "expires_ms"));
  }
  bool price = false;
  for (auto &f : view["funds"])
    if (f.contains("price"))
      price = true;
  if (price) {
    auto q = permission("trades", "trades/grant.json");
    check(q.at("allow_price_display") == true &&
          q.at("allow_derived_display") == true);
    deadline = min(deadline, integer(q, "expires_ms"));
  }
  check(deadline > ms());
  view["permit_sha256"] = hash256(readFile(p.source / "selection-grant.json"));
  view["calendar_version"] = label(g, "calendar_approval_sha256");
  auto attribution = label(g, "source_name");
  check(attribution.size() <= 130);
  view["source"] = attribution;
}
J sanctioned(const Path &p, const J &g, J view) {
  I deadline = integer(g, "expires_ms");
  attachPolicy(p, g, view, deadline);
  view["permitted_until_ms"] = deadline;
  return view;
}
// A fallback carries neither quotes nor historical judgement, scores or
// predictions. Only a new verified 07 export may replace the saved NAV.
void fallback(const Path &p, const J &cfg, const J &base, const J &g,
              const Book &book, const J &source) {
  if (SCOPE != "forward")
    return;
  auto at = ms();
  take07(p, g, source, book, at);
  auto page = reference(p, cfg, base, book, nullptr, at);
  page["receipt"] = book.head;
  auto safe = sanctioned(p, g, move(page));
  auto target = p.state / "public/confirmed.json";
  // A newly accepted NAV or correction invalidates the prior decision view.
  // Do not leave it available until the normal ten-minute expiry. If the
  // worker stops here the reader can serve only the confirmed projection.
  bool changed = true;
  if (exists(target)) {
    try {
      changed = verified(target).at("receipt") != book.head;
    } catch (...) {
      changed = true;
    }
  }
  if (changed)
    save(p.state / "public/failed.json", {{"blocked_ms", ms()}}, true, true);
  save(target, move(safe), true, true);
}
void mark(const Path &p, string action, string status) {
  if (!set<string>{"sync", "init", "identity", "run", "stage", "roll",
                   "prepare", "recover", "decide", "withdraw", "quotes",
                   "agenda", "audit"}
           .contains(action))
    action = "invalid";
  auto now = ms();
  auto path = p.state / "status" / bj(now).substr(0, 8);
  auto seqno = seq(path);
  save(path / (to_string(seqno) + ".json"), {{"observed_ms", now},
                                             {"status", status},
                                             {"command", action},
                                             {"rule", RULE},
                                             {"scope", SCOPE}});
}
} // namespace c5
