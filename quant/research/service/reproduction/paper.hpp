#pragma once
// This file is only included in the non-installable paper build. Every
// instrument, model input and timestamp is generated locally for contract QA.
namespace c5 {
int assertions = 0;
void ensure(bool ok, source_location where = source_location::current()) {
  ++assertions;
  if (!ok) {
    cerr << "fixture line " << where.line() << "\n";
    throw runtime_error("test");
  }
}
void reject(auto fn) {
  bool caught = false;
  try {
    fn();
  } catch (...) {
    caught = true;
  }
  ensure(caught);
}
J batch(J doc) {
  doc.erase("version");
  doc["version"] = hash256(doc.dump());
  return doc;
}
string ticker(int i) { return to_string(940000 + i); }
J paperBase() {
  J r = J::object();
  F names = {"成长精选", "价值红利", "稳健均衡", "先进制造",
             "消费升级", "中盘优选", "科技创新", "医疗健康",
             "周期机会", "新兴行业", "高端制造", "绿色动力"};
  for (int i = 0; i < 12; i++) {
    auto kind = i % 2 ? "LOF" : "ETF";
    r[ticker(i)] = {{"name", "模拟" + names[i] + kind},
                    {"kind", kind},
                    {"stratum", "synthetic"}};
  }
  J d = {{"roster", r}};
  d["hash"] = hashOf(d);
  return d;
}
J paperGrant(const J &cfg) {
  return {{"scope", SCOPE},
          {"schema", "ml05.c5.grant.v1"},
          {"series", universe(cfg)},
          {"rule", RULE},
          {"plan", PLAN},
          {"roster_hash", LIST},
          {"approved_ms", untilMs("20240101000000")},
          {"expires_ms", untilMs("20271231000000")},
          {"auto_train", true},
          {"auto_publish", true},
          {"publish_forecasts", true},
          {"enabled", true},
          {"allow_internal", true},
          {"allow_derived_display", true},
          {"minimum_ready", 8},
          {"reference", hash256("non-permission-fixture")}};
}
J quoteRow(I source, I cutoff, bool close, string px) {
  return {{"version", hash256(to_string(source) + px)},
          {"source_ms", source},
          {"available_ms", source + 20},
          {"received_ms", source + 30},
          {"validated_ms", source + 40},
          {"expires_ms", cutoff + 600000},
          {"evidence", close ? "official_final" : "intraday"},
          {"positive_trade", true},
          {"same_unit", true},
          {"unadjusted", true},
          {"volume", 1000},
          {"price", px}};
}
J packet(string schema, const string &series, const Timed &t, I at) {
  return {{"schema", schema},
          {"status", "ready"},
          {"authorized", true},
          {"allow_derived_display", true},
          {"scope", SCOPE},
          {"series", series},
          {"generated_ms", at},
          {"day", t.day},
          {"slot", t.slot.substr(0, 4)},
          {"cutoff_ms", t.cutoff}};
}
J fakeIndex(const J &cfg, const Timed &t) {
  auto x = packet("ml10.c5.v1", universe(cfg), t, t.cutoff - 3100);
  x["ids"] = cfg.at("ids");
  auto prior = priorDay(t);
  J q = {
      {"complete", true}, {"previous_session", prior}, {"columns", J::array()}};
  for (auto &id : ids()) {
    auto lag = id.ends_with(":lag1");
    auto source = lag         ? untilMs(prior + "150000")
                  : t.close() ? untilMs(t.day + "150000")
                              : t.cutoff - 35000;
    auto col = quoteRow(source, t.cutoff, lag || t.close(), "1");
    for (auto k :
         {"positive_trade", "same_unit", "unadjusted", "volume", "price"})
      col.erase(k);
    col["id"] = id;
    col["return"] = .01;
    q["columns"].push_back(col);
  }
  x["indices"] = batch(q);
  return x;
}
J fakeNav(const J &cfg, const Timed &t) {
  auto q = packet("ml07.c5.v1", universe(cfg), t, t.cutoff - 3000);
  q["roster_hash"] = LIST;
  q["first"] = J::array();
  int i = 0;
  for (auto &[code, m] : cfg.at("roster").items()) {
    auto day = priorDay(t);
    if (i == 6)
      day = priorDay(Timed(untilMs(day + "150500")));
    J f = {{"anchor",
            {{"day", day},
             {"value", 1.25},
             {"visible_ms", t.cutoff - 3000000},
             {"version", hash256(day + code)}}},
           {"actions",
            {{"verified", true},
             {"expires_ms", t.cutoff + 1800000},
             {"validated_ms", t.cutoff - 5000},
             {"dividend", 0.},
             {"split", 1.},
             {"version", hash256(day + "action" + code)}}}};
    if (i == 7)
      f.erase("actions");
    if (i != 11)
      q["funds"][code] = f;
    ++i;
  }
  return batch(q);
}
J fakePrices(const J &cfg, const Timed &t) {
  auto q = packet("ml04.c5.v1", universe(cfg), t, t.cutoff - 3000);
  for (int i = 0; i < 12; i++) {
    if (i == 3)
      continue;
    auto px = i == 1    ? "1.242"
              : i == 4  ? "1.2625"
              : i == 10 ? "1.2626"
                        : "1.286";
    auto ts = t.close() ? untilMs(t.day + "150000") : t.cutoff - 25000;
    auto r = quoteRow(ts, t.cutoff, t.close(), px);
    if (i == 5)
      r["expires_ms"] = t.cutoff;
    q["funds"][ticker(i)] = r;
  }
  return batch(q);
}
J fakeTraining(const J &cfg, string last, int round, I at, Book &funds) {
  auto rows = J::array();
  int n = 0;
  for (auto &d : calendar(last)) {
    V x;
    for (int k = 0; k < 12; k++)
      x.push_back(.008 * sin(.271 * n * (k + 1) + .407 * k) +
                  .002 * cos(.041 * n + k));
    auto ts = untilMs(d + "151700");
    rows.push_back({{"end", d + "150000"},
                    {"visible_ms", ts},
                    {"visible", rounded(ts)},
                    {"x", x},
                    {"version", hash256(d + "indices")}});
    for (int i = 0; i < int(cfg.at("roster").size()); i++) {
      if (cfg.at("roster").size() == 12 && i == 9 && n > 99)
        continue;
      auto y = x[0] * (.51 - .018 * round) + .22 * x[2] +
               (.1 + .018 * round) * x[1] + .17 * x[7] +
               .0004 * sin(n * .43 + i);
      funds.updated[ticker(i)][d] = {untilMs(d + "200100"), 1.25, y,
                                     hash256(d + ticker(i)), true};
    }
    ++n;
  }
  funds.head = hash256(last + to_string(round));
  funds.count = round;
  auto env =
      packet("ml10.c5.v1", universe(cfg), Timed(untilMs(last + "150500")), at);
  env["ids"] = ids();
  env["rows"] = rows;
  env["version"] = hash256(rows.dump());
  return env;
}
J labelBatch(const J &cfg, string d, I unlock, double value) {
  J j = {{"authorized", true}, {"day", d}, {"series", universe(cfg)}};
  for (auto &[c, m] : cfg.at("roster").items()) {
    j["funds"][c] = {{"first_visible_ms", unlock - 3000},
                     {"received_ms", unlock - 2000},
                     {"validated_ms", unlock - 1000},
                     {"nav", decimal(value)},
                     {"source_version", hash256(c + d + decimal(value))},
                     {"first_verified", true}};
  }
  return batch(j);
}
const F slots = {"103000", "113000", "143000", "150500"};
void seed(Archive &db, const J &cfg) {
  int k = 0;
  auto sequence = calendar("20261203");
  sequence.erase(sequence.begin(), sequence.end() - 212);
  map<string, History> histories;
  for (auto &d : sequence) {
    bool pending = k == 211 || k == 202;
    for (auto &slot : slots) {
      auto t = untilMs(d + slot);
      auto event = db.body();
      event["point"] = d + slot;
      event["decision_ms"] = t;
      event["sealed_ms"] = t + 150;
      for (int i = 0; i < 12; i++) {
        auto code = ticker(i);
        auto &h = histories[slot + code];
        double nav = 1.2625, anchor = i == 2 ? nav : 1.25;
        auto width = (57. - k * .23) / 10000.;
        J e;
        if (i != 8 || k >= 198)
          e = freezePoint({nav, nav * exp(-width), nav * exp(width)},
                          calibrate(h, t));
        else
          e = {{"nav", "no_release"}, {"nav_eligible", false}};
        e["model_version"] = hash256("synthetic_week_" + mono(d) + code);
        e["anchor"] = anchor;
        e["price_time"] = d + slot;
        auto px = k % 19 == 0   ? "1.265"
                  : k % 13 == 0 ? "1.2628"
                  : k % 7 == 0  ? "1.265"
                  : k % 9 == 0  ? "1.240"
                                : "1.286";
        direction(e, px, "");
        if (e.contains("R"))
          h.prior_risks.push_back(val(e, "R", 0));
        event["funds"][code] = e;
      }
      separate(event);
      db.save(db.event(Timed(t)), event);
    }
    if (!pending) {
      auto actual = 1.2625 * exp((5.7 * sin(k * .214) + 2.0 * cos(k * .71) +
                                  .03 + (k % 19 == 0 ? 28. : 0.)) /
                                 10000);
      auto known = untilMs(d + "201000");
      auto batch = labelBatch(cfg, d, known, actual);
      first(db, batch, cfg, known);
      for (auto &slot : slots)
        for (int i = 0; i < 12; i++) {
          if (i == 8 && k < 198)
            continue;
          auto code = ticker(i);
          auto &h = histories[slot + code];
          auto err = log(actual / 1.2625) * 1e4;
          h.errors.push_back(
              {known, d, label(batch, "version"), err,
               abs(log((i == 2 ? 1.2625 : 1.25) / actual)) * 1e4});
        }
    }
    ++k;
  }
}
J syntheticWeek(const Path &p, const J &cfg, const J &base, const J &g,
                string day, int round) {
  I at = untilMs(day + "120000") + round * 1000;
  Book book;
  auto end = lastClose(at);
  auto env = fakeTraining(cfg, end, round, at - 1000, book);
  auto x = values(env, end, cfg, at);
  auto model = stage(p, cfg, base, book, x, at, at + 300);
  ensure(model.at("stats").at("ok") == 11 &&
         model.at("stats").at("history_short") == 1);
  auto proof = promote(p, cfg, g, model, at + 400);
  ensure(proof.at("model") == model.at("hash"));
  return model;
}
J exercise(const Path &p, const J &cfg, const J &g, Timed t,
           bool expect = true) {
  auto db = journal(p, cfg);
  auto f = fakeNav(cfg, t), i = fakeIndex(cfg, t), quotes = fakePrices(cfg, t);
  auto feed = feedAt(p, cfg, t, f, i, quotes, t.cutoff - 2000, t.cutoff - 2000);
  prepare(db, cfg, g, t, feed, t.cutoff - 1500);
  auto view = decide(p, cfg, g, t, t.at + 123);
  auto &rows = view.at("funds");
  ensure(rows.size() == 12 && view.at("mode") == "decision");
  if (!expect) {
    ensure(!view.contains("model") &&
           rows.at(0).at("nav").at("status") == "no_release");
    return view;
  }
  for (int k = 0; k < 12; k++) {
    auto &r = rows.at(k);
    if (r.at("nav").at("status") != "accepted")
      ensure(r.at("nav").size() == 1 && !r.contains("adjusted_bp"));
  }
  ensure(rows.at(0).at("nav").at("status") == "accepted" &&
         rows.at(0).at("direction") == "premium");
  ensure(rows.at(0).at("nav").contains("empirical") &&
         rows.at(0).contains("nominal_bp") &&
         rows.at(0).contains("adjusted_bp"));
  ensure(rows.at(1).at("direction") == "discount");
  ensure(rows.at(2).at("nav").at("status") == "anchor_better" &&
         rows.at(2).at("direction") == "premium");
  ensure(rows.at(3).at("nav").at("status") == "accepted" &&
         rows.at(3).at("direction") == "price_missing" &&
         !rows.at(3).contains("price"));
  ensure((rows.at(4).at("direction") == "crosses_parity" ||
          rows.at(4).at("direction") == "parity") &&
         !rows.at(4).contains("adjusted_bp"));
  ensure(rows.at(5).at("direction") == "price_expired");
  ensure(rows.at(6).at("nav").at("status") == "expired");
  ensure(rows.at(7).at("nav").at("status") == "input_missing");
  ensure(rows.at(8).at("nav").at("status") == "insufficient_history");
  ensure(rows.at(9).at("nav").at("status") == "no_release");
  ensure(rows.at(10).at("direction") == "abstain");
  ensure(!rows.at(11).contains("anchor") && !rows.at(11).contains("price"));
  auto &recent = rows.at(0).at("recent");
  ensure(recent.at("nav").at("checked") == recent.at("errors").size() &&
         recent.at("nav").contains("mae_bp") &&
         recent.at("direction").contains("correct"));
  auto &pr = recent.at("premium");
  auto &di = recent.at("discount");
  ensure(pr.at("checked").get<int>() + di.at("checked").get<int>() ==
         recent.at("direction").at("checked"));
  ensure(pr.at("answered").get<int>() + di.at("answered").get<int>() ==
         recent.at("direction").at("answered"));
  ensure(pr.at("wrong").get<int>() + di.at("wrong").get<int>() +
             recent.at("direction").at("correct").get<int>() ==
         recent.at("direction").at("checked"));
  ensure(rows.at(8).at("recent").at("premium").at("checked") == 0);
  auto internal = db.read(db.event(t));
  ensure(internal.at("funds").at(ticker(2)).contains("cls"));
  ensure(!internal.at("funds").at(ticker(3)).contains("price"));
  ensure(internal.at("funds").at(ticker(8)).contains("cls"));
  reject([&] { decide(p, cfg, g, t, t.at + 200); });
  return view;
}
void closedDateCases() {
  auto proof = [](const string &date, double v, I visible) {
    return Nav{visible, v, .001, hash256("sample" + date), true};
  };
  for (auto &[before, extra, next] : vector<tuple<string, string, string>>{
           {"20231229", "20231231", "20240102"},
           {"20240628", "20240630", "20240701"},
           {"20261231", "20270103", "20270104"}}) {
    auto t = Timed(untilMs(next + "103000"));
    auto known = untilMs(next + "080000");
    auto c = ticker(5);
    ensure(t.supported() && marketDay(extra) != true);
    ensure(anchorBarrier(extra) ==
           (extra.starts_with("2023") ? "calendar_unknown" : "off_grid"));
    auto v1 = proof(before, 1.01, untilMs(before + "200000")),
         v2 = proof(extra, 1.02, known);
    Book data;
    auto &obs = data.updated[c];
    obs[before] = v1;
    obs[extra] = v2;
    obs[next] = proof(next, 1.03, untilMs(next + "205000"));
    ensure(!alignedPair(obs, obs.find(next)) &&
           !alignedPair(obs, obs.find(extra)));
    auto retired = anchorOf(obs, next, known - 1, true);
    ensure(retired.at("day") == before && retired.at("value") == 1.01);
    auto latest = anchorOf(obs, next, known, true);
    ensure(latest.at("day") == extra && latest.at("value") == 1.02);
    J feed;
    feed["funds"][c] = {{"anchor", retired},
                        {"actions", {{"verified", true}}},
                        {"trade", {{"price", "1.025"}}}};
    reconcile(data, feed, t, known);
    auto &item = feed.at("funds").at(c);
    ensure(item.at("anchor").at("day") == extra &&
           item.at("anchor").at("visible_ms") == known);
    ensure(!item.contains("actions") && !item.contains("trade") &&
           item.at("barrier") == anchorBarrier(extra));
    J event;
    event["funds"][c] = J::object();
    barriers(feed, event);
    auto &row = event.at("funds").at(c);
    ensure(!row.contains("cls") && row.at("nav") == "input_missing" &&
           !row.at("direction_eligible").get<bool>());
    obs.erase(extra);
    ensure(alignedPair(obs, obs.find(next)) == (before != "20231229"));
    if (before == "20261231") {
      ensure(priorDay(t) == before);
      for (auto date : {"20270101", "20270102", "20270103"})
        ensure(marketDay(date) == false);
    }
  }
}
void priceCases(const Path &p, const J &cfg, const J &g) {
  auto t = Timed(untilMs("20261225150500"));
  I at = t.cutoff - 5000;
  auto series = universe(cfg);
  J permit = {{"schema", "ml04.trade.grant.v1"},
              {"scope", SCOPE},
              {"series", series},
              {"source", "contract_04"},
              {"reference", hash256("synthetic only")},
              {"authorized", true},
              {"allow_price_display", true},
              {"allow_derived_display", true},
              {"approved_ms", at - 600000},
              {"expires_ms", at + 86400000}};
  auto policy = p.source / "trades/grant.json";
  atomicJson(policy, permit, false);
  auto row = quoteRow(untilMs("20261225150000"), t.cutoff, true, "1.3600");
  row["raw_sha256"] = hash256("price fixture");
  J batch = {{"schema", "ml04.trade.v1"},
             {"scope", SCOPE},
             {"series", series},
             {"source", "contract_04"},
             {"sequence", 1},
             {"day", t.day},
             {"slot", "1505"},
             {"funds", {{ticker(0), row}}}};
  auto submit = [&](J event, I at) {
    return deliverQuotes(p, cfg, g, event.dump(), at, at + 5);
  };
  auto changed = batch;
  changed["sequence"] = 2;
  reject([&] { submit(changed, at); });
  for (auto k : {"volume", "price", "raw_sha256", "same_unit", "positive_trade",
                 "unadjusted", "available_ms", "source_ms", "evidence",
                 "secret_extra"}) {
    changed = batch;
    auto &v = changed["funds"][ticker(0)];
    if (string(k) == "price")
      v[k] = "0";
    else if (string(k) == "available_ms")
      v[k] = t.cutoff + 1;
    else if (string(k) == "source_ms")
      v[k] = untilMs("20261224150000");
    else if (string(k) == "raw_sha256")
      v[k] = string(64, '0');
    else if (string(k) == "volume")
      v[k] = 0;
    else if (string(k) == "evidence")
      v[k] = "intraday";
    else
      v[k] = false;
    reject([&] { submit(changed, at); });
  }
  ensure(!exists(tradeTip(p, t)));
  auto a = submit(batch, at);
  ensure(a.at("sequence") == 1 && a.at("validated") == 1 &&
         a.at("replay") == false);
  ensure(submit(batch, at + 10).at("replay") == true);
  changed = batch;
  changed["funds"][ticker(0)]["price"] = "1.5";
  reject([&] { submit(changed, at + 10); });
  fs::remove(tradeTip(p, t));
  ensure(submit(batch, at + 20).at("version") == a.at("version"));
  auto latest = latestQuotes(p, cfg, t, at + 30);
  ensure(latest.at("version") == a.at("version") &&
         latest.at("sequence") == 1 &&
         latest.at("funds").at(ticker(0)).at("price") == "1.3600");
  auto next = batch;
  next["sequence"] = 2;
  next["funds"] = J::object();
  ensure(submit(next, at + 40).at("validated") == 0);
  ensure(submit(batch, at + 50).at("replay") == true &&
         latestQuotes(p, cfg, t, at + 55).at("funds").empty());
  reject([&] { submit(next, t.cutoff); });
  permit["allow_price_display"] = false;
  atomicJson(policy, permit, true);
  reject([&] { latestQuotes(p, cfg, t, t.cutoff - 10); });
  ensure(agenda(p, g, at).at("events").size() == 13);
  ensure(agenda(p, g, untilMs("20261226100000")).at("events").size() == 1);
  auto bad = g;
  bad["minimum_ready"] = 0;
  reject([&] { checkGrant(bad, cfg, at); });
}

int paper(fs::path root) {
  closedDateCases();
  ensure(SCOPE == "paper");
  Path p{root, root / "selection"};
  check(!exists(p.state));
  fs::create_directories(p.state);
  auto base = paperBase();
  auto cfg = profile(base);
  auto g = paperGrant(cfg);
  makeIdentity(p, cfg);
  auto db = journal(p, cfg);
  priceCases(p, cfg, g);
  ensure(!above(0, 0) && !above(2, 0) && above(nextafter(2., 3.), 0));
  ensure(!above(9.25, 4.625) && above(9.251, 4.625));
  ensure(ledgerLane(db.series, PRIMARY, "103000") !=
         ledgerLane(db.series, SHADOW, "103000"));
  reject([&] { above(ml08::NA, 1); });
  seed(db, cfg);
  auto synthetic = db.read(db.events("150500") / "20261203.json");
  {
    auto f = synthetic.at("funds").at(ticker(0));
    if (f.contains("cls")) {
      f["price"] = "1.2640";
      f["q"] = 8.;
      f["q_n"] = 126;
      f["hi"] = 1.26251;
      f["lo"] = 1.26249;
      direction(f, "1.2640", "");
      ensure(f.at("direction") == "premium");
      strictSide(f);
      ensure(f.at("direction") == "abstain" &&
             f.at("shadow").at("direction") == "premium");
      f["hi"] = 1.2700;
      direction(f, "1.2655", "");
      ensure(f.at("direction") == "crosses_parity");
      strictSide(f);
      ensure(f.at("direction") == "premium");
      direction(f, "1.2625", "");
      strictSide(f);
      ensure(f.at("direction") == "parity");
      f["q_n"] = 59;
      reject([&] { strictSide(f); });
    }
  }
  auto mixed = synthetic;
  mixed["strategy"] = SHADOW;
  reject([&] { stripe(mixed, db.series, "150500"); });
  reject([&] { stripe(synthetic, db.series, "103000"); });
  exercise(p, cfg, g, Timed(untilMs("20261204150500")), false);
  auto a = syntheticWeek(p, cfg, base, g, "20261205", 1);
  auto b = syntheticWeek(p, cfg, base, g, "20261206", 2);
  auto now = untilMs("20261207091500");
  ensure(effective(p, cfg, g, "20261207", now).at("hash") == b.at("hash"));
  reject([&] { promote(p, cfg, g, b, now); });
  revoke(p, label(b, "hash"), now);
  ensure(effective(p, cfg, g, "20261207", now).at("hash") == a.at("hash"));
  ensure(!exercise(p, cfg, g, Timed(untilMs("20261207103000")))
              .at("funds")
              .at(0)
              .at("style")
              .contains("previous"));
  auto label1 = untilMs("20261207190200");
  auto first7 = labelBatch(cfg, "20261207", label1, 1.299);
  first(db, first7, cfg, label1);
  auto key = db.dir / "labels/20261207.json";
  auto before = db.read(key);
  first(db, first7, cfg, label1 + 500);
  auto revision = labelBatch(cfg, "20261207", label1 + 4000, 1.301);
  first(db, revision, cfg, label1 + 4000);
  ensure(before == db.read(key));
  auto w2 = syntheticWeek(p, cfg, base, g, "20261212", 3);
  for (auto &slot : slots) {
    auto view = exercise(p, cfg, g, Timed(untilMs("20261214" + slot)));
    auto &s = view.at("funds").at(0).at("style");
    ensure(s.contains("previous") && s.at("previous") != s.at("weights"));
  }
  auto t = Timed(untilMs("20261215103000"));
  auto f = fakeNav(cfg, t), idx = fakeIndex(cfg, t),
       quotes = fakePrices(cfg, t);
  auto feed = feedAt(p, cfg, t, f, idx, quotes, t.cutoff - 2000, 24);
  prepare(db, cfg, g, t, feed, t.cutoff - 1200);
  first(db, labelBatch(cfg, "20261214", t.cutoff - 700, 1.264), cfg,
        t.cutoff - 700);
  reject([&] { decide(p, cfg, g, t, t.at + 200); });
  ensure(!exists(db.event(t)));
  auto g2 = g;
  g2["enabled"] = false;
  reject([&] { checkGrant(g2, cfg, t.at); });
  auto future = idx;
  future["generated_ms"] = t.at + 500;
  ensure(!feedAt(p, cfg, t, f, future, quotes, t.cutoff - 2000, 27)
              .contains("indices"));
  auto altered = idx;
  altered["indices"]["columns"][0]["return"] = .2;
  ensure(!feedAt(p, cfg, t, f, altered, quotes, t.cutoff - 2000, 27)
              .contains("indices"));
  auto invalid = f;
  invalid["funds"][ticker(0)]["anchor"]["value"] = 0;
  reject([&] { feedAt(p, cfg, t, invalid, idx, quotes, t.cutoff - 2000, 30); });
  exercise(p, cfg, g, Timed(untilMs("20261217150500")));
  auto w3 = syntheticWeek(p, cfg, base, g, "20261219", 4);
  auto close = Timed(untilMs("20261221150500"));
  ensure(allowance(close.cutoff - 35000, false) == 30000);
  ensure(allowance(close.cutoff - 4900, true) == 0);
  ensure(allowance(close.cutoff + 4800, false) == 0);
  ensure(allowance(close.cutoff + 7000, false) == 60000);
  ensure(allowance(untilMs("20261219180500"), true) == 180000);
  auto schedule = agenda(p, g, close.cutoff - 35000);
  ensure(schedule.at("events").at(11).at("publication_check") ==
         "20261221150507");
  auto out = exercise(p, cfg, g, close);
  auto view = p.state / "public/current.json";
  auto exact = verified(view);
  ensure(!interrupted(p, db, close.cutoff + 7000));
  fs::remove(view);
  ensure(interrupted(p, db, close.cutoff + 7000)->point() == close.point());
  ensure(!interrupted(p, db, close.cutoff + 600000));
  reject([&] { resume(p, db, close, g, close.cutoff + 600000); });
  ensure(!exists(view));
  auto recovered = resume(p, db, close, g, close.cutoff + 800);
  ensure(recovered.at("series") == out.at("series") && exact == verified(view));
  resume(p, db, close, g, close.cutoff + 850);
  ensure(exact == verified(view));
  refuse(p);
  ensure(interrupted(p, db, close.cutoff + 7000)->point() == close.point());
  resume(p, db, close, g, close.cutoff + 7000);
  ensure(exact == verified(view) && !exists(p.state / "public/failed.json"));
  auto newer = exact;
  newer["generated_ms"] = close.cutoff + 8000;
  save(view, newer, true, true);
  ensure(!interrupted(p, db, close.cutoff + 9000));
  reject([&] { resume(p, db, close, g, close.cutoff + 9000); });
  save(view, exact, true, true);
  auto off = Timed(untilMs("20261222150500"));
  auto packet = fakeNav(cfg, off);
  auto i = fakeIndex(cfg, off), q = fakePrices(cfg, off);
  auto envelope = feedAt(p, cfg, off, packet, i, q, off.cutoff - 2000, 109);
  first(db, labelBatch(cfg, "20261222", off.cutoff - 1800, 1.297), cfg,
        off.cutoff - 1800);
  disclosed(db, off, envelope);
  ensure(envelope.at("funds").at(ticker(0)).contains("confirmed_today"));
  auto waiting = feedAt(p, cfg, off, packet, i, q, off.cutoff - 2000, 110);
  Book canceled;
  canceled.updated[ticker(0)][off.day] = {off.cutoff - 1200, 1.297, ml08::NA,
                                          hash256("withdrawal"), false};
  reconcile(canceled, waiting, off, off.cutoff - 1000);
  disclosed(db, off, waiting);
  ensure(!waiting.at("funds").at(ticker(0)).contains("confirmed_today") &&
         !waiting.at("funds").at(ticker(0)).contains("anchor"));
  auto pack = unpack(p, cfg, w3, w2);
  map<string, History> histories;
  auto early = compute(cfg, envelope, pack.model, off, db.series, histories);
  applyDisclosures(envelope, early.event, off);
  auto &sample = early.event.at("funds").at(ticker(0));
  ensure(early.event.at("funds").at(ticker(11)).at("anchor_day") == off.day);
  ensure(sample.at("nav") == "disclosed" && !sample.contains("cls") &&
         sample.at("anchor") == 1.297);
  reject([&] { resume(p, db, off, g, off.cutoff + 50); });
  string slot;
  ensure(command(off.cutoff - 30000, g, slot) == "prepare" && slot == "1505");
  ensure(command(off.cutoff + 1, g, slot) == "decide");
  ensure(command(off.cutoff + 1000, g, slot) == "sync");
  ensure(command(untilMs("20261226181800"), g, slot) == "roll");
  ensure(command(untilMs("20261224181000"), g, slot) == "stage");
  monotonic(p, off.cutoff);
  reject([&] { monotonic(p, off.cutoff - 1000); });
  ensure(out.at("model").at("version") == w3.at("hash") &&
         out.at("model").at("version") != w2.at("hash"));
  ensure(effective(p, cfg, g, "20261228", untilMs("20261229143000")).is_null());
  cout << "paper checks=" << assertions
       << " weeks=3 windows=4 decisions=8 first-correction=1\n";
  return 0;
}
} // namespace c5
