#include "lane.hpp"
#ifdef PAPER_CHECK
#include "paper.hpp"
#include "volume.hpp"
#endif
using namespace c5;
int main(int n, char **args) try {
  umask(0077);
  rlimit mem{256 << 20, 256 << 20};
  check(setrlimit(RLIMIT_AS, &mem) == 0);
  check(n >= 2);
  string op = args[1];
  if (op == "calendar") {
    check(n == 5 && digits(args[3], 4));
    cout << verifyYear(args[2], stoi(args[3]), args[4], ms()).dump() << "\n";
    return 0;
  }
  if (op == "test") {
    check(priorDay(Timed(untilMs("20270104150500"))) == "20261231");
    check(!Timed(untilMs("20270101150500")).supported());
    check(!Timed(untilMs("20280104150500")).supported());
    check(ids().size() == 12 && ids().at(8) == "sh000012:lag1");
    cout << "calendar and identifiers OK\n";
    return 0;
  }
#ifdef PAPER_CHECK
  if (op == "volume") {
    check(n == 3);
    return volume(args[2]);
  }
  if (op == "paper") {
    check(n == 3);
    return paper(args[2]);
  }
#endif
  check(n == 3 || n == 4);
  Path p{fs::absolute(args[2]), fs::absolute(args[2]) / "selection"};
  if (SCOPE == "local") {
    check(op == "sync" && n == 4);
    p.state = fs::absolute(args[3]);
  } else
    check(SCOPE == "forward");
  string incoming;
  I got = 0;
  if (op == "quotes") {
    check(n == 3);
    incoming = receiveQuotes();
    got = ms();
  }
  fs::create_directories(p.state);
  int fd = open((p.state / ".writer").c_str(),
                O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
  check(fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0);
  J r;
  try {
    monotonic(p, ms());
    if (SCOPE == "local")
      r = research(p);
    else if (op == "withdraw") {
      check(n == 4);
      revoke(p, args[3], ms());
      r = {{"withdrawn", true}};
    } else {
      check((op == "prepare" ? n == 4 : n == 3));
      auto b = baseOf(p);
      auto cfg = profile(b);
      if (op == "identity")
        r = makeIdentity(p, cfg);
      else if (op == "quotes")
        r = deliverQuotes(p, cfg, load(p.source / "selection-grant.json"),
                          incoming, got);
      else
        r = live(p, cfg, b, load(p.source / "selection-grant.json"), op,
                 n == 4 ? args[3] : "");
    }
  } catch (...) {
    if (op == "decide" || op == "sync" || op == "recover" || op == "run")
      refuse(p);
    mark(p, op, "rejected");
    save(p.state / "last-failure.json",
         {{"at", ms()}, {"scope", SCOPE}, {"status", "rejected"}}, true);
    throw;
  }
  save(p.state / "last-run.json", {{"at", ms()}, {"status", r}}, true);
  mark(p, op, r.value("status", "ok"));
  close(fd);
  cout << r.dump() << "\n";
  return r.value("status", "ok") == "blocked" ? 3 : 0;
} catch (...) {
  cerr << "style-daily: rejected input, policy, clock or handoff\n";
  return 2;
}
