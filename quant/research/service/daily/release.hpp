#pragma once
#include "delivery.hpp"
namespace c5 {
bool gone(const Path &p, const string &hash) {
  check(sha(hash));
  if (exists(p.state / "revoked" / hash))
    return true;
  auto marker = p.state / "public/withdrawn.json";
  if (!exists(marker))
    return false;
  return verified(marker).at("versions").contains(hash);
}
void revoke(const Path &p, const string &hash, I at) {
  check(sha(hash));
  auto history = p.state / "public/withdrawn.json";
  J d = exists(history) ? verified(history) : J{{"versions", J::object()}};
  if (!d.at("versions").contains(hash)) {
    check(d.at("versions").size() < 4096);
    d["versions"][hash] = at;
    // Publish the block first. A crash before recording the private copy
    // cannot restore a previously exposed model or its comparison column.
    save(history, d, true, true);
  }
  if (!exists(p.state / "revoked" / hash))
    save(p.state / "revoked" / hash, {{"version", hash}, {"withdrawn_ms", at}});
}
bool relevant(const J &m, const J &cfg) {
  return m.at("rule") == RULE && m.at("scope") == SCOPE &&
         m.at("series") == universe(cfg) && m.at("plan") == PLAN &&
         m.at("ids") == cfg.at("ids");
}
J promote(const Path &p, const J &cfg, const J &g, const J &m, I at,
          I expires = 0) {
  checkGrant(g, cfg, at);
  check(g.at("auto_train") == true && g.at("auto_publish") == true &&
        relevant(m, cfg) && !gone(p, label(m, "hash")));
  string start = label(m, "from").substr(0, 8), prev = plusDay(start, -7);
  auto day = bj(at).substr(0, 8);
  check(mono(start) == start && start == plusDay(mono(day), 7) &&
        day >= plusDay(prev, 5) && day < start);
  check(bj(integer(m, "sealed_ms")) >= prev + "000000" &&
        integer(m, "sealed_ms") <= at &&
        integer(m, "training_ms") <= integer(m, "sealed_ms"));
  check(m.at("ready") >= integer(g, "minimum_ready") &&
        m.at("window_end") == m.at("max_day") &&
        m.at("missing_tail_sessions") == 0 && m.at("max_day") == lastClose(at));
  auto ver = label(m, "hash");
  check(m == verified(family(p, start, label(m, "id")) / "manifest.json"));
  for (auto &[code, _] : cfg.at("roster").items()) {
    withinBudget();
    part(p, m, code);
  }
  if (SCOPE == "forward") {
    at = ms();
    check(expires > at && g == load(p.source / "selection-grant.json"));
  }
  check(bj(at) < start + "000000");
  checkGrant(g, cfg, at);
  auto folder = p.state / "released" / start;
  auto path = folder / (ver + ".json");
  J next = {
      {"approved_ms", at},       {"policy", hashOf(g)},    {"rule", RULE},
      {"series", universe(cfg)}, {"model", ver},           {"id", m.at("id")},
      {"from", m.at("from")},    {"until", m.at("until")}, {"scope", SCOPE}};
  if (!exists(path))
    save(path, next);
  auto proof = verified(path);
  check(proof.at("policy") == hashOf(g) && proof.at("model") == ver);
  return proof;
}
J effective(const Path &p, const J &cfg, const J &g, string week, I at) {
  checkGrant(g, cfg, at);
  check(mono(week) == week);
  auto dir = p.state / "released" / week;
  if (!exists(dir))
    return nullptr;
  vector<pair<I, fs::path>> choices;
  for (auto &f : fs::directory_iterator(dir)) {
    if (f.path().extension() != ".json")
      continue;
    auto version = f.path().stem().string();
    if (gone(p, version))
      continue;
    auto proof = verified(f.path());
    if (proof.at("policy") != hashOf(g) || proof.at("series") != universe(cfg))
      continue;
    auto when = integer(proof, "approved_ms");
    check(version == label(proof, "model") && when <= at &&
          bj(when) >= plusDay(week, -7) + "000000" &&
          bj(when) < week + "000000");
    choices.emplace_back(when, f.path());
  }
  check(choices.size() <= 32);
  if (choices.empty())
    return nullptr;
  auto proof = verified(max_element(choices.begin(), choices.end())->second);
  auto m = verified(family(p, week, label(proof, "id")) / "manifest.json");
  check(m.at("hash") == proof.at("model") && relevant(m, cfg) &&
        integer(m, "sealed_ms") <= integer(proof, "approved_ms"));
  check(m.at("from") == week + "000000" &&
        m.at("until") == plusDay(week, 7) + "000000" &&
        m.at("id") == proof.at("id"));
  m["approved_ms"] = proof.at("approved_ms");
  m["approval"] = proof.at("hash");
  return m;
}
struct Package {
  J model, styles = J::object();
};
Package unpack(const Path &p, const J &cfg, const J &m, const J &prev) {
  Package pkg;
  if (m.is_null())
    return pkg;
  check(relevant(m, cfg) && !gone(p, label(m, "hash")));
  if (!prev.is_null())
    check(relevant(prev, cfg) && prev.at("until") == m.at("from") &&
          !gone(p, label(prev, "hash")));
  pkg.model = m;
  pkg.model["fits"] = J::object();
  for (auto &[code, _] : cfg.at("roster").items()) {
    auto fit = part(p, m, code);
    if (!fit.contains("cls"))
      continue;
    auto last = prev.is_null() ? J() : part(p, prev, code);
    pkg.styles[code] = fitView(fit, last);
    pkg.model["fits"][code] = move(fit);
  }
  return pkg;
}
void check10(const Path &p, const J &envelope) {
  if (SCOPE != "forward")
    return;
  auto root = p.source / "indices";
  auto head = load(root / "inbox/head.json");
  check(envelope.at("sequence") == head.at("sequence") &&
        envelope.at("head_sha256") == head.at("sha256") &&
        envelope.at("grant_sha256") ==
            hash256(readFile(root / "authorization.json")) &&
        envelope.at("identity_sha256") ==
            hash256(readFile(p.state / "identity.json")));
}
J contract10(const Path &p, const J &env, const J &cfg, const Timed &t, I at) {
  check(contract(env, "ml10.c5.v1", universe(cfg), t.day, at) &&
        env.at("status") == "ready" && env.at("ids") == cfg.at("ids"));
  check(env.at("slot") == t.slot.substr(0, 4) &&
        env.at("cutoff_ms") == t.cutoff);
  check10(p, env);
  integrity(env.at("indices"));
  return env.at("indices");
}
J feedAt(const Path &p, const J &cfg, const Timed &t, const J &funds,
         const J &index, const J &quotes, I at, I sequence) {
  check(t.supported() && bj(at).substr(0, 8) == t.day && at < t.cutoff);
  auto series = universe(cfg);
  J feed = {{"authorized", true},   {"scope", SCOPE},    {"series", series},
            {"sequence", sequence}, {"received_ms", at}, {"validated_ms", at},
            {"funds", J::object()}};
  if (!funds.is_null()) {
    check(contract(funds, "ml07.c5.v1", series, t.day, at) &&
          funds.at("roster_hash") == LIST);
    integrity(funds);
    feed["fund_version"] = funds.at("version");
    for (auto &[code, r] : funds.at("funds").items()) {
      check(cfg.at("roster").contains(code));
      if (!r.contains("anchor"))
        continue;
      auto &a = r.at("anchor");
      check(a.at("day") < t.day && sha(label(a, "version")) &&
            integer(a, "visible_ms") <= at);
      val(a, "value");
      feed["funds"][code]["anchor"] = a;
      if (r.contains("actions") &&
          integer(r.at("actions"), "expires_ms") > t.cutoff)
        feed["funds"][code]["actions"] = r.at("actions");
    }
  }
  if (!index.is_null())
    try {
      feed["indices"] = contract10(p, index, cfg, t, at);
      feed["index_header"] = index;
      feed["index_header"].erase("indices");
    } catch (...) {
      feed.erase("indices");
      feed["index_state"] = "unverified";
    }
  if (!quotes.is_null())
    try {
      check(contract(quotes, "ml04.c5.v1", series, t.day, at) &&
            quotes.at("slot") == t.slot.substr(0, 4));
      integrity(quotes);
      for (auto &[code, r] : quotes.at("funds").items()) {
        if (!cfg.at("roster").contains(code))
          continue;
        if (feed["funds"].contains(code) && r.contains("expires_ms"))
          feed["funds"][code]["trade"] = r;
      }
      feed["trade_version"] = quotes.at("version");
    } catch (...) {
      for (auto &v : feed["funds"])
        v.erase("trade");
      feed["trade_state"] = "unverified";
    }
  feed["version"] = hash256(feed.dump());
  return feed;
}
void prepare(Archive &db, const J &cfg, const J &g, const Timed &t, J feed,
             I at) {
  check(t.supported() && at < t.cutoff && integer(feed, "validated_ms") <= at &&
        feed.at("series") == db.series);
  checkGrant(g, cfg, t.cutoff);
  auto extras = db.body();
  extras["point"] = t.point();
  extras["generation"] = db.generation();
  extras["policy"] = hashOf(g);
  extras["feed"] = move(feed);
  extras["recent"] = traces(db, t);
  withinBudget();
  db.prepare(t, at);
  if (SCOPE == "forward")
    at = ms();
  check(at < t.cutoff && db.generation() == label(extras, "generation"));
  extras["ready_ms"] = at;
  withinBudget();
  db.save(db.dir / "sealed" / (t.point() + ".json"), move(extras), true);
}
} // namespace c5
