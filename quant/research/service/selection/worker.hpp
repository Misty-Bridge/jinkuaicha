#pragma once
#include "ledger.hpp"

namespace style::v3 {
string dayKey(sys_days d) {
  return bj(duration_cast<milliseconds>(d.time_since_epoch()).count() -
            28800000)
      .substr(0, 8);
}
string priorDay(const Timed &t) {
  auto date = floor<days>(stamp(t.point())) - days(1);
  for (int i = 0; i < 20 && idx::cn_session(date) == false; ++i)
    date -= days(1);
  require(idx::cn_session(date) == true);
  return dayKey(date);
}
// A release is usable only after both its previous-week seal and explicit
// approval of this exact CLS input pipeline. A paper run never reads this path.
J releaseFor(fs::path formal, const J &approval, const Timed &t) {
  auto day = floor<days>(stamp(t.point()));
  auto monday = day - days(weekday(day).iso_encoding() - 1);
  auto key = dayKey(monday) + "000000";
  auto folder = formal / "releases" / key;
  if (!exists(folder))
    return nullptr;
  vector<fs::path> candidates;
  for (auto &e : fs::directory_iterator(folder))
    if (e.path().extension() == ".json") {
      require(digits(e.path().stem().string(), 13));
      candidates.push_back(e.path());
    }
  require(candidates.size() <= 32);
  sort(candidates.rbegin(), candidates.rend());
  for (auto &p : candidates) {
    auto model = verified(p);
    auto hash = label(model, "hash");
    if (exists(formal / "revoked" / hash))
      continue;
    if (!approval.at("approved_models").contains(hash))
      continue;
    auto approved = integer(approval.at("approved_models"), hash.c_str());
    auto sealed = integer(model, "sealed_ms");
    require(sealed <= approved && integer(model, "received_ms") <= sealed);
    if (approved > t.cutoff || bj(approved) >= key)
      continue;
    require(model.at("release") == bj(sealed) && model.at("from") == key &&
            model.at("until") == dayKey(monday + days(7)) + "000000");
    require(bj(sealed) >= dayKey(monday - days(7)) + "000000" &&
            bj(sealed) < key);
    require(model.at("ids") == approval.at("ids"));
    return model;
  }
  return nullptr;
}
string universe(const J &cfg) {
  require(cfg.at("authorized") == true && cfg.at("plan") == PLAN &&
          cfg.at("rule") == RULE && cfg.at("scope") == SCOPE);
  auto ids = cfg.at("ids").get<F>();
  require(ids.size() >= 2 && ids.size() <= 32 &&
          set<string>(ids.begin(), ids.end()).size() == ids.size());
  const auto &u = cfg.at("roster");
  require(u.is_object() && u.size() <= 250 && !u.empty());
  J board;
  for (auto &[code, m] : u.items()) {
    require(digits(code, 6));
    auto kind = label(m, "kind");
    require(kind == "ETF" || kind == "LOF");
    label(m, "name");
    board[code] = J::array({kind, label(m, "stratum")});
  }
  return hash256(J::array({SCOPE, PLAN, RULE, ids, board}).dump());
}
bool currentSource(const J &q, const Timed &t) {
  auto source = integer(q, "source_ms"), available = integer(q, "available_ms"),
       received = integer(q, "received_ms"),
       validated = integer(q, "validated_ms");
  if (!(source <= available && available <= received && received <= validated &&
        validated <= t.cutoff))
    return false;
  if (integer(q, "expires_ms") <= t.cutoff)
    return false;
  if (bj(source).substr(0, 8) != t.day)
    return false;
  if (t.close()) {
    // The ML10 capture-close evidence expires at 15:02. It never qualifies as
    // an official close.
    if (source % 1000 != 0 || bj(source).substr(8) != "150000" ||
        q.at("evidence") != "official_final")
      return false;
  } else if (q.at("evidence") != "intraday" || t.cutoff - source > 120000)
    return false;

  return true;
}
struct Inputs {
  string error;
  V returns;
};
Inputs indices(const J &feed, const J &cfg, const Timed &t) {
  if (!feed.contains("indices"))
    return {"input_missing", {}};
  try {
    auto &q = feed.at("indices");
    auto previous = priorDay(t);
    require(q.at("previous_session") == previous && q.at("complete") == true &&
            sha(label(q, "version")));
    auto &rows = q.at("columns");
    require(rows.is_array() && rows.size() == cfg.at("ids").size());
    V a;
    I earliest = t.cutoff, latest = 0;
    for (auto &col : rows) {
      auto id = label(col, "id");
      require(id == cfg.at("ids").at(a.size()).get<string>() &&
              sha(label(col, "version")));
      require(integer(col, "validated_ms") <= integer(feed, "validated_ms"));
      if (id.ends_with(":lag1")) {
        auto src = integer(col, "source_ms"),
             known = integer(col, "available_ms"),
             got = integer(col, "received_ms"),
             verified = integer(col, "validated_ms");
        require(src <= known && known <= got && got <= verified &&
                verified <= t.cutoff);
        require(col.at("evidence") == "official_final" &&
                bj(src) == previous + "150000" &&
                integer(col, "expires_ms") > t.cutoff);
      } else if (!currentSource(col, t))
        return {"expired", {}};
      if (!id.ends_with(":lag1")) {
        auto s = integer(col, "source_ms");
        earliest = min(earliest, s);
        latest = max(latest, s);
      }
      auto x = val(col, "return", -.5, .5);
      require(abs(x) < .5);
      a.push_back(x);
    }
    require(latest > 0 && latest - earliest <= 60000);
    return {"", move(a)};
  } catch (...) {
    return {"input_missing", {}};
  }
}
struct Quote {
  string value, time, state;
};
Quote trade(const J &f, const Timed &t, I feedTime) {
  if (f.contains("trade"))
    try {
      auto &q = f.at("trade");
      if (integer(q, "validated_ms") > feedTime)
        return {"", "", "price_expired"};
      if (!currentSource(q, t))
        return {"", "", "price_expired"};
      require(q.at("positive_trade") == true && q.at("same_unit") == true &&
              q.at("unadjusted") == true && val(q, "volume", 1e-8, 1e16) > 0 &&
              sha(label(q, "version")));
      auto price = label(q, "price");
      positive(price);
      return {price, bj(integer(q, "source_ms")), ""};
    } catch (...) {
    }
  return {"", "", "price_missing"};
}
J valuation(const J &model, const string &code, const Inputs &x, const J &base,
            const Timed &t, const History &h, I batchAt) {
  J raw = {{"nav", "input_missing"}, {"nav_eligible", false}};
  if (!base.contains("anchor"))
    return raw;
  auto &an = base.at("anchor");
  try {
    auto visible = integer(an, "visible_ms");
    auto date = label(an, "day");
    require(visible <= batchAt && stamp(date, true) < stamp(t.day, true) &&
            date <= bj(visible).substr(0, 8));
    require(sha(label(an, "version")));
    raw["anchor"] = val(an, "value");
    raw["anchor_day"] = date;
    raw["anchor_version"] = an.at("version");
    if (model.is_null() || !model.at("fits").contains(code)) {
      raw["nav"] = "no_release";
      return raw;
    }
    if (!x.error.empty()) {
      raw["nav"] = x.error;
      return raw;
    }
    if (date != priorDay(t)) {
      raw["nav"] = "expired";
      return raw;
    }
    auto &actions = base.at("actions");
    require(actions.at("verified") == true &&
            integer(actions, "validated_ms") <= batchAt &&
            sha(label(actions, "version")));
    auto &a = model.at("fits").at(code);
    ml08::Week fit;
    fit.version = label(a, "version");
    require(sha(fit.version));
    fit.release = stoll(label(model, "from"));
    fit.until = stoll(label(model, "until"));
    fit.cls.w = a.at("cls").get<V>();
    require(fit.cls.w.size() == x.returns.size());
    require(abs(accumulate(fit.cls.w.begin(), fit.cls.w.end(), 0.) - 1) < 1e-7);
    for (auto v : fit.cls.w)
      require(isfinite(v) && v >= 0 && v <= 1);
    fit.inner = a.at("inner").get<vector<V>>();
    fit.outer = a.at("outer").get<vector<V>>();
    for (const auto &rows : {&fit.inner, &fit.outer})
      for (auto &row : *rows)
        require(row.size() == x.returns.size());
    auto at = stoll(t.point());
    auto dividend = val(actions, "dividend", 0), split = val(actions, "split");
    auto p =
        ml08::predict(fit, at, x.returns, raw.at("anchor"), dividend, split);
    if (p.status != "approx" || fit.outer.size() != 64 || fit.inner.empty()) {
      // Preserve a valid CLS point when only the outer envelope is unavailable.
      fit.inner.clear();
      fit.outer.clear();
      p = ml08::predict(fit, at, x.returns, raw.at("anchor"), dividend, split);
      require(p.status == "point");
    }
    auto point = freezePoint({p.cls, p.lo, p.hi}, calibrate(h, t.cutoff));
    raw.update(point);
    raw["model_version"] = fit.version;
  } catch (...) {
    raw["nav"] = "input_missing";
    raw["nav_eligible"] = false;
  }
  return raw;
}
struct Batch {
  J event, view;
};
Batch compute(const J &cfg, const J &feed, const J &model, const Timed &t,
              const string &series, map<string, History> &histories) {
  require(t.supported() && feed.at("authorized") == true &&
          feed.at("scope") == SCOPE && feed.at("series") == series);
  require(integer(feed, "received_ms") <= integer(feed, "validated_ms") &&
          integer(feed, "validated_ms") <= t.cutoff);
  require(feed.at("funds").is_object() &&
          feed.at("funds").size() <= cfg.at("roster").size());
  for (auto &[k, _] : feed.at("funds").items())
    require(cfg.at("roster").contains(k));
  J event = {{"scope", SCOPE},
             {"plan", PLAN},
             {"rule", RULE},
             {"series", series},
             {"point", t.point()},
             {"decision_ms", t.at},
             {"input", hash256(feed.dump())},
             {"source_version", label(feed, "version")},
             {"sequence", integer(feed, "sequence")},
             {"approval", hash256(cfg.dump())}};
  J view = {{"version", "style.v3"}, {"rule", RULE},
            {"day", iso(t.day)},     {"clock", clockText(t.point())},
            {"evidence", SCOPE},     {"source", label(cfg, "source")},
            {"funds", J::array()}};
  if (!model.is_null()) {
    event["model"] = view["model"] = label(model, "hash");
    auto r = label(model, "release");
    view["release"] = iso(r) + " " + clockText(r);
  }
  auto x = indices(feed, cfg, t);
  // Freeze every NAV before any contemporaneous exchange price is inspected.
  for (auto &[code, m] : cfg.at("roster").items()) {
    const auto &f = feed.at("funds").contains(code) ? feed.at("funds").at(code)
                                                    : J::object();
    J base = J::object();
    for (auto k : {"anchor", "actions"})
      if (f.contains(k))
        base[k] = f.at(k);
    auto raw = valuation(model, code, x, base, t, histories[code],
                         integer(feed, "validated_ms"));
    raw["kind"] = m.at("kind");
    raw["stratum"] = m.at("stratum");
    event["funds"][code] = raw;
  }
  event["before_price"] = hash256(event.at("funds").dump());
  for (auto &[code, m] : cfg.at("roster").items()) {
    auto &raw = event.at("funds").at(code);
    auto q =
        feed.at("funds").contains(code)
            ? trade(feed.at("funds").at(code), t, integer(feed, "validated_ms"))
            : Quote{"", "", "price_missing"};
    if (!q.value.empty())
      raw["price_time"] = q.time;
    direction(raw, q.value, q.state);
    view["funds"].push_back(projectFund(code, m, raw, histories[code],
                                        cfg.value("coverage_verified", false)));
  }
  return {move(event), move(view)};
}
} // namespace style::v3
