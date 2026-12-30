#pragma once
#include "fit.hpp"
#include "strict.hpp"
namespace c5 {
struct Outcome {
  int complete = 0, answered = 0, checked = 0, waiting = 0, lost = 0,
      correct = 0;
  double loss = 0;
  void note(bool eligible, bool accepted, bool known, bool timedOut) {
    require(!accepted || eligible);
    complete += eligible;
    answered += accepted;
    if (!accepted)
      return;
    if (known)
      ++checked;
    else if (timedOut)
      ++lost;
    else
      ++waiting;
  }
  J output(bool point) const {
    require(checked + waiting + lost == answered);
    J x = {{"complete", complete},
           {"answered", answered},
           {"checked", checked},
           {"pending", waiting},
           {"unavailable", lost}};
    if (checked >= 60) {
      if (point)
        x["mae_bp"] = loss / checked;
      else
        x["correct"] = correct;
    }
    return x;
  }
};
struct Traces {
  string first, last;
  int base = 0;
  Outcome point, side, premium, discount;
  static J bySign(const Outcome &x) {
    check(x.answered == x.checked + x.waiting + x.lost &&
          x.checked >= x.correct);
    return {{"answered", x.answered},
            {"checked", x.checked},
            {"wrong", x.checked - x.correct},
            {"pending", x.waiting},
            {"unavailable", x.lost}};
  }
  J errors = J::array();
  J show() const {
    require(base > 0 && base <= 126);
    return {{"base", base},
            {"from", iso(first)},
            {"to", iso(last)},
            {"nav", point.output(true)},
            {"direction", side.output(false)},
            {"premium", bySign(premium)},
            {"discount", bySign(discount)},
            {"errors", errors}};
  }
};
bool pastLimit(const string &day, const Timed &t) {
  auto d = floor<days>(stamp(day, true));
  int n = 0;
  for (int i = 0; i < 30 && n < 5; ++i) {
    auto session = idx::cn_session(++d);
    if (!session)
      return false;
    if (*session)
      ++n;
  }
  return n == 5 && t.point() >= dayKey(d) + "150500";
}
// Resolve answered outcomes against first publications only, separately
// from calibration (which includes valid predictions that were withheld).
J traces(Archive &archive, const Timed &t) {
  map<string, Traces> all;
  auto dir = archive.events(t.slot);
  F dates;
  if (!exists(dir))
    return J::object();
  for (auto &f : fs::directory_iterator(dir)) {
    if (f.path().extension() != ".json")
      continue;
    auto day = f.path().stem().string();
    stamp(day, true);
    if (day < t.day)
      dates.push_back(day);
  }
  check(dates.size() <= 4096);
  sort(dates.begin(), dates.end());
  if (dates.size() > 126)
    dates.erase(dates.begin(), dates.end() - 126);
  for (auto &day : dates) {
    auto d = archive.read(dir / (day + ".json"));
    stripe(d, archive.series, t.slot);
    auto sealed = integer(d, "sealed_ms");
    check(d.at("point") == day + t.slot && sealed < t.cutoff);
    auto target = archive.dir / "labels" / (day + ".json");
    J labels = exists(target) ? archive.read(target) : J();
    bool passed = pastLimit(day, t);
    for (auto &[code, f] : d.at("funds").items()) {
      bool verified = false, late = passed;
      string value;
      if (!labels.is_null() && labels.at("funds").contains(code)) {
        auto &a = labels.at("funds").at(code);
        if (integer(a, "known_ms") <= t.cutoff) {
          verified = integer(a, "first_visible_ms") > sealed;
          late = !verified;
          if (verified)
            value = label(a, "nav");
        }
      }
      auto &x = all[code];
      if (!x.base)
        x.first = day;
      ++x.base;
      x.last = day;
      bool estimate = f.at("nav") == "accepted";
      bool side =
          f.at("direction") == "premium" || f.at("direction") == "discount";
      x.point.note(f.at("nav_eligible"), estimate, verified, late);
      x.side.note(f.at("direction_eligible"), side, verified, late);
      if (estimate && verified) {
        auto loss = abs(log(positive(label(f, "cls")) / positive(value))) * 1e4;
        x.errors.push_back(J::array({iso(day), loss}));
        x.point.loss += loss;
      }
      if (side) {
        const bool premium = f.at("direction") == "premium";
        auto &sideCount = premium ? x.premium : x.discount;
        sideCount.note(true, true, verified, late);
        if (verified) {
          int sign = sel::sign_decimal(label(f, "price"), value);
          bool hit = sign == (premium ? 1 : -1);
          x.side.correct += hit;
          sideCount.correct += hit;
        }
      }
    }
  }
  J output = J::object();
  for (auto &[code, h] : all)
    output[code] = h.show();
  return output;
}
J fitView(const J &a, const J &previous) {
  if (a.is_null() || (a.at("status") != "ok" && a.at("status") != "point_only"))
    return nullptr;
  J f = {{"weights", a.at("cls")},
         {"version", a.at("version")},
         {"n", a.at("days")},
         {"rmse_bp", a.at("rmse_bp")},
         {"from", iso(label(a, "from"))},
         {"to", iso(label(a, "to"))}};
  if (a.contains("r2"))
    f["r2"] = a.at("r2");
  if (!previous.is_null() && previous.contains("cls")) {
    check(previous.at("cls").size() == a.at("cls").size() &&
          a.at("code") == previous.at("code"));
    f["previous"] = previous.at("cls");
    f["previous_version"] = previous.at("version");
  }
  return f;
}
J weekly(const J &m, string status) {
  auto issued = m.contains("approved_ms") ? bj(integer(m, "approved_ms"))
                                          : label(m, "release");
  return {{"status", status},
          {"version", m.at("hash")},
          {"from", iso(label(m, "from"))},
          {"until", iso(label(m, "until"))},
          {"sealed", iso(issued) + " " + clockText(issued)},
          {"training_end", iso(label(m, "max_day"))}};
}
J skeleton(const J &cfg, const string &ts, const string &mode, I generated) {
  auto series = universe(cfg);
  return {{"schema", "style.c5.v1"},
          {"strategy", PRIMARY},
          {"scope", SCOPE},
          {"rule", RULE},
          {"series", series},
          {"day", iso(ts)},
          {"clock", clockText(ts)},
          {"source", cfg.at("source")},
          {"mode", mode},
          {"calendar", idx::calendar_id},
          {"ids", cfg.at("ids")},
          {"generated_ms", generated},
          {"rights", SCOPE == "local"   ? "local_only"
                     : SCOPE == "paper" ? "paper_only"
                                        : "derived_only"},
          {"funds", J::array()}};
}
J showFund(const string &code, const J &meta, const J &raw, const J &style,
           const J &recent) {
  auto f = projectFund(code, meta, raw, History{}, false);
  if (raw.contains("barrier"))
    f["barrier"] = raw.at("barrier");
  if (!style.is_null())
    f["style"] = style;
  if (!recent.is_null())
    f["recent"] = recent;
  if (raw.contains("price") && raw.contains("anchor")) {
    check(f.contains("nominal_bp"));
    auto px = positive(label(raw, "price"));
    f["price"] = px;
    if (raw.at("nav") == "accepted" &&
        (raw.at("direction") == "premium" || raw.at("direction") == "discount"))
      f["adjusted_bp"] = (px / positive(label(raw, "cls")) - 1) * 10000;
  }
  if (raw.at("nav") == "accepted") {
    check(!style.is_null() && style.at("version") == raw.at("model_version") &&
          raw.at("q_n") >= 60);
    auto point = positive(label(raw, "cls"));
    auto low = point * exp(val(raw, "p05", -1e7) / 10000);
    auto high = point * exp(val(raw, "p95", -1e7) / 10000);
    check(low > 0 && high >= low && isfinite(high));
    f["nav"]["empirical"] = {
        {"lower", low}, {"upper", high}, {"n", raw.at("q_n")}};
  }
  return f;
}
J reference(const Path &p, const J &cfg, const J &base, const Book &book,
            const J &candidate, I at) {
  check(SCOPE != "forward" || candidate.is_null());
  auto d = skeleton(cfg, bj(at), "reference", at);
  if (!candidate.is_null()) {
    check(candidate.at("scope") == SCOPE &&
          integer(candidate, "sealed_ms") <= at);
    d["model"] = weekly(candidate, "candidate");
  }
  for (auto &[code, m] : cfg.at("roster").items()) {
    auto anchor =
        anchorOf(observed(p, base, book, code), bj(at).substr(0, 8), at, false);
    J raw = {{"nav", "no_release"}, {"direction", "price_missing"}};
    if (!anchor.is_null()) {
      raw["anchor"] = anchor.at("value");
      raw["anchor_day"] = anchor.at("day");
      if (SCOPE == "forward") {
        auto reason = anchorBarrier(label(anchor, "day"));
        if (!book.updated.at(code).at(label(anchor, "day")).sameUnit)
          reason = "unverified_unit";
        if (!reason.empty())
          raw["barrier"] = reason;
      }
    } else
      raw["nav"] = "input_missing";
    J style;
    if (!candidate.is_null())
      style = fitView(part(p, candidate, code), nullptr);
    d["funds"].push_back(showFund(code, m, raw, style, nullptr));
  }
  return d;
}
J fromEvent(const J &cfg, const J &event, const J &model, const J &styles,
            const J &scores, I at) {
  auto d = skeleton(cfg, label(event, "point"), "decision", at);
  stripe(event, label(d, "series"), label(event, "point").substr(8));
  check(event.at("scope") == SCOPE && event.at("series") == d.at("series") &&
        event.at("rule") == RULE);
  if (!model.is_null()) {
    check(event.at("model") == model.at("hash") &&
          model.at("series") == d.at("series"));
    d["model"] = weekly(model, "active");
  }
  for (auto &[code, m] : cfg.at("roster").items()) {
    auto &r = event.at("funds").at(code);
    d["funds"].push_back(
        showFund(code, m, r, styles.contains(code) ? styles.at(code) : J(),
                 scores.contains(code) ? scores.at(code) : J()));
  }
  return d;
}
} // namespace c5
