#pragma once
#include "store.hpp"
// C5 does not change the V3 reader, historical outputs or scoring pipeline.
// The original live-score projection remains a *private* shadow.
// The outward gate has no ranking or quotas. Both refer to the same
// already-frozen CLS prediction and the same pre-label observation cut.
namespace c5 {
constexpr string_view PRIMARY = "strict-z2.v1", SHADOW = "s1.v3";
string ledgerLane(const string &series, string_view strategy,
                  const string &slot) {
  check(sha(series) && digits(slot, 6));
  return hash256(J::array({series, strategy, slot}).dump());
}
bool above(double m, double q) {
  check(isfinite(m) && m >= 0 && isfinite(q) && q >= 0);
  return m / max(q, 1.) > 2;
}
void strictSide(J &f) {
  const auto old = label(f, "direction");
  const bool common = f.at("direction_eligible") == true;
  f["shadow"] = {
      {"strategy", SHADOW}, {"eligible", common}, {"direction", old}};
  if (!common)
    return;
  check(f.contains("price") && f.contains("cls") && f.contains("price_time"));
  check(f.contains("model_version") && sha(label(f, "model_version")) &&
        f.contains("anchor"));
  check(f.at("q_n").is_number_integer() && f.at("q_n") >= 60 &&
        f.at("q_n") <= 126);
  double q = val(f, "q", 0);
  auto v = label(f, "cls");
  double x = positive(v);
  auto s = sel::score(v, x, x, label(f, "price"), q);
  check(s.status == "ok" && isfinite(s.m) && s.m >= 0);
  f["strict"] = {{"strategy", PRIMARY},
                 {"m", s.m},
                 {"Z", s.m / max(q, 1.)},
                 {"sign", s.sign}};
  if (s.sign == 0)
    f["direction"] = "parity";
  else if (above(s.m, q))
    f["direction"] = s.sign > 0 ? "premium" : "discount";
  else
    f["direction"] = old == "crosses_parity" ? "crosses_parity" : "abstain";
}
void separate(J &event) {
  auto slot = label(event, "point").substr(8), series = label(event, "series");
  event["strategy"] = PRIMARY;
  event["lane"] = ledgerLane(series, PRIMARY, slot);
  event["shadow_lane"] = ledgerLane(series, SHADOW, slot);
  for (auto &row : event.at("funds"))
    strictSide(row);
}
void stripe(const J &event, const string &series, const string &slot) {
  check(event.at("strategy") == PRIMARY &&
        event.at("lane") == ledgerLane(series, PRIMARY, slot) &&
        event.at("shadow_lane") == ledgerLane(series, SHADOW, slot));
}
} // namespace c5
