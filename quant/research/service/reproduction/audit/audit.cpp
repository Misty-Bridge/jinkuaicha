// Retrospective numerical verification. This program opens only sealed local
// research records and never creates predictions, approvals or releases.
#include "sources.hpp"
using namespace weekly;

namespace {
void remove_identity(J &f) {
  for (auto key : {"id", "hash", "version"})
    f.erase(key);
}
} // namespace

int main(int argc, char **argv) try {
  static_assert(SCOPE == "local");
  rlimit memory{128 << 20, 128 << 20};
  check(setrlimit(RLIMIT_AS, &memory) == 0);
  check(argc == 4);
  Path p{{}, fs::absolute(argv[1])};
  check(sha(argv[2]) && sha(argv[3]));
  const auto input = verified(p.state / "sealed.json");
  const auto summary = verified(p.state / "review.json");
  check(input.at("hash") == string(argv[2]) &&
        summary.at("hash") == string(argv[3]));
  check(input.at("schema") == schema &&
        summary.at("schema") == "ml05.fit.review.v1");
  check(summary.at("input_sha256") == input.at("hash"));
  for (auto record : {&input, &summary}) {
    check(record->at("scope") == "internal_research" &&
          record->at("formal_eligible") == false &&
          record->at("published") == false &&
          record->at("publication_grant") == false &&
          record->at("first_seen_labels") == 0 &&
          record->at("target_week") == target && record->at("plan") == PLAN &&
          record->at("ids") == ids() && record->at("roster_hash") == LIST &&
          record->at("grid") == "price12_lagBond1" &&
          record->at("window") == 252 && record->at("minimum_pairs") == 126 &&
          record->at("extreme_pairs") == 32 &&
          record->at("calendar_approval_sha256") == calendarPin &&
          record->at("calendar_approved_ms") == calendarFrom);
  }
  const auto at = integer(input, "as_of_ms");
  const auto training = integer(summary, "training_ms");
  const auto last = integer(summary, "sealed_ms");
  const auto checked = integer(input, "validated_ms");
  check(calendarFrom <= integer(input, "began_ms") &&
        integer(input, "began_ms") <= at && at <= checked &&
        checked <= training && training <= last && last <= ms());
  timing(training);
  timing(last);
  check(calendarCheck(input.at("calendars"), at) == input.at("calendar_check"));
  const auto baseline = verified(p.state / "baseline.json");
  const auto id = verified(p.state / "identity.json");
  check(baseline.at("hash") == input.at("baseline") &&
        id.at("hash") == input.at("identity") &&
        id.at("series") == input.at("series") &&
        id.at("rule") == input.at("rule") &&
        baseline.at("roster").size() == 200 &&
        integer(baseline, "sealed_ms") >= calendarFrom);
  auto features = rederive(input.at("source"), at);
  auto &panel = features.panel;
  check(features.coverage == input.at("panel") &&
        summary.at("panel") == features.coverage);
  check(auditFunds(p, baseline, panel, at) == input.at("fund_review"));
  const auto model = label(summary, "candidate");
  const auto begin = string(target);
  const auto week = verified(family(p, begin, model) / "manifest.json");
  check(week.at("hash") == summary.at("manifest_sha256") &&
        week.at("id") == model &&
        week.at("input").at("index_version") == input.at("hash") &&
        week.at("series") == id.at("series") &&
        week.at("rule") == id.at("rule") && week.at("scope") == "local" &&
        week.at("max_day") == panel.high &&
        week.at("training_ms") == training && week.at("sealed_ms") == last &&
        week.at("parts").size() == 200);
  size_t compared = 0;
  size_t n = 0;
  size_t weight_count = 0;
  for (auto &[code, row] : baseline.at("roster").items()) {
    check(digits(code, 6) && row.contains("receipt"));
    auto observed_nav = observed(p, baseline, Book{}, code);
    auto prior = part(p, week, code);
    auto result = estimate(code, label(id, "series"), panel, observed_nav,
                           begin, plusDay(begin, 7), training);
    remove_identity(prior);
    remove_identity(result);
    check(result == prior);
    n += result.at("days").get<size_t>();
    if (result.contains("cls"))
      weight_count += result.at("cls").size();
    ++compared;
  }
  cout << J{{"mode", "retrospective_numerical_check"},
            {"verified_at_ms", ms()},
            {"funds", compared},
            {"pairs", n},
            {"weights", weight_count},
            {"wrote_model", false},
            {"published", false}}
              .dump()
       << '\n';
  return 0;
} catch (...) {
  cerr << "style-review-audit: refused unverified or inconsistent evidence\n";
  return 1;
}
