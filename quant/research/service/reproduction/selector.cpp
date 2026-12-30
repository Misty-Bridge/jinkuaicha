#include "worker.hpp"
#include <random>
using namespace style::v3;
using namespace std::chrono_literals;

namespace {
int checks = 0;
void test(bool b, source_location here = source_location::current()) {
  if (!b) {
    cerr << "test failed at " << here.line() << "\n";
    throw runtime_error("contract");
  }
  ++checks;
}
void rejects(auto action, source_location here = source_location::current()) {
  try {
    action();
  } catch (...) {
    ++checks;
    return;
  }
  test(false, here);
}
I epoch(string s) {
  return duration_cast<milliseconds>((stamp(s) - 8h).time_since_epoch())
      .count();
}
const Timed t(epoch("20261102150500") + 31);
const string digest = hash256("simulated source version"), day = "20261102";
const vector<string> codes = {"000001", "000002", "000003", "000004",
                              "000005", "000006", "000007", "000008",
                              "000009", "000010", "000011", "000012"};
const F names = {"两项均通过", "仅方向通过",   "价格缺失",   "触及平价",
                 "本期未估算", "无可用周模型", "历史不足",   "预算偏高",
                 "成交已过期", "两项主动放弃", "仅放弃方向", "缺少披露值"};
struct Temp {
  fs::path path;
  Temp() {
    auto p = (fs::temp_directory_path() / "selection-paper-XXXXXX").string();
    auto s = mkdtemp(p.data());
    require(s != nullptr);
    path = s;
  }
  ~Temp() { fs::remove_all(path); }
};
vector<string> previous() {
  vector<string> out;
  for (auto d = floor<days>(stamp(t.point())) - days(1); out.size() < 252;
       d -= days(1)) {
    require(idx::cn_session(d).has_value());
    if (idx::cn_session(d) == true)
      out.push_back(dayKey(d));
  }
  reverse(out.begin(), out.end());
  return out;
}
const auto daysBefore = previous();
History sample(int n = 126) {
  History h;
  for (int i = 0; i < n; ++i) {
    string key = daysBefore.at(daysBefore.size() - n + i);
    auto known = epoch(key + "194500");
    h.errors.push_back({known, key, digest, 8., 96.});
    h.prior_risks.push_back(40.);
    bool hit = i % 3 != 0, other = i % 4 != 0;
    h.nav.add(true, hit, i % 9 != 0);
    h.direction.add(i % 4 != 0, other, i % 8 != 1);
    if (h.first.empty())
      h.first = key;
    h.last = key;
  }
  return h;
}
J cfg() {
  J d = {{"authorized", true},
         {"scope", SCOPE},
         {"plan", PLAN},
         {"rule", RULE},
         {"source", "纸面示例 · 全部数据与代码为合成，非实测表现"},
         {"ids", F{"X", "Y", "Z", "T:lag1"}},
         {"coverage_verified", true}};
  for (size_t i = 0; i < codes.size(); ++i)
    d["roster"][codes[i]] = {{"kind", i % 2 ? "LOF" : "ETF"},
                             {"name", names[i]},
                             {"stratum", "synthetic"}};
  return d;
}
J makeModel(const J &config) {
  vector<ml08::Row> h;
  for (int i = 0; i < 252; ++i) {
    auto dt = stoll(daysBefore.at(daysBefore.size() - 252 + i) + "150000");
    V x{sin(i * .3) * .01, cos(i * .23) * .01, sin(i * 1.7) * .01,
        cos(i * 2.4) * .01};
    h.push_back({dt, dt, .2 * x[0] + .3 * x[1] + .4 * x[2] + .1 * x[3], x});
  }
  auto a = ml08::train("paper-CLS", h, 20261102000000, 20261109000000);
  test(a.cls.status == "ok" && a.n == 252 && a.outer.size() == 64 &&
       a.inner.size() > 0);
  J m = {
      {"ids", config.at("ids")},     {"sealed_ms", epoch("20261101180000")},
      {"release", "20261101180000"}, {"from", "20261102000000"},
      {"until", "20261109000000"},   {"received_ms", epoch("20261101174000")}};
  for (auto &c : codes)
    if (c != "000006")
      m["fits"][c] = {{"cls", a.cls.w},
                      {"version", a.version},
                      {"inner", a.inner},
                      {"outer", a.outer}};
  m["hash"] = hashOf(m);
  return m;
}
J feed(const J &config) {
  J d = {{"authorized", true},
         {"series", universe(config)},
         {"scope", SCOPE},
         {"received_ms", t.cutoff - 40},
         {"validated_ms", t.cutoff - 30},
         {"version", digest},
         {"sequence", 100}};
  auto &q = d["indices"];
  q = {{"complete", true},
       {"previous_session", "20261030"},
       {"version", digest}};
  J receipt = {{"version", digest},
               {"source_ms", epoch(day + "150000")},
               {"available_ms", t.cutoff - 3000},
               {"received_ms", t.cutoff - 2000},
               {"validated_ms", t.cutoff - 1000},
               {"expires_ms", t.cutoff + 10000},
               {"evidence", "official_final"}};
  for (auto &id : config.at("ids")) {
    auto x = receipt;
    x["id"] = id;
    x["return"] = id == "X"   ? .0105
                  : id == "Y" ? .0096
                  : id == "Z" ? .01005
                              : .00975;
    if (id == "T:lag1")
      x["source_ms"] = epoch("20261030150000");
    q["columns"].push_back(x);
  }
  for (auto &c : codes) {
    auto &f = d["funds"][c];
    f["anchor"] = {{"visible_ms", epoch("20261030194500")},
                   {"value", 1.0},
                   {"day", "20261030"},
                   {"version", digest}};
    f["actions"] = {{"verified", true},
                    {"validated_ms", t.cutoff - 999},
                    {"version", digest},
                    {"split", 1.},
                    {"dividend", 0.}};
    auto p = receipt;
    p["positive_trade"] = true;
    p["same_unit"] = true;
    p["unadjusted"] = true;
    p["volume"] = 100;
    p["price"] = c == "000002"   ? "0.9700"
                 : c == "000004" ? "1.009975"
                                 : "1.0400";
    if (c == "000009")
      p["expires_ms"] = t.cutoff;
    if (c == "000010" || c == "000011")
      p["price"] = "1.0109";
    if (c == "000012")
      f.erase("anchor");
    if (c != "000003")
      f["trade"] = p;
    if (c == "000005")
      f["actions"]["verified"] = false;
  }
  return d;
}
map<string, History> histories() {
  map<string, History> h;
  for (auto &c : codes)
    h[c] = sample(c == "000007" ? 59 : 100);
  for (auto &entry : h["000002"].errors)
    entry.anchor_bp = 2.;
  for (auto &entry : h["000010"].errors)
    entry.anchor_bp = 2.;
  for (auto &r : h["000008"].prior_risks)
    r = 1.;
  return h;
}
void limits() {
  auto a = sample(59);
  auto c = calibrate(a, t.cutoff);
  test(c.n == 59 && isnan(c.q));
  auto b = sample(60);
  auto d = calibrate(b, t.cutoff);
  test(d.n == 60 && d.q == 8 && d.qH == 96 && d.median == 40);
  b.errors.front().known_ms = t.cutoff + 1;
  test(calibrate(b, t.cutoff).n == 59);
  b.errors.front().known_ms = t.cutoff;
  test(calibrate(b, t.cutoff).n == 60);
  b.errors.push_back(b.errors.front());
  test(calibrate(b, t.cutoff).n == 60);
  auto late = sample(60);
  late.errors[0].known_ms = epoch("20261102120000");
  test(calibrate(late, epoch("20261101150500")).n == 59);
  test(calibrate(late, t.cutoff).n == 60);
  late.errors.push_back({t.cutoff, late.errors.front().day,
                         hash256("later revision"), 9999., 9999.});
  test(calibrate(late, t.cutoff).q == 8);
  for (int i = 0; i < 12; ++i)
    late.errors[i].signed_bp = -8;
  auto p = calibrate(late, t.cutoff);
  test(p.q == 8 && p.p05 == -8 && p.p95 == 8);
  auto old = sample(127);
  for (int k = 0; k <= 12; ++k)
    old.errors[k].signed_bp = 50;
  test(calibrate(old, t.cutoff).q == 8);
  old.errors[0].known_ms = t.cutoff - 1;
  test(calibrate(old, t.cutoff).q == 8); // drops #1, also a large error
  old.errors[1].signed_bp = 8;
  old.errors[13].signed_bp = 50;
  test(calibrate(old, t.cutoff).q == 50);
  auto noRisk = freezePoint({1., 1., 1.}, {60, 0, 1, 0});
  test(noRisk.at("nav") == "accepted");
  auto equality = freezePoint({1., 1., 1.}, {60, 1, 1, 1});
  test(equality.at("nav") == "anchor_better");
  auto median = freezePoint({1., 1., 1.}, {60, 1, 2, 1});
  test(median.at("nav") == "accepted");
  auto blocked = freezePoint({1., 1., 1.}, {60, 1, 2, ml08::NA});
  test(blocked.at("nav") == "insufficient_history" && blocked.at("R") == 1);
  auto bad = freezePoint({1., 1.1, 1.2}, d);
  test(bad.at("nav") == "bounds_invalid" && bad.contains("cls"));
  direction(bad, "1.05", "");
  test(bad.at("base_only").at("base") == true && !bad.contains("score") &&
       bad.at("direction") == "bounds_invalid");
  for (string price : {"0.99", "1.01"}) {
    auto touch = freezePoint({1., .99, 1.01}, {60, 0., 500., 500.});
    direction(touch, price, "");
    test(touch.at("direction") == "crosses_parity");
  }
  auto tie = sel::score("1", .99, 1., "1.01", 0.);
  auto z = freezePoint({1., .99, 1.}, {60, tie.m, 50., 100.});
  direction(z, "1.01", "");
  test(z.at("score").at("s1") == 0 && z.at("direction") == "abstain");
  auto exact = freezePoint({1., .99, 1.01}, d);
  direction(exact, "1.0000", "");
  test(exact.at("direction") == "crosses_parity");
}
void archiveTests(const string &series) {
  Temp tmp;
  Archive db{tmp.path, series};
  for (int i = 0; i < 128; ++i) {
    auto date = daysBefore.at(i);
    Timed at(epoch(date + "150500"));
    auto e = db.body();
    e["point"] = at.point();
    e["decision_ms"] = at.at;
    e["sealed_ms"] = at.at + 1;
    e["funds"]["000001"] = {{"nav_eligible", true},
                            {"direction_eligible", true},
                            {"nav", "anchor_better"},
                            {"direction", "abstain"},
                            {"cls", "1.01"},
                            {"anchor", 1.},
                            {"R", 13.}};
    db.save(db.event(at), e);
    if (i == 0)
      rejects([&] { db.save(db.event(at), e); });
    auto visible = epoch(date + "193000");
    if (i == 1)
      visible = at.at - 1000; // known before decision cannot be an OOS target
    J batch = {{"authorized", true},
               {"series", series},
               {"day", date},
               {"version", digest}};
    auto &obs = batch["funds"]["000001"];
    obs = {{"first_verified", true},
           {"nav", "1.012"},
           {"first_visible_ms", visible},
           {"received_ms", visible + 1000},
           {"validated_ms", visible + 2000}};
    if (i == 3)
      rejects([&] { db.observe(batch, visible); });
    db.observe(batch, i == 0 ? t.cutoff + 1 : visible + 3000);
    if (i == 2) {
      obs["nav"] = "9.9";
      batch["version"] = hash256("restatement");
      db.observe(batch, visible + 5000);
      test(db.read(db.dir / "labels" / (date + ".json"))
               .at("funds")
               .at("000001")
               .at("nav") == "1.012");
    }
  }
  auto h = db.history(t).at("000001");
  test(h.errors.size() == 126);
  test(h.prior_risks.size() == 128 && h.nav.base == 126 &&
       h.nav.answered == 0 && h.direction.labeled == 0);
  test(abs(calibrate(h, t.cutoff).q - abs(log(1.01 / 1.012)) * 1e4) < 1e-9);
  test(db.history(Timed(epoch(day + "103000"))).empty());
  db.prepare(t, t.cutoff - 1000);
  string proof;
  auto prepared = db.restore(t, proof);
  test(sha(proof) && calibrate(prepared.at("000001"), t.cutoff).q ==
                         calibrate(h, t.cutoff).q);
  db.invalidate(t.cutoff - 1);
  rejects([&] { db.restore(t, proof); });
  auto path = db.dir / "labels" / (daysBefore[3] + ".json");
  auto forged = load(path);
  forged["funds"]["000001"]["nav"] = "1.2";
  atomicJson(path, forged, true);
  rejects([&] { db.history(t); });
}
Batch scenario() {
  Temp temp;
  auto config = cfg();
  auto series = universe(config);
  auto values = feed(config);
  auto model = makeModel(config);
  auto hist = histories();
  auto path = temp.path / "releases" / "20261102000000" / "1793510000000.json";
  atomicJson(path, model);
  auto hash = label(model, "hash");
  config["approved_models"][hash] = t.cutoff - 1;
  test(releaseFor(temp.path, config, t).is_null());
  config["approved_models"][hash] = epoch("20261101180500");
  test(releaseFor(temp.path, config, t) == model);
  auto newer = model;
  newer["sealed_ms"] = epoch("20261101190000");
  newer["release"] = "20261101190000";
  newer["hash"] = hashOf(newer);
  const auto second = label(newer, "hash");
  config["approved_models"][second] = epoch("20261101190500");
  atomicJson(path.parent_path() / "1793520000000.json", newer);
  test(releaseFor(temp.path, config, t) == newer);
  atomicJson(temp.path / "revoked" / second, J::object());
  test(releaseFor(temp.path, config, t) == model);
  test(releaseFor(temp.path, config, Timed(epoch("20261109150500"))).is_null());
  auto trial = [&](const J &d, const J &m) {
    return compute(config, d, m, t, series, hist);
  };
  auto first = trial(values, model);
  auto &rows = first.view.at("funds");
  test(rows.size() == codes.size());
  test(rows[0]["nav"]["status"] == "accepted" &&
       rows[0]["direction"] == "premium");
  test(rows[1]["nav"]["status"] == "anchor_better" &&
       rows[1]["direction"] == "discount");
  test(!rows[1]["nav"].contains("estimate") && !rows[1].contains("lower"));
  test(rows[2]["nav"]["status"] == "accepted" &&
       rows[2]["direction"] == "price_missing" &&
       !rows[2].contains("nominal_bp"));
  test(rows[3]["direction"] == "crosses_parity" &&
       rows[3]["nav"]["status"] == "accepted");
  test(rows[4]["nav"]["status"] == "input_missing");
  test(rows[5]["nav"]["status"] == "no_release" &&
       rows[5].contains("nominal_bp"));
  test(rows[6]["nav"]["status"] == "insufficient_history" &&
       rows[6]["direction"] == "insufficient_history");
  test(rows[7]["nav"]["status"] == "risk_high" &&
       rows[7]["direction"] == "premium");
  test(rows[8]["nav"]["status"] == "accepted" &&
       rows[8]["direction"] == "price_expired");
  test(rows[9]["nav"]["status"] == "anchor_better" &&
       rows[9]["direction"] == "abstain" && rows[9].contains("nominal_bp"));
  test(rows[10]["nav"]["status"] == "accepted" &&
       rows[10]["direction"] == "abstain" && rows[10]["nav"]["upper"] < 1.0109);
  test(rows[11]["nav"]["status"] == "input_missing" &&
       rows[11]["direction"] == "input_missing" &&
       !rows[11].contains("nominal_bp") && !rows[11].contains("anchor"));
  auto hidden = first.view.dump();
  for (auto s : {"\"cls\"", "\"score\"", "\"R\"", "\"q\"", "\"adjusted_bp\"",
                 "\"price\"", "\"input\""})
    test(hidden.find(s) == string::npos);
  auto alter = values;
  for (auto &f : alter["funds"])
    f.erase("trade");
  auto missing = trial(alter, model);
  test(first.event.at("before_price") == missing.event.at("before_price"));
  for (size_t i = 0; i < codes.size(); ++i)
    test(rows[i]["nav"] == missing.view.at("funds")[i].at("nav"));
  alter = values;
  alter["funds"]["000001"]["trade"]["volume"] = 0;
  test(trial(alter, model).view["funds"][0]["direction"] == "price_missing");
  alter = values;
  alter["funds"]["000001"]["trade"]["received_ms"] = t.cutoff + 1;
  test(trial(alter, model).view["funds"][0]["direction"] == "price_expired");
  alter = values;
  alter["indices"]["columns"][0]["evidence"] = "ml10_close_window";
  test(trial(alter, model).view["funds"][0]["nav"]["status"] == "expired");
  alter = values;
  alter["indices"]["columns"][3]["source_ms"] = epoch(day + "150000");
  test(trial(alter, model).view["funds"][0]["nav"]["status"] ==
       "input_missing");
  alter = values;
  alter["indices"]["columns"][3]["return"] = nullptr;
  test(trial(alter, model).view["funds"][0]["nav"]["status"] ==
       "input_missing");
  alter = values;
  alter["funds"].erase("000001");
  auto full = trial(alter, model);
  test(full.view["funds"].size() == codes.size() &&
       !full.view["funds"][0].contains("anchor"));
  alter = values;
  alter["validated_ms"] = t.cutoff + 1;
  rejects([&] { trial(alter, model); });
  for (string slot : {"103000", "113000", "143000"}) {
    auto midday = Timed(epoch(day + slot));
    auto snap = values;
    for (auto &col : snap["indices"]["columns"]) {
      if (col["id"] != "T:lag1") {
        col["source_ms"] = midday.at - 30000;
        col["evidence"] = "intraday";
      }
      col["available_ms"] = midday.at - 22000;
      col["received_ms"] = midday.at - 21000;
      col["validated_ms"] = midday.at - 20000;
    }
    test(indices(snap, config, midday).error.empty());
    snap["indices"]["columns"][0]["validated_ms"] = midday.at + 1;
    test(indices(snap, config, midday).error == "expired");
    auto different = snap;
    different["indices"]["columns"][0]["validated_ms"] = midday.at - 1000;
    different["indices"]["columns"][0]["source_ms"] = midday.at - 95000;
    test(!indices(different, config, midday).error.empty());
  }
  auto orig = trial(values, nullptr);
  test(orig.view["funds"][0]["nav"]["status"] == "no_release" &&
       orig.view["funds"][0].contains("nominal_bp"));
  auto bad = model;
  bad["fits"]["000001"]["outer"] = J::array();
  auto noBound = trial(values, bad);
  test(noBound.view["funds"][0]["nav"]["status"] == "bounds_invalid" &&
       noBound.event["funds"]["000001"].contains("cls"));
  atomicJson(temp.path / "revoked" / hash, J::object());
  test(releaseFor(temp.path, config, t).is_null());
  return first;
}
void bench() {
  auto config = cfg();
  auto d = feed(config);
  auto m = makeModel(config);
  map<string, History> h;
  auto base = sample();
  for (int i = 0; i < 200; ++i) {
    auto c = to_string(900000 + i);
    config["roster"][c] = config.at("roster").at("000001");
    d["funds"][c] = d.at("funds").at("000001");
    m["fits"][c] = m.at("fits").at("000001");
    h[c] = base;
  }
  for (auto &c : codes) {
    config["roster"].erase(c);
    d["funds"].erase(c);
    m["fits"].erase(c);
  }
  auto series = universe(config);
  d["series"] = series;
  auto start = steady_clock::now();
  auto b = compute(config, d, m, t, series, h);
  auto took = duration_cast<microseconds>(steady_clock::now() - start).count();
  test(b.view.at("funds").size() == 200);
  Temp temp;
  Archive db{temp.path, series};
  for (int i = 0; i < 126; i++) {
    Timed prior(epoch(daysBefore.at(i) + "150500"));
    auto e = b.event;
    e["point"] = prior.point();
    e["decision_ms"] = prior.at;
    e["sealed_ms"] = prior.at + 1;
    db.save(db.event(prior), e);
    auto labels = db.body();
    labels["day"] = prior.day;
    for (auto &[code, f] : e.at("funds").items())
      labels["funds"][code] = {{"version", digest},
                               {"nav", "1.02"},
                               {"known_ms", prior.at + 4000},
                               {"first_visible_ms", prior.at + 3000}};
    db.save(temp.path / "labels" / (prior.day + ".json"), labels);
  }
  start = steady_clock::now();
  auto hist = db.history(t);
  auto elapsed =
      duration_cast<microseconds>(steady_clock::now() - start).count();
  db.prepare(t, t.cutoff - 10000);
  string proof;
  start = steady_clock::now();
  auto cold = db.restore(t, proof);
  auto actual = compute(config, d, m, t, series, cold);
  auto plan_us =
      duration_cast<microseconds>(steady_clock::now() - start).count();
  auto direct = compute(config, d, m, t, series, hist);
  test(actual.view == direct.view && actual.event == direct.event);
  cout << "prepared_us=" << plan_us << " ";
  test(hist.size() == 200 && hist.begin()->second.errors.size() == 126);
  cout << "synthetic_200 compute_us=" << took << " history_us=" << elapsed
       << " bytes=" << b.view.dump().size() << "\n";
}
} // namespace
int main(int n, char **v) try {
  test(SCOPE == "paper");
  limits();
  archiveTests(universe(cfg()));
  auto batch = scenario();
  if (n == 2 && string(v[1]) == "--bench")
    bench();
  else if (n == 2)
    atomicJson(v[1], batch.view);
  cout << "synthetic checks " << checks << " PASS\n";
  return 0;
} catch (const exception &e) {
  cerr << "paper rejected " << e.what() << "\n";
  return 1;
}
