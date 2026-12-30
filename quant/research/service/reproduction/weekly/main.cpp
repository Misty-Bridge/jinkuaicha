#include "sources.hpp"
using namespace weekly;
namespace {
const char *phase = "init";
J core(const J &identity, const J &base) {
  return {{"schema", schema},
          {"scope", "internal_research"},
          {"formal_eligible", false},
          {"published", false},
          {"target_week", target},
          {"rule", RULE},
          {"identity", identity.at("hash")},
          {"series", identity.at("series")},
          {"baseline", base.at("hash")},
          {"ids", ids()},
          {"plan", PLAN},
          {"grid", "price12_lagBond1"},
          {"roster_hash", LIST},
          {"window", 252},
          {"minimum_pairs", 126},
          {"extreme_pairs", 32},
          {"publication_grant", false},
          {"first_seen_labels", 0},
          {"calendar_approval", "private_local_only"},
          {"calendar_approval_sha256", calendarPin},
          {"calendar_approved_ms", calendarFrom}};
}
J prepare(const Path &p, fs::path calendarRoot) {
  auto dest = p.state / "sealed.json";
  check(!exists(dest) && !exists(p.state / "candidates"));
  auto started = ms();
  timing(started);
  phase = "calendar";
  auto checked = captureCalendar(calendarRoot, started);
  auto calendarReview = calendarCheck(checked, started);
  phase = "baseline";
  auto base = bootstrap(p);
  check(integer(base, "sealed_ms") >= calendarFrom);
  auto profileData = profile(base);
  auto id = c5::identity(p, profileData);
  auto seal = core(id, base);
  seal["began_ms"] = started;
  seal["calendars"] = move(checked);
  seal["calendar_check"] = move(calendarReview);
  phase = "sources";
  seal["source"] = indexEvidence(p.source / "indices/extra");
  phase = "features";
  auto clock = ms();
  auto features = rederive(seal.at("source"), clock);
  seal["panel"] = features.coverage;
  phase = "coverage";
  seal["fund_review"] = auditFunds(p, base, features.panel, clock);
  auto ready = ms();
  check(started <= clock && clock <= ready &&
        bj(clock).substr(0, 8) == bj(ready).substr(0, 8));
  check((bj(clock).substr(8) < "150000") == (bj(ready).substr(8) < "150000"));
  timing(ready);
  seal["as_of_ms"] = clock;
  seal["validated_ms"] = ready;
  phase = "freeze";
  save(dest, seal);
  auto digest = label(verified(dest), "hash");
  check(digest == hashOf(seal));
  return {{"input_sha256", digest},
          {"validated_ms", ready},
          {"date", bj(ready)},
          {"target_week", target},
          {"published", false}};
}
void persist(const fs::path &file, const J &record, bool write) {
  if (write && !exists(file))
    save(file, record);
  check(verified(file).at("hash") == hashOf(record));
}
J review(const Path &p, const string &pin, bool write) {
  phase = "validate";
  auto seal = verified(p.state / "sealed.json");
  check(sha(pin) && seal.at("hash") == pin);
  auto baseline = verified(p.state / "baseline.json");
  auto cfg = profile(baseline);
  check(exists(p.state / "identity.json"));
  auto id = c5::identity(p, cfg);
  auto expected = core(id, baseline);
  for (auto &[k, v] : expected.items())
    check(seal.at(k) == v);
  auto at = integer(seal, "as_of_ms"), ready = integer(seal, "validated_ms");
  check(calendarFrom <= integer(seal, "began_ms") &&
        calendarFrom <= integer(baseline, "sealed_ms") &&
        integer(seal, "began_ms") <= at && at <= ready && ready <= ms());
  timing(ready);
  check(calendarCheck(seal.at("calendars"), at) == seal.at("calendar_check"));
  auto features = rederive(seal.at("source"), at);
  auto &panel = features.panel;
  check(features.coverage == seal.at("panel") &&
        auditFunds(p, baseline, panel, at) == seal.at("fund_review"));
  panel.version = pin;
  auto parts = seal.at("fund_review").at("usable_pairs");
  auto start = string(target);
  J out;
  if (write) {
    auto begin = ms();
    timing(begin);
    check(begin >= ready);
    phase = "fit";
    out = stage(p, cfg, baseline, Book{}, panel, begin);
  } else {
    auto result = verified(p.state / "review.json");
    check(result.at("input_sha256") == pin);
    out = verified(family(p, start, label(result, "candidate")) /
                   "manifest.json");
  }
  phase = "cross-check";
  auto first = integer(out, "training_ms"), end = integer(out, "sealed_ms");
  timing(first);
  timing(end);
  check(first >= ready && end >= first && end <= ms() &&
        out.at("release") == bj(end));
  auto window = dates();
  auto tail = distance(upper_bound(window.begin(), window.end(), panel.high),
                       window.end());
  check(out.at("window_end") == panel.window_end &&
        out.at("missing_tail_sessions") == tail);
  auto &input = out.at("input");
  auto model = label(out, "id");
  check(hashOf(input) == model && out.at("series") == expected.at("series") &&
        input.at("series") == out.at("series"));
  check(input.at("start") == target && input.at("stop") == plusDay(start, 7) &&
        input.at("index_version") == pin &&
        input.at("fund_version") == Book{}.head && input.at("sequence") == 0);
  for (auto k : {"rule", "ids", "plan"})
    check(out.at(k) == expected.at(k) && input.at(k) == expected.at(k));
  check(input.at("baseline") == baseline.at("hash") &&
        input.at("scope") == "local" && out.at("scope") == "local");
  check(out.at("from") == start + "000000" &&
        out.at("until") == plusDay(start, 7) + "000000" &&
        out.at("max_day") == panel.high &&
        out.at("sessions") == panel.points.size() &&
        out.at("parts").size() == parts.size());
  J weights = expected, summary = expected;
  for (auto q : {&weights, &summary}) {
    (*q)["input_sha256"] = pin;
    (*q)["sealed_ms"] = end;
    (*q)["candidate"] = model;
    (*q)["manifest_sha256"] = out.at("hash");
    (*q)["last_features_day"] = panel.high;
    (*q)["window_end"] = panel.window_end;
    (*q)["missing_tail_sessions"] = tail;
  }
  weights["schema"] = "ml05.weights.preview.v1";
  weights["funds"] = J::object();
  int withSet = 0;
  J counts = J::object();
  for (auto &[code, n] : parts.items()) {
    auto fit = part(p, out, code);
    check(n.is_number_integer() && n >= 0 && n <= panel.points.size() &&
          fit.at("days") == n && fit.at("unpaired").is_number_integer() &&
          fit.at("unpaired") == panel.points.size() - n.get<size_t>());
    string status = label(fit, "status");
    inc(counts, status);
    J row = {{"n", n},
             {"status", status},
             {"version", nullptr},
             {"weights", nullptr}};
    if (status == "ok" || status == "point_only") {
      auto w = fit.at("cls").get<V>();
      check(n >= 126 && w.size() == 12 && sha(label(fit, "version")) &&
            fit.at("to") <= panel.high);
      for (auto x : w)
        check(isfinite(x) && x >= 0 && x <= 1);
      check(abs(accumulate(w.begin(), w.end(), 0.) - 1) < 1e-7);
      if (status == "ok") {
        check(fit.at("outer").size() == 64 && !fit.at("inner").empty());
        ++withSet;
      }
      row["weights"] = w;
      row["version"] = fit.at("version");
    } else
      check(status == "history_short" || status == "fit_invalid");
    weights["funds"][code] = move(row);
  }
  check(out.at("ready") == withSet && out.at("stats") == counts);
  summary["schema"] = "ml05.fit.review.v1";
  summary["training_ms"] = first;
  summary["validated_ms"] = ready;
  summary["calendar_check"] = seal.at("calendar_check");
  summary["panel"] = features.coverage;
  summary["stats"] = counts;
  summary["weights_sha256"] = hashOf(weights);
  summary["frozen_returns_checked"] =
      seal.at("source").at("frozen_returns_checked");
  auto extra = seal.at("fund_review");
  extra.erase("usable_pairs");
  auto &rows = extra.at("count_by_day");
  for (auto i = rows.begin(); i != rows.end();)
    if (i.key() < "20261224")
      i = rows.erase(i);
    else
      ++i;
  summary["fund_review"] = move(extra);
  // No model or reader consumes these files. review.json is the commit marker.
  phase = "persist";
  persist(p.state / "weights-only.json", weights, write);
  persist(p.state / "review.json", summary, write);
  return {{"review", hashOf(summary)},
          {"candidate", model},
          {"sealed", bj(end)},
          {"weights", hashOf(weights)},
          {"counts", counts},
          {"target_week", target},
          {"last_features_day", panel.high},
          {"input_sha256", pin},
          {"published", false}};
}
} // namespace
int main(int argc, char **argv) try {
  umask(0077);
  rlimit memory{128 << 20, 128 << 20};
  check(setrlimit(RLIMIT_AS, &memory) == 0);
  check(argc >= 2);
  string op = argv[1];
  check((op == "prepare" && argc == 5) ||
        ((op == "fit" || op == "verify") && argc == 4));
  bool initial = op == "prepare";
  Path p{initial ? fs::absolute(argv[2]) : fs::path{},
         fs::absolute(argv[initial ? 3 : 2])};
  if (initial)
    fs::create_directories(p.state);
  check(is_directory(p.state) && !is_symlink(p.state));
  auto lock =
      open(p.state.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  check(lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) == 0);
  J result = initial ? prepare(p, argv[4]) : review(p, argv[3], op == "fit");
  cout << result.dump() << '\n';
  return 0;
} catch (...) {
  cerr << "style-week-review: " << phase
       << ": refused invalid input, stale clock, conflicting identity or "
          "incomplete handoff\n";
  return 1;
}
