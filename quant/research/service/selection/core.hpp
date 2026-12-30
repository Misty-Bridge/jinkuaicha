#pragma once
#include "../../indices/cn_calendar.hpp"
#include "../../model/selective/selective.hpp"
#include "../receipts.hpp"
#include "../snapshot.hpp"
#include <charconv>
#include <numeric>
#include <optional>
#include <tuple>

namespace style::v3 {
namespace sel = ml08::selective;
constexpr string_view PLAN =
    "b12354038cb7f669dd36fa92b4f54e765a55780fe29430a87f068c8a5b774598";
constexpr string_view RULE = STYLE_RULE;
constexpr string_view SCOPE = STYLE_EVIDENCE;
bool sha(const string &s) {
  return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == s.npos;
}
string iso(const string &s) {
  stamp(s.substr(0, 8), true);
  return s.substr(0, 4) + "-" + s.substr(4, 2) + "-" + s.substr(6, 2);
}
string clockText(const string &s) {
  stamp(s);
  return s.substr(8, 2) + ":" + s.substr(10, 2) + ":" + s.substr(12, 2);
}
string decimal(double x) {
  require(isfinite(x) && x >= 1e-8 && x <= 1e7);
  char b[64];
  auto [end, ec] = to_chars(std::begin(b), std::end(b), x, chars_format::fixed);
  require(ec == errc{});
  return {b, end};
}
double positive(const string &s) {
  sel::sign_decimal(s, "1");
  double x;
  auto [p, ec] =
      from_chars(s.data(), s.data() + s.size(), x, chars_format::fixed);
  require(p == s.data() + s.size() && ec == errc{} && isfinite(x) &&
          x >= 1e-8 && x <= 1e7);
  return x;
}
I integer(const J &d, const char *key) {
  auto &v = d.at(key);
  require(v.is_number_integer() && v.get<I>() > 0);
  return v.get<I>();
}
string hashOf(J d) {
  d.erase("hash");
  return hash256(d.dump());
}
struct Tally {
  int base = 0, scorable = 0, answered = 0, labeled = 0;
  void add(bool eligible, bool accepted, bool revealed) {
    require(!accepted || eligible);
    ++base;
    scorable += eligible;
    answered += accepted;
    labeled += accepted && revealed;
  }
  J view() const {
    return {{"base", base},
            {"scorable", scorable},
            {"answered", answered},
            {"labeled", labeled}};
  }
};
struct Label {
  I known_ms;
  string day, version;
  double signed_bp, anchor_bp;
};
struct Calibration {
  int n = 0;
  double q = ml08::NA, qH = ml08::NA, median = ml08::NA, p05 = ml08::NA,
         p95 = ml08::NA;
};
struct History {
  optional<Calibration> prepared;
  vector<Label> errors;
  vector<double> prior_risks;
  Tally nav, direction;
  string first, last;
  J window() const {
    require(nav.base == direction.base && nav.base > 0 && nav.base <= 126);
    return {{"from", iso(first)},
            {"to", iso(last)},
            {"nav", nav.view()},
            {"direction", direction.view()}};
  }
};
// No quote or price-based filter is visible to the point selector.
struct Forecast {
  double point, lo, hi;
};
Calibration calibrate(const History &h, I cutoff_ms) {
  if (h.prepared)
    return *h.prepared;
  auto v = h.errors;
  erase_if(v, [&](const Label &x) { return x.known_ms > cutoff_ms; });
  sort(v.begin(), v.end(), [](auto &a, auto &b) {
    return tie(a.known_ms, a.day, a.version) <
           tie(b.known_ms, b.day, b.version);
  });
  set<string> used;
  vector<sel::Residual> rows;
  auto decision = bj(cutoff_ms);
  auto slot = decision.substr(8);
  for (auto &e : v) {
    if (!used.insert(e.day).second)
      continue;
    require(e.known_ms > 0 && e.day < decision.substr(0, 8) && sha(e.version));
    require(isfinite(e.signed_bp) && e.anchor_bp >= 0 && isfinite(e.anchor_bp));
    rows.push_back({stoll(e.day + slot), stoll(bj(e.known_ms)), e.signed_bp,
                    e.anchor_bp, e.version});
  }
  // Millisecond order must be resolved before the selector's second-resolution
  // clock.
  if (rows.size() > 126)
    rows.erase(rows.begin(), rows.end() - 126);
  auto result = sel::calibrate_log(move(rows), stoll(decision), stoi(slot));
  require(result.status == "ok" || result.status == "history_short");
  return {result.n,   result.q,  result.qH, sel::median(h.prior_risks),
          result.p05, result.p95};
}
J freezePoint(const Forecast &f, const Calibration &c) {
  auto p = sel::nav_score(f.point, f.lo, f.hi, c.q, c.qH, c.median);
  // Store valid interior estimates regardless of acceptance. Only the private
  // ledger ever sees them.
  J raw = {{"cls", decimal(f.point)},
           {"q_n", c.n},
           {"nav", "bounds_invalid"},
           {"nav_eligible", false}};

  if (isfinite(c.q))
    raw["q"] = c.q;
  if (isfinite(c.qH))
    raw["qH"] = c.qH;
  if (isfinite(c.p05) && isfinite(c.p95)) {
    raw["p05"] = c.p05;
    raw["p95"] = c.p95;
  }
  if (isfinite(c.median))
    raw["median"] = c.median;
  if (!isfinite(f.lo) || !isfinite(f.hi) ||
      !(f.lo > 0 && f.lo <= f.point && f.point <= f.hi))
    return raw;
  raw["lo"] = f.lo;
  raw["hi"] = f.hi;
  if (isfinite(p.R))
    raw["R"] = p.R;
  raw["nav_eligible"] = p.status == "ok" || p.status == "anchor_limit" ||
                        p.status == "median_limit";
  if (p.answer)
    raw["nav"] = "accepted";
  else if (p.status == "history_short")
    raw["nav"] = "insufficient_history";
  else if (p.status == "anchor_limit")
    raw["nav"] = "anchor_better";
  else if (p.status == "median_limit")
    raw["nav"] = "risk_high";
  return raw;
}
void direction(J &raw, string price, string priceState) {
  raw["direction_eligible"] = false;
  if (price.empty()) {
    raw["direction"] = priceState;
    return;
  }
  raw["price"] = price;
  if (!raw.contains("cls")) {
    raw["direction"] = raw.at("nav");
    return;
  }
  if (!raw.contains("lo")) {
    // S0 can be audited without a style envelope. No S1 or B is imputed.
    if (raw.contains("q")) {
      auto cls = label(raw, "cls");
      auto v = positive(cls);
      auto reference = sel::score(cls, v, v, price, raw.at("q"));
      if (reference.status == "ok")
        raw["base_only"] = {{"s0", reference.s0},
                            {"m", reference.m},
                            {"base", reference.base},
                            {"sign", reference.sign}};
    }
    raw["direction"] = "bounds_invalid";
    return;
  }
  if (!raw.contains("q")) {
    raw["direction"] = "insufficient_history";
    return;
  }
  auto cls = raw.at("cls").get<string>();
  auto z = sel::score(cls, raw.at("lo"), raw.at("hi"), price, raw.at("q"));
  if (z.status != "ok") {
    raw["direction"] = "bounds_invalid";
    return;
  }
  raw["direction_eligible"] = true;
  raw["score"] = {{"s0", z.s0}, {"s1", z.s1},     {"m", z.m},
                  {"B", z.B},   {"sign", z.sign}, {"base", z.base}};
  if (z.sign == 0 || (sel::sign_decimal(price, decimal(raw.at("lo"))) >= 0 &&
                      sel::sign_decimal(price, decimal(raw.at("hi"))) <= 0)) {
    raw["direction"] = "crosses_parity";
  } else if (z.answer) {
    require(z.s1 > 0 && z.sign != 0);
    raw["direction"] = z.sign > 0 ? "premium" : "discount";
  } else
    raw["direction"] = "abstain";
}
J projectFund(string code, const J &meta, const J &internal, const History &h,
              bool showCoverage) {
  J r = {{"name", label(meta, "name")},
         {"kind", label(meta, "kind")},
         {"code", code},
         {"nav", {{"status", internal.at("nav")}}},
         {"direction", internal.at("direction")}};
  if (internal.contains("anchor")) {
    double anchor = val(internal, "anchor");
    r["anchor"] = {{"value", anchor},
                   {"date", iso(label(internal, "anchor_day"))}};
    if (internal.contains("price")) {
      r["nominal_bp"] =
          (positive(internal.at("price").get<string>()) / anchor - 1) * 10000;
      r["price_time"] = clockText(label(internal, "price_time"));
    }
  }
  if (internal.at("nav") == "accepted") {
    require(internal.at("nav_eligible") == true && r.contains("anchor"));
    r["nav"]["estimate"] = positive(label(internal, "cls"));
    r["nav"]["lower"] = val(internal, "lo");
    r["nav"]["upper"] = val(internal, "hi");
  }
  if (showCoverage && h.nav.base)
    r["recent"] = h.window();
  return r;
}
} // namespace style::v3
