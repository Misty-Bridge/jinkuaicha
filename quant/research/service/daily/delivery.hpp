#pragma once
#include "screen.hpp"
#include <array>
#include <poll.h>
#include <signal.h>
namespace c5 {
// Run only the two pinned, non-network delivery adapters. No shell, user
// interpolation, network credentials, or inherited vendor configuration.
string runTool(const J &grant, const string &name, F args) {
  withinBudget();
  check(SCOPE == "forward" &&
        (name == "index-daily" || name == "fund-receipts"));
  const auto &tool = grant.at("tools").at(name);
  fs::path exe = label(tool, "path");
  check(exe.is_absolute() && exe.filename() == name && !is_symlink(exe) &&
        is_regular_file(exe) &&
        hash256(readFile(exe)) == label(tool, "sha256"));
  args.insert(args.begin(), exe.string());
  vector<char *> av;
  for (auto &a : args)
    av.push_back(a.data());
  av.push_back(nullptr);
  int io[2];
  check(pipe2(io, O_CLOEXEC) == 0);
  auto pid = fork();
  if (pid < 0) {
    close(io[0]);
    close(io[1]);
    check(false);
  }
  if (pid == 0) {
    close(io[0]);
    int dev = open("/dev/null", O_RDWR);
    if (dev < 0 || dup2(dev, STDIN_FILENO) < 0 ||
        dup2(dev, STDERR_FILENO) < 0 || dup2(io[1], STDOUT_FILENO) < 0)
      _exit(125);
    close(io[1]);
    close(dev);
    char tz[] = "TZ=UTC";
    char *env[] = {tz, nullptr};
    execve(av[0], av.data(), env);
    _exit(126);
  }
  close(io[1]);
  string answer;
  bool okay = false;
  int status = 0;
  bool stopped = false;
  auto limit = min(workUntil, steady_clock::now() + 15s);
  array<char, 16384> buf{};
  while (steady_clock::now() < limit && answer.size() <= 8 * 1024 * 1024) {
    pollfd pfd{io[0], POLLIN, 0};
    auto left =
        duration_cast<milliseconds>(limit - steady_clock::now()).count();
    if (left <= 0)
      break;
    int r = poll(&pfd, 1, int(min<I>(100, left)));
    if (r < 0 && errno == EINTR)
      continue;
    if (r < 0)
      break;
    if (!r)
      continue;
    auto n = read(io[0], buf.data(), buf.size());
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0)
      break;
    if (n == 0) {
      okay = true;
      break;
    }
    answer.append(buf.data(), size_t(n));
  }
  close(io[0]);
  while (okay && steady_clock::now() < limit) {
    auto result = waitpid(pid, &status, WNOHANG);
    if (result == pid) {
      stopped = true;
      break;
    }
    if (result < 0 && errno != EINTR)
      break;
    poll(nullptr, 0, 4);
  }
  if (!stopped) {
    kill(pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
  }
  require(okay && stopped && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  return answer;
}
string lastClose(I clock) {
  auto ts = bj(clock);
  auto day = ts.substr(0, 8);
  if (ts.substr(8) < "150000")
    day = plusDay(day, -1);
  for (int i = 0; i < 21; i++) {
    auto session = idx::cn_session(floor<days>(stamp(day, true)));
    check(session.has_value());
    if (*session)
      return day;
    day = plusDay(day, -1);
  }
  throw runtime_error("calendar unavailable");
}
void checkGrant(const J &g, const J &cfg, I at) {
  check(SCOPE != "local" && g.at("scope") == SCOPE && g.at("enabled") == true &&
        g.at("allow_internal") == true &&
        g.at("allow_derived_display") == true);
  check(g.at("schema") == "ml05.c5.grant.v1" &&
        g.at("series") == universe(cfg) && g.at("rule") == RULE &&
        g.at("plan") == PLAN && g.at("roster_hash") == LIST);
  check(integer(g, "minimum_ready") >= 1 &&
        integer(g, "minimum_ready") <= I(cfg.at("roster").size()));
  check(integer(g, "approved_ms") <= at && integer(g, "expires_ms") > at &&
        sha(label(g, "reference")) && g.at("reference") != string(64, '0'));
  check((SCOPE == "paper" || g.at("allow_confirmed_display") == true) &&
        g.at("auto_train").is_boolean() && g.at("auto_publish").is_boolean() &&
        g.at("publish_forecasts").is_boolean());
}
J baseOf(const Path &p) {
  if (SCOPE == "local")
    return bootstrap(p);
  check(SCOPE == "forward");
  auto root = p.source;
  auto roster = load(root / "authorized-roster.json");
  auto cfg = load(root / "selection-grant.json");
  check(cfg.at("roster_sha256") == hash256(roster.dump()));
  auto source = readFile(root / "funds/roster.txt");
  check(hash256(source) == LIST);
  istringstream s(source);
  string c;
  int etf = 0, lof = 0;
  set<string> seen;
  while (getline(s, c)) {
    c = trimlf(c);
    check(digits(c, 6) && seen.insert(c).second && roster.contains(c));
    auto &m = roster.at(c);
    auto k = label(m, "kind");
    check(k == "ETF" || k == "LOF");
    (k == "ETF" ? etf : lof)++;
    check(label(m, "name").size() <= 100 && !label(m, "stratum").empty());
  }
  check(etf == 100 && lof == 100 && roster.size() == 200);
  J base = {{"roster", roster}, {"roster_hash", LIST}, {"scope", SCOPE}};
  base["hash"] = hashOf(base);
  return base;
}
J makeIdentity(const Path &p, const J &cfg) {
  auto doc = c5::identity(p, cfg);
  auto root = p.state / "archive" / label(doc, "series");
  fs::create_directories(root);
  return doc;
}
bool contract(const J &d, const string &schema, const string &series,
              const string &day, I limit) {
  return d.at("scope") == SCOPE && d.at("schema") == schema &&
         d.at("series") == series && d.at("authorized") == true &&
         d.at("allow_derived_display") == true && d.at("day") == day &&
         integer(d, "generated_ms") <= limit &&
         bj(integer(d, "generated_ms")).substr(0, 8) == bj(limit).substr(0, 8);
}
Panel values(const J &d, const string &day, const J &cfg, I at) {
  check(contract(d, "ml10.c5.v1", universe(cfg), day, at) &&
        d.at("status") == "ready" && d.at("ids") == cfg.at("ids"));
  if (SCOPE == "forward")
    check(integer(d, "expires_ms") > at);
  check(d.at("rows").is_array() && d.at("rows").size() >= 126 &&
        d.at("rows").size() <= 252);
  auto version = hash256(d.at("rows").dump());
  check(d.at("version") == version);
  Panel x{"", version, {}, day};
  auto span = calendar(day);
  check(span.size() == 252 && span.back() == day);
  string last;
  for (auto &r : d.at("rows")) {
    string end = label(r, "end"), k = end.substr(0, 8);
    check(end == k + "150000" && k > last &&
          binary_search(span.begin(), span.end(), k));
    last = k;
    auto n = integer(r, "visible_ms");
    auto visible = r.at("visible").is_number_integer()
                       ? to_string(r.at("visible").get<I>())
                       : label(r, "visible");
    check(end <= visible && rounded(n) == visible &&
          n <= integer(d, "generated_ms") && sha(label(r, "version")));
    auto v = r.at("x").get<V>();
    check(v.size() == d.at("ids").size());
    for (double z : v)
      check(isfinite(z) && abs(z) < .5);
    x.points[k] = {move(v), n};
  }
  x.high = last;
  // An ML10 history response covers one 252-session window. Each day
  // must be accounted for exactly once as either complete or omitted.
  if (SCOPE == "forward" || d.contains("valid_rows") || d.contains("omitted")) {
    auto &miss = d.at("omitted");
    check(integer(d, "valid_rows") == I(x.points.size()) && miss.is_array() &&
          miss.size() + x.points.size() == span.size());
    size_t index = 0;
    for (const auto &date : span) {
      if (x.points.contains(date))
        continue;
      const auto &entry = miss.at(index++);
      auto reason = label(entry, "reason");
      check(entry.at("day") == date &&
            (reason == "missing_level" || reason == "expired" ||
             reason == "withdrawn" || reason == "base_conflict"));
    }
  }
  return x;
}
void first(Archive &db, const J &batch, const J &cfg, I at) {
  integrity(batch);
  check(batch.at("series") == db.series && batch.at("authorized") == true);
  for (auto &[c, row] : batch.at("funds").items()) {
    check(cfg.at("roster").contains(c) && sha(label(row, "source_version")) &&
          row.at("first_verified") == true);
  }
  db.observe(batch, at);
}
void ingest(Archive &db, const Path &p, const J &cfg, const J &g,
            const Book &book, const J &funds, I at) {
  auto day = bj(at).substr(0, 8);
  check(contract(funds, "ml07.c5.v1", db.series, day, at) &&
        funds.at("roster_hash") == LIST);
  integrity(funds);
  check(funds.at("first").is_array() && funds.at("first").size() <= 14);
  set<string> received;
  for (auto &batch : funds.at("first")) {
    if (marketDay(label(batch, "day")) != true) {
      integrity(batch);
      continue;
    }
    first(db, batch, cfg, at);
    received.insert(label(batch, "day"));
  }
  // A late *first* record can fall outside the adapter's 14-day export.
  // Compare by code, not by day count, and only invoke the wider read if
  // needed.
  if (SCOPE == "forward")
    for (auto &[d, latest] : book.firstDays) {
      if (received.contains(d))
        continue;
      auto marker = db.dir / "first-checked" / (d + ".json");
      if (exists(marker) && db.read(marker).at("event") == latest)
        continue;
      auto batch = J::parse(runTool(
          g, "fund-receipts", {"first", (p.source / "funds").string(), d}));
      check(batch.at("day") == d);
      auto seen = ms();
      first(db, batch, cfg, seen);
      auto next = db.body();
      next["event"] = latest;
      db.save(marker, next, true);
    }
}
J fresh07(const Path &p, const J &g, I at) {
  return J::parse(
      runTool(g, "fund-receipts",
              {"export", (p.source / "funds").string(), bj(at).substr(0, 8)}));
}
J fresh10(const Path &p, const J &g, const string &mode, const string &param) {
  auto d =
      J::parse(runTool(g, "index-daily", {mode, p.source.string(), param}));
  check(load(p.source / "indices/out" /
             ((mode == "history" ? "history" : param) + ".json")) == d);
  return d;
}
bool sync07(const Path &p, const J &g) {
  auto db = p.source / "funds", inbox = db / "inbox";
  if (exists(inbox) && !fs::is_empty(inbox)) {
    auto stats =
        runTool(g, "fund-receipts", {"sync", db.string(), inbox.string()});
    istringstream s(stats);
    I n = 0, delta = 0;
    check(bool(s >> n >> delta) && n >= delta && delta >= 0 && delta <= 32);
    if (delta >= 32)
      return false;
  }
  return true;
}
bool sync10(const Path &p, const J &g) {
  auto r = J::parse(runTool(g, "index-daily", {"sync", p.source.string()}));
  return r.at("status") == "ready" && r.at("authorized") == true &&
         r.at("series") == g.at("series");
}
} // namespace c5
