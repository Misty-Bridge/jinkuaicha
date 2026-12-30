// Isolated clock. Optionally compare with caller-approved calendar evidence.
// Inputs, flags, model receipts and policy are entirely synthetic.
#include "../daily/lane.hpp"
#include "paper.hpp"
using namespace c5;
int main(int argc, char **argv) try {
  static_assert(SCOPE == "paper");
  umask(0077);
  ensure(argc == 2 || argc == 6);
  fs::path temp = argv[1];
  auto asOf = ms();
  J evidence = J::array();
  if (argc == 6) {
    fs::path source = argv[2];
    string first = argv[3], second = argv[4], third = argv[5];
    auto e = verifyYear(source, 2025, first, asOf);
    auto y = verifyYear(source, 2026, second, asOf);
    auto z = verifyYear(source, 2027, third, asOf);
    ensure(e.at("open") == 243 && y.at("open") == 242 && z.at("open") == 243);
    I used = integer(e, "verified_ms");
    reject([&] { verifyYear(source, 2025, first, used - 1); });
    ensure(verifyYear(source, 2025, first, used) == e);
    reject([&] { verifyYear(source, 2025, third, asOf); });
    reject([&] { verifyYear(source, 2024, first, asOf); });
    evidence = J::array({e, y, z});
  }
  ensure(!marketDay("20280103").has_value());
  auto sessions = calendar("20261231");
  ensure(sessions.size() == 252 && sessions.back() == "20261231");
  int a = 0, b = 0;
  for (int i = 0; i < 2; ++i)
    sessions.insert(sessions.begin(),
                    priorDay(Timed(untilMs(sessions.front() + "150500"))));
  for (auto &d : sessions) {
    ensure(marketDay(d) == true);
    if (d.starts_with("2025"))
      ++a;
    if (d.starts_with("2026"))
      ++b;
  }
  ensure(a == 12 && b == 242);
  for (string day : {"20270101", "20270102", "20270103"}) {
    ensure(marketDay(day) == false &&
           lastClose(untilMs(day + "180000")) == "20261231");
  }
  for (auto &s : slots)
    ensure(priorDay(Timed(untilMs("20270104" + s))) == "20261231");
  Path p{temp, temp / "case"};
  ensure(!exists(p.state));
  fs::create_directories(p.state);
  auto base = paperBase();
  auto cfg = profile(base);
  auto grant = paperGrant(cfg);
  makeIdentity(p, cfg);
  auto start = untilMs("20270104000000");
  string slot;
  ensure(command(untilMs("20270101180000"), grant, slot) == "stage");
  for (string day : {"20270102", "20270103"}) {
    ensure(command(untilMs(day + "175959"), grant, slot) == "sync");
    ensure(command(untilMs(day + "180000"), grant, slot) == "roll");
    ensure(command(untilMs(day + "185959"), grant, slot) == "roll");
    ensure(command(untilMs(day + "190000"), grant, slot) == "sync");
  }
  ensure(effective(p, cfg, grant, "20270104", start).is_null());

  // The requested end must never masquerade as a verified endpoint.
  auto simulated = untilMs("20270102180500");
  Book input;
  auto modelData = fakeTraining(cfg, "20261231", 4, simulated - 500, input);
  auto cut = [&](const set<string> &missing) {
    auto response = modelData;
    J rows = J::array(), omitted = J::array();
    for (auto &row : response.at("rows")) {
      auto d = label(row, "end").substr(0, 8);
      if (missing.contains(d))
        omitted.push_back({{"day", d}, {"reason", "missing_level"}});
      else
        rows.push_back(row);
    }
    response["rows"] = rows;
    response["version"] = hash256(rows.dump());
    response["omitted"] = omitted;
    response["valid_rows"] = rows.size();
    return response;
  };
  auto gap = cut({"20261228", "20261229", "20261230", "20261231"});
  auto gSeries = values(gap, "20261231", cfg, simulated);
  ensure(gSeries.high == "20261225" && gSeries.window_end == "20261231" &&
         gSeries.points.size() == 248);
  auto candidate =
      stage(p, cfg, base, input, gSeries, simulated, simulated + 2);
  ensure(candidate.at("max_day") == "20261225" &&
         candidate.at("window_end") == "20261231" &&
         candidate.at("missing_tail_sessions") == 4);
  reject([&] { promote(p, cfg, grant, candidate, simulated + 3); });
  ensure(effective(p, cfg, grant, "20270104", start).is_null());
  auto shortGap = values(cut({"20261229", "20261230", "20261231"}), "20261231",
                         cfg, simulated);
  ensure(shortGap.high == "20261228" && shortGap.points.size() == 249);
  auto before = stage(p, cfg, base, input, shortGap, simulated, simulated + 2);
  ensure(before.at("max_day") == "20261228" &&
         before.at("missing_tail_sessions") == 3 &&
         before.at("id") != candidate.at("id"));
  reject([&] { promote(p, cfg, grant, before, simulated + 3); });
  auto inside = values(cut({"20261229"}), "20261231", cfg, simulated);
  ensure(inside.high == "20261231" && inside.points.size() == 251);
  auto interior = stage(p, cfg, base, input, inside, simulated, simulated + 2);
  ensure(interior.at("missing_tail_sessions") == 0 &&
         interior.at("sessions") == 251);
  auto badState = gap;
  badState["omitted"].erase(0);
  reject([&] { values(badState, "20261231", cfg, simulated); });
  badState = gap;
  badState["valid_rows"] = 252;
  reject([&] { values(badState, "20261231", cfg, simulated); });
  badState = gap;
  badState["omitted"].at(0)["day"] = "20261229";
  reject([&] { values(badState, "20261231", cfg, simulated); });
  badState = gap;
  badState["omitted"].at(0)["reason"] = "unverified";
  reject([&] { values(badState, "20261231", cfg, simulated); });
  badState = gap;
  badState["omitted"].at(0)["day"] = "20261225";
  reject([&] { values(badState, "20261231", cfg, simulated); });
  badState = gap;
  badState["rows"].at(0)["visible_ms"] = simulated + 100;
  badState["version"] = hash256(badState.at("rows").dump());
  reject([&] { values(badState, "20261231", cfg, simulated); });
  gSeries.high = "20261231";
  reject(
      [&] { stage(p, cfg, base, input, gSeries, simulated, simulated + 4); });

  auto train = [&](string day, int n) {
    I at = untilMs(day + "180005");
    Book book;
    auto env = fakeTraining(cfg, lastClose(at), n, at - 1000, book);
    auto panel = values(env, "20261231", cfg, at);
    ensure(panel.points.size() == 252);
    auto m = stage(p, cfg, base, book, panel, at, at + 300);
    ensure(m.at("from") == "20270104000000" &&
           m.at("until") == "20270111000000" && m.at("ready") == 11);
    reject([&] { promote(p, cfg, grant, m, at + 299); });
    auto no = grant;
    no["auto_publish"] = false;
    reject([&] { promote(p, cfg, no, m, at + 301); });
    if (day == "20270101") {
      reject([&] { promote(p, cfg, grant, m, at + 301); });
    } else {
      auto proof = promote(p, cfg, grant, m, at + 301);
      ensure(proof.at("approved_ms") == at + 301 &&
             proof.at("model") == m.at("hash"));
    }
    return m;
  };
  train("20270101", 1);
  auto sat = train("20270102", 2), sun = train("20270103", 3);
  ensure(sat.at("hash") != sun.at("hash"));
  reject([&] { promote(p, cfg, grant, sun, start); });
  ensure(effective(p, cfg, grant, "20261228", start - 1).is_null());
  for (auto &s : slots) {
    auto t = untilMs("20270104" + s);
    ensure(command(t, grant, slot) == "decide");
    ensure(effective(p, cfg, grant, "20270104", t).at("hash") ==
           sun.at("hash"));
  }
  revoke(p, label(sun, "hash"), start + 20);
  ensure(effective(p, cfg, grant, "20270104", start + 21).at("hash") ==
         sat.at("hash"));
  revoke(p, label(sat, "hash"), start + 22);
  ensure(effective(p, cfg, grant, "20270104", start + 23).is_null());
  ensure(effective(p, cfg, grant, "20270111", untilMs("20270111103000"))
             .is_null());
  cout << J{{"tests", assertions},
            {"mode", "isolated_paper_only"},
            {"as_of_ms", asOf},
            {"calendars", evidence},
            {"first_lag_endpoint", sessions.front()},
            {"training_start", sessions.at(2)},
            {"last", sessions.back()},
            {"2025", a},
            {"2026", b},
            {"publication_windows", J::array({"20270102", "20270103"})},
            {"decisions_checked", slots},
            {"rollback", true},
            {"tail_missing_blocked", J::array({4, 3})},
            {"interior_missing_permitted", 1},
            {"actual_models", 0}}
              .dump()
       << '\n';
  return 0;
} catch (...) {
  cerr << "isolated clock test failed\n";
  return 1;
}
