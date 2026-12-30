#pragma once
#include "store.hpp"
namespace c5 {
string mono(string d) {
  stamp(d, true);
  auto k = floor<days>(stamp(d, true));
  return dayKey(k - days(weekday(k).iso_encoding() - 1));
}
string plusDay(string d, int add) {
  return dayKey(floor<days>(stamp(d, true)) + days(add));
}
I untilMs(string date) {
  return duration_cast<milliseconds>(stamp(date).time_since_epoch()).count() -
         28800000;
}
string rounded(I at) { return bj(((at + 999) / 1000) * 1000); }
constexpr string_view priceSeal = ML05_PRICE_SHA256;
constexpr string_view debtSeal = ML05_BOND_SHA256;
using Block = map<string, V>;
Block sourceBlock(fs::path p, string_view sig, const F &names) {
  auto pack = readFile(p / "manifest.json");
  check(hash256(pack) == sig);
  auto m = J::parse(pack);
  check(m.at("version") == "ml10.issuer.v1" && m.at("currency") == "CNY" &&
        m.at("zone") == "Asia/Shanghai" && m.at("unit") == "index_points" &&
        m.at("evidence") == "retrospective" &&
        m.at("formal_eligible") == false && m.at("published_at").is_null());
  Block a;
  string last;
  string s = m.at("sha256").at("returns.csv");
  auto count = scan(p / "returns.csv", s, [&](const F &r, size_t n) {
    check(r.size() == names.size() + 1);
    if (n == 1) {
      check(r.at(0) == "date" && F(r.begin() + 1, r.end()) == names);
      return;
    }
    auto d = ymd(r.at(0));
    check(d > last);
    last = d;
    if (d < "20240101" || idx::cn_session(floor<days>(stamp(d, true))) != true)
      return;
    V x;
    for (auto i = r.begin() + 1; i != r.end(); ++i) {
      if (i->empty())
        return;
      double v = number(*i);
      check(abs(v) < .5);
      x.push_back(v);
    }
    a.emplace(d, move(x));
  });
  check(m.at("observations") == count - 1 && ymd(label(m, "to")) == last);
  return a;
}
struct Panel {
  string high, version;
  map<string, pair<V, I>> points;
  // The requested end can be later than the last complete observation.
  string window_end{};
};
F calendar(string last) {
  F dates;
  auto k = floor<days>(stamp(last, true));
  for (int i = 0; i < 580 && dates.size() < 252; ++i, k -= days(1)) {
    auto open = idx::cn_session(k);
    if (!open)
      break;
    if (*open)
      dates.push_back(dayKey(k));
  }
  reverse(dates.begin(), dates.end());
  return dates;
}
Panel localPanel(const Path &p, I at) {
  check(SCOPE == "local");
  auto root = p.source / "indices/extra/v1";
  auto a = sourceBlock(root / "price", priceSeal, price),
       b = sourceBlock(root / "bond", debtSeal, debt);
  check(!a.empty() && !b.empty());
  auto high = a.rbegin()->first;
  check(high < bj(at).substr(0, 8));
  auto seal = p.state / "indices.json";
  J q = {{"price", priceSeal},
         {"bond", debtSeal},
         {"ids", ids()},
         {"scope", SCOPE},
         {"calendar", idx::calendar_id},
         {"max_day", high}};
  if (!exists(seal)) {
    q["validated_ms"] = ms();
    save(seal, q);
  }
  auto d = verified(seal);
  for (auto &[k, v] : q.items())
    check(d.at(k) == v);
  Panel panel{"", label(d, "hash"), {}, high};
  for (auto &day : calendar(high)) {
    auto lag = priorDay(Timed(untilMs(day + "150500")));
    if (!a.contains(day) || !b.contains(lag))
      continue;
    auto values = a.at(day);
    auto &prior = b.at(lag);
    values.insert(values.end(), prior.begin(), prior.end());
    panel.points.emplace(day,
                         make_pair(move(values), integer(d, "validated_ms")));
    panel.high = day;
  }
  return panel;
}
struct Nav {
  I at = 0;
  double value = 0, ret = ml08::NA;
  string version;
  bool confirmed = false, sameUnit = true;
};
using Observations = map<string, Nav>;
// A disclosure is dated by its economic day. Neither a weekend nor an
// unknown calendar year may silently substitute for an exchange session.
optional<bool> marketDay(const string &day) {
  return idx::cn_session(floor<days>(stamp(day, true)));
}
string anchorBarrier(const string &day) {
  auto session = marketDay(day);
  return !session ? "calendar_unknown" : !*session ? "off_grid" : "";
}
bool alignedPair(const Observations &obs, Observations::const_iterator nav) {
  if (nav == obs.end() || nav == obs.begin() || marketDay(nav->first) != true)
    return false;
  auto before = prev(nav);
  if (!before->second.confirmed || !nav->second.sameUnit ||
      !before->second.sameUnit)
    return false;
  auto d = floor<days>(stamp(nav->first, true));
  for (int i = 0; i < 36; ++i) {
    auto session = idx::cn_session(--d);
    if (!session)
      return false;
    if (*session)
      return dayKey(d) == before->first;
  }
  return false;
}
struct Book {
  string head = string(64, '0');
  I count = 0;
  map<string, Observations> updated;
  map<string, string> firstDays;
  set<string> revisedDays;
  size_t actions = 0;
};
string receiptName(I i) {
  auto n = to_string(i);
  check(i > 0 && n.size() <= 12);
  return string(12 - n.size(), '0') + n + ".json";
}
void integrity(const J &j) {
  auto d = j;
  auto sig = label(d, "version");
  d.erase("version");
  check(sha(sig) && hash256(d.dump()) == sig);
}
void add(Book &book, const J &e, const J &cfg, const string &series, I at,
         const string &policy) {
  integrity(e);
  check(e.at("seq") == book.count + 1 && e.at("previous_hash") == book.head &&
        e.at("roster_hash") == LIST);
  auto ready = integer(e, "validated_ms");
  check(ready >= integer(e, "received_ms") && ready <= at);
  ++book.count;
  book.head = label(e, "version");
  if (SCOPE == "local") {
    if (e.at("scope") != "research")
      return;
  } else if (e.at("scope") != SCOPE || e.at("series") != series ||
             e.at("policy_hash") != policy)
    return;
  check(e.at("rows").is_array() && !e.at("rows").empty() &&
        e.at("rows").size() <= 500);
  set<string> done;
  for (auto &r : e.at("rows")) {
    auto code = label(r, "code"), day = ymd(label(r, "date")),
         kind = label(r, "type");
    check(cfg.at("roster").contains(code) &&
          done.insert(code + day + kind).second);
    check(sha(label(r, "source_version")) && r.at("unit") == "CNY_per_share");
    if (kind == "actions") {
      if (r.at("action_verified") == true)
        ++book.actions;
      continue;
    }
    check(kind == "nav" && day <= bj(ready).substr(0, 8));
    bool solid = r.at("unit_verified") == true && r.at("confirmed") == true;
    bool same = r.at("same_unit") == true;
    bool ok = solid && same;
    double value = positive(label(r, "nav")), ret = ml08::NA;
    const bool exchange = marketDay(day) == true;
    if (SCOPE == "forward") {
      check(marketDay(day).has_value());
      if (r.contains("session"))
        check(r.at("session") == exchange);
      if (!exchange)
        check(r.at("session") == false && r.at("return_pct").is_null() &&
              r.at("action") == "unknown" && r.at("action_verified") == false &&
              r.at("split").is_null() && r.at("dividend").is_null());
    }
    if (exchange && ok && !r.at("return_pct").is_null()) {
      check(r.at("return_pct").is_number());
      double v = r.at("return_pct").get<double>() / 100;
      if (isfinite(v) && v > -1 && v < 1)
        ret = v;
    }
    auto &history = book.updated[code];
    history[day] = {ready, value, ret, label(r, "source_version"), solid, same};
    if (history.size() > 504)
      history.erase(history.begin());
    if (exchange && r.at("kind") == "revision")
      book.revisedDays.insert(day);
    if (exchange && SCOPE != "local" && r.at("first_verified") == true) {
      check(ok && r.at("kind") == "first" &&
            integer(r, "first_visible_ms") <= integer(e, "received_ms"));
      book.firstDays[day] = book.head;
    }
  }
}
Book chain(const Path &p, const J &cfg, string series, I at) {
  auto db =
      SCOPE == "local" ? p.source / "funds/c5/monitor-01" : p.source / "funds";
  auto m = load(db / "manifest.json");
  check(m.at("schema") == "fund-receipts/1" && m.at("size") == 200 &&
        m.at("roster_hash") == LIST);
  if (SCOPE == "local")
    check(m.at("baseline_hash") == NAV);
  check(hash256(readFile(db / "roster.txt")) == LIST);
  auto policy = SCOPE == "forward" ? hash256(readFile(db / "policy.json")) : "";
  auto events = db / "events";
  I n = 0;
  for (auto &file : fs::directory_iterator(events)) {
    withinBudget();
    if (file.path().extension() != ".json")
      continue;
    auto id = file.path().stem().string();
    check(digits(id, 12) && stoll(id) > 0 && ++n <= 30000);
  }
  Book book;
  for (I i = 1; i <= n; ++i) {
    withinBudget();
    add(book, load(events / receiptName(i)), cfg, series, at, policy);
  }
  auto last = p.state / "receipt-head.json";
  if (exists(last)) {
    auto j = verified(last);
    I count = j.at("count");
    check(n >= count);
    if (count > 0)
      check(load(events / receiptName(count)).at("version") == j.at("head"));
  }
  save(last,
       {{"head", book.head},
        {"count", book.count},
        {"actions", book.actions},
        {"revisions", book.revisedDays.size()},
        {"read_ms", at}},
       true);
  return book;
}
Observations observed(const Path &p, const J &base, const Book &book,
                      const string &code) {
  Observations all;
  if (SCOPE == "local") {
    auto d = verified(p.state / "baseline" / (code + ".json"));
    check(d.at("code") == code &&
          base.at("roster").at(code).at("receipt") == d.at("hash"));
    for (auto &r : d.at("rows")) {
      auto date = r[0].get<string>();
      double ret = r[2].is_number() ? r[2].get<double>() : ml08::NA;
      if (!(ret > -1 && ret < 1))
        ret = ml08::NA;
      all[date] = {integer(base, "sealed_ms"), r[1], ret, label(d, "version"),
                   true};
    }
  }
  if (book.updated.contains(code))
    for (auto &[d, v] : book.updated.at(code))
      all[d] = v;
  return all;
}
J anchorOf(const Observations &o, string day, I at, bool earlier) {
  for (auto it = o.rbegin(); it != o.rend(); ++it) {
    auto &[d, n] = *it;
    if (d > day || (earlier && d == day) || n.at > at)
      continue;
    if (!n.confirmed)
      return nullptr;
    return {{"day", d},
            {"value", n.value},
            {"visible_ms", n.at},
            {"version", n.version}};
  }
  return nullptr;
}
J profile(const J &base) {
  return {{"ids", ids()},
          {"scope", SCOPE},
          {"plan", PLAN},
          {"rule", RULE},
          {"roster", base.at("roster")},
          {"authorized", true},
          {"roster_hash", LIST},
          {"source", SCOPE == "local" ? "基金历史披露与发布方指数归档"
                     : SCOPE == "paper" ? "合成时钟 · 技术验收"
                                        : "已核验的授权数据"}};
}
J identity(const Path &p, const J &cfg) {
  auto series = universe(cfg);
  J d = {{"series", series},
         {"ids", cfg.at("ids")},
         {"roster_hash", LIST},
         {"scope", SCOPE},
         {"plan", PLAN},
         {"rule", RULE},
         {"calendar", idx::calendar_id}};
  auto dst = p.state / "identity.json";
  if (!exists(dst))
    save(dst, d);
  auto result = verified(dst);
  check(result.at("hash") == hashOf(d));
  return result;
}
J estimate(const string &code, string series, const Panel &panel,
           const Observations &y, string start, string stop, I training) {
  vector<ml08::Row> rows;
  int missing = 0;
  for (auto &[day, point] : panel.points) {
    auto it = y.find(day);
    if (it == y.end() || !it->second.confirmed || !isfinite(it->second.ret) ||
        !alignedPair(y, it)) {
      ++missing;
      continue;
    }
    auto &obs = it->second;
    auto ready = max(obs.at, point.second);
    check(ready <= training && rounded(ready) >= day + "150000" && day < start);
    rows.push_back(
        {stoll(day + "150000"), stoll(rounded(ready)), obs.ret, point.first});
  }
  J m = {{"code", code}, {"days", rows.size()}, {"unpaired", missing}};
  if (rows.size() < 126) {
    m["status"] = "history_short";
    return m;
  }
  ml08::Config c;
  c.window = 252;
  c.pairs = 32;
  auto w = ml08::train(series + code, rows, stoll(start + "000000"),
                       stoll(stop + "000000"), nullptr, c);
  auto &fit = w.cls;
  if (fit.status != "ok" ||
      fit.w.size() != panel.points.begin()->second.first.size() ||
      !sha(w.version) || !isfinite(fit.mse) || fit.mse < 0) {
    m["status"] = "fit_invalid";
    return m;
  }
  for (double v : fit.w)
    check(v >= 0 && v <= 1 && isfinite(v));
  check(abs(accumulate(fit.w.begin(), fit.w.end(), 0.) - 1) < 1e-7);
  check(w.n == int(rows.size()));
  m["status"] = w.outer.size() == 64 && !w.inner.empty() ? "ok" : "point_only";
  m["version"] = w.version;
  m["cls"] = fit.w;
  m["rmse_bp"] = sqrt(fit.mse) * 1e4;
  if (isfinite(fit.r2))
    m["r2"] = fit.r2;
  m["from"] = to_string(rows.front().end).substr(0, 8);
  m["to"] = to_string(rows.back().end).substr(0, 8);
  if (m.at("status") == "ok") {
    m["inner"] = move(w.inner);
    m["outer"] = move(w.outer);
  } else {
    m["inner"] = J::array();
    m["outer"] = J::array();
  }
  return m;
}
fs::path family(const Path &p, const string &start, const string &id) {
  stamp(start, true);
  check(sha(id));
  return p.state / "candidates" / start / id;
}
J stage(const Path &p, const J &cfg, const J &base, const Book &book,
        const Panel &panel, I startAt, optional<I> paperSeal = {}) {
  check(!panel.points.empty() && panel.points.size() <= 252);
  const auto window_end =
      panel.window_end.empty() ? panel.high : panel.window_end;
  check(panel.high == panel.points.rbegin()->first &&
        marketDay(window_end) == true && window_end >= panel.high);
  const auto span = calendar(window_end);
  check(binary_search(span.begin(), span.end(), panel.high));
  for (const auto &[d, _] : panel.points)
    check(binary_search(span.begin(), span.end(), d));
  auto tail =
      distance(upper_bound(span.begin(), span.end(), panel.high), span.end());
  auto key = mono(bj(startAt).substr(0, 8)), start = plusDay(key, 7),
       stop = plusDay(start, 7);
  auto series = universe(cfg);
  J input = {{"series", series},
             {"scope", SCOPE},
             {"start", start},
             {"stop", stop},
             {"rule", RULE},
             {"plan", PLAN},
             {"ids", cfg.at("ids")},
             {"window_end", window_end},
             {"max_day", panel.high},
             {"missing_tail_sessions", tail},
             {"index_version", panel.version},
             {"fund_version", book.head},
             {"sequence", book.count},
             {"baseline", base.at("hash")}};
  auto id = hashOf(input);
  auto dir = family(p, start, id);
  auto manifest = dir / "manifest.json";
  if (exists(manifest)) {
    auto m = verified(manifest);
    check(m.at("input") == input && m.at("id") == id);
    return m;
  }
  J parts = J::object(), stats = J::object();
  int accepted = 0;
  for (auto &[code, meta] : cfg.at("roster").items()) {
    withinBudget();
    auto obs = observed(p, base, book, code);
    auto row = estimate(code, series, panel, obs, start, stop, startAt);
    auto status = label(row, "status");
    stats[status] = stats.value(status, 0) + 1;
    accepted += status == "ok";
    row["id"] = id;
    save(dir / "fits" / (code + ".json"), row, true);
    parts[code] = hashOf(row);
  }
  check(!paperSeal || SCOPE == "paper");
  auto at = paperSeal.value_or(ms());
  check(at >= startAt && bj(at) < start + "000000");
  J d = {{"id", id},
         {"scope", SCOPE},
         {"input", input},
         {"series", series},
         {"rule", RULE},
         {"plan", PLAN},
         {"ids", cfg.at("ids")},
         {"parts", parts},
         {"stats", stats},
         {"ready", accepted},
         {"from", start + "000000"},
         {"until", stop + "000000"},
         {"max_day", panel.high},
         {"window_end", window_end},
         {"missing_tail_sessions", tail},
         {"sessions", panel.points.size()},
         {"training_ms", startAt},
         {"sealed_ms", at},
         {"release", bj(at)}};
  withinBudget();
  save(manifest, d);
  return verified(manifest);
}
J part(const Path &p, const J &m, const string &code) {
  check(digits(code, 6));
  auto dir = family(p, label(m, "from").substr(0, 8), label(m, "id"));
  auto row = verified(dir / "fits" / (code + ".json"));
  check(row.at("id") == m.at("id") && row.at("code") == code &&
        row.at("hash") == m.at("parts").at(code));
  return row;
}
} // namespace c5
