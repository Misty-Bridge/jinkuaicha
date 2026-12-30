// Local research only. C++20 one-shot worker; no network clients or clocks
// supplied by callers.
#include "../../indices/cn_calendar.hpp"
#include "model.hpp"
#include "receipts.hpp"
#include <chrono>
#include <cmath>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <openssl/sha.h>
#include <set>
#include <source_location>
#include <sstream>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
const F ids = {"sh000300", "sh000016", "sh000905", "sh000852",
               "sz399006", "sh000928", "sh000932", "sh000933"};
const F pool = {"159915", "161005", "161725", "163406", "510050", "510300"};
string compact(string s) {
  erase(s, '-');
  return s;
}
F split(string row) {
  if (row.ends_with('\r'))
    row.pop_back();
  istringstream f(row + ",!");
  F a;
  for (string x; getline(f, x, ',');)
    a.push_back(x);
  a.pop_back();
  return a;
}
map<string, V> matrix(const string &data) {
  istringstream in(data);
  string s;
  getline(in, s);
  auto keys = split(s);
  vector<int> indices;
  for (auto &id : ids) {
    auto i = find(keys.begin(), keys.end(), id);
    check(i != keys.end());
    indices.push_back(i - keys.begin());
  }
  map<string, V> m;
  while (getline(in, s)) {
    auto r = split(s);
    V x;
    for (auto i : indices)
      x.push_back(r.at(i).empty() ? ml08::NA : stod(r[i]));
    check(m.emplace(compact(r.at(0)), x).second);
  }
  return m;
}
void freeze() {
  auto nav = readFile("funds/train/nav.csv"),
       returns = readFile("indices/returns.csv");
  auto m = matrix(returns);
  auto received = ms();
  auto today = floor<days>(sys_time<milliseconds>(milliseconds(received)) + 8h);
  auto monday = today - days(weekday(today).iso_encoding() - 1);
  auto cutoff =
      bj(duration_cast<milliseconds>(monday.time_since_epoch()).count() -
         28800001)
          .substr(0, 8);
  auto until = stoll(
      bj(duration_cast<milliseconds>((monday + days(7)).time_since_epoch())
             .count() -
         28800000));
  auto start = stoll(bj(received));
  map<string, map<string, double>> ys;
  istringstream input(nav);
  string line;
  getline(input, line);
  while (getline(input, line)) {
    auto a = split(line);
    check(a.size() == 10);
    auto d = compact(a[1]);
    if (d <= cutoff && !a[3].empty() && utc(a[7]) <= received)
      check(ys[a[0]].emplace(d, stod(a[3]) / 100).second);
  }
  J doc = {{"evidence", "shadow"},
           {"formal_eligible", false},
           {"train_cutoff", cutoff},
           {"received_ms", received},
           {"ids", ids},
           {"start", start},
           {"until", until},
           {"nav_sha256", hash256(nav)},
           {"returns_sha256", hash256(returns)}};
  for (auto &c : pool) {
    vector<ml08::Row> hist;
    for (auto &[d, x] : m)
      if (d <= cutoff) {
        hist.push_back({stoll(d + "150000"), start,
                        ys[c].contains(d) ? ys[c].at(d) : ml08::NA, x});
      }
    ml08::Controls ctrl;
    auto w =
        ml08::train_controls(ctrl, "shadow8-" + c, hist, start, until, nullptr);
    cerr << c << " n=" << w.n << " " << w.cls.status << " " << w.stable.status
         << "\n";
    check(w.ridge.status == "ok" && w.cls.status == "ok" &&
          (w.stable.status == "ok" || w.stable.status == "short_cv") &&
          w.version.size() == 64);
    doc["fits"][c] = {{"shadow_baseline", w.ridge.w},
                      {"stable_status", w.stable.status},
                      {"stable", w.stable.w},
                      {"cls", w.cls.w},
                      {"version", w.version},
                      {"groups", w.groups},
                      {"n", w.n}};
  }
  auto serial = seq("service/shadow/models");
  doc["sequence"] = serial;
  doc["sealed_ms"] = ms();
  doc["released_at"] = bj(doc["sealed_ms"].get<I>());
  check(stoll(doc["released_at"].get<string>()) < until);
  auto ver = hash256(doc.dump());
  doc["version"] = ver;
  put("service/shadow/models/" + to_string(serial) + ".json", doc);
  cout << "shadow only: " << serial << " " << ver << '\n';
}
bool window(I received, I sealed, I decision) {
  return received > 0 && received <= sealed && sealed <= decision;
}
J anchors(string date, I decision) {
  J out = J::object();
  auto roster = hash256(readFile("funds/pilot.txt"));
  vector<fs::path> files;
  for (auto &e : fs::directory_iterator("service/shadow/nav/events")) {
    if (e.path().extension() == ".json")
      files.push_back(e.path());
    check(files.size() <= 4096);
  }
  sort(files.begin(), files.end());
  map<string, string> history;
  for (auto &path : files) {
    auto e = J::parse(readFile(path));
    string c = e.at("code");
    check(find(pool.begin(), pool.end(), c) != pool.end() &&
          e.at("input_hash") == roster);
    auto &prev = history[c];
    I at = utc(e.at("received_at")), verified = utc(e.at("validated_at"));
    if (verified + 999 > decision)
      continue;
    check(window(at, verified, decision) && e.at("previous_version") == prev &&
          e.at("seq") == stoll(path.stem().string()));
    prev = e.at("version");
    check(prev.size() == 64 &&
          prev.find_first_not_of("0123456789abcdef") == prev.npos);
    for (auto &r : e.at("changes"))
      if (compact(r.at("date")) == date) {
        double nav = r.at("nav");
        check(isfinite(nav) && nav > 0);
        check(hash256(readFile("service/shadow/nav/raw/" + prev + ".js")) ==
              prev);
        out[c] = {{"date", date},
                  {"nav", nav},
                  {"kind", r.at("kind")},
                  {"version", prev},
                  {"seq", e.at("seq")},
                  {"source_time", e.at("source_time")},
                  {"received_at", e.at("received_at")},
                  {"validated_at", e.at("validated_at")},
                  {"input_hash", e.at("input_hash")}};
      }
  }
  return out;
}
// Run the installed ML10 CLI without a shell or any retry.
J index_task(F args) {
  const char *tool = std::getenv("JKC_INDEX_TICK");
  check(tool && fs::path(tool).is_absolute());
  vector<char *> argv{const_cast<char *>(tool)};
  for (auto &s : args)
    argv.push_back(s.data());
  argv.push_back(nullptr);
  int fd[2];
  check(pipe(fd) == 0);
  auto pid = fork();
  check(pid >= 0);
  if (!pid) {
    close(fd[0]);
    if (dup2(fd[1], STDOUT_FILENO) < 0)
      _exit(126);
    close(fd[1]);
    alarm(15);
    execv(tool, argv.data());
    _exit(127);
  }
  close(fd[1]);
  string data;
  char buf[4096];
  ssize_t n;
  while ((n = read(fd[0], buf, sizeof(buf))) > 0 && data.size() < 262144)
    data.append(buf, n);
  close(fd[0]);
  int state = 0;
  check(waitpid(pid, &state, 0) == pid && n == 0 && WIFEXITED(state));
  check(WEXITSTATUS(state) == 0 || WEXITSTATUS(state) == 3);
  return J::parse(data);
}
bool inSession(string now, string source, bool close) {
  if (close)
    return now >= "150000" && now < "150200" && source >= "150000" &&
           source <= now;
  return now < "150000" && ((source >= "093000" && source <= "113000") ||
                            (source >= "130000" && source < "150000"));
}
void infer(fs::path tick) {
  auto decision = ms();
  auto dt = bj(decision);
  auto day = dt.substr(0, 8);
  auto id = seq("service/shadow/runs");
  J r = {{"sequence", id},           {"decision_ms", decision},
         {"decision", dt},           {"evidence", "shadow"},
         {"formal_eligible", false}, {"status", "unverified"}};
  try {
    check(tick.filename() == "receipt.json");
    auto raw = readFile(tick);
    auto q = index_task({"read", tick.parent_path().parent_path().string(),
                         tick.parent_path().filename().string(),
                         to_string(decision)});
    check(q.at("receipt_sha256") == hash256(raw));
    r["receipt_hash"] = hash256(raw);
    for (auto k : {"version", "sequence", "received_at", "received_ms",
                   "sealed_ms", "input_sha256", "request_sha256"})
      r["tick"][k] = q.at(k);
    for (auto &row : q.at("rows"))
      r["tick"]["times"][row.at("id").get<string>()] = row.at("source_time");
    r["tick"]["status"] = q.at("status");
    auto mode = q.value("mode", string("intraday"));
    r["tick"]["mode"] = mode;
    check(mode == "intraday" || mode == "close");
    if (q.contains("build_sha256"))
      r["tick"]["build_sha256"] = q.at("build_sha256");
    check(q.at("version") == "ml10.tick.v1" && q.at("status") == "ok" &&
          q.at("accepted") == ids.size());
    check(window(q.at("received_ms"), q.at("sealed_ms"), decision));
    check(q.at("input_sha256") ==
          hash256(readFile(tick.parent_path() / "raw.bin")));
    map<string, double> prices, previous;
    I oldest = decision, latest = 0;
    for (auto &a : q.at("rows")) {
      I ts = a.at("source_ms");
      string code = a.at("id");
      check(a.at("status") == "ok" &&
            bj(ts) == a.at("source_time").get<string>() &&
            bj(ts).substr(0, 8) == day && ts <= q.at("received_ms").get<I>() &&
            decision - ts <= 120000);
      auto tod = bj(ts).substr(8);
      check(inSession(dt.substr(8), tod, mode == "close"));
      previous[code] = a.at("previous_close").get<double>();
      oldest = min(oldest, ts);
      latest = max(latest, ts);
      check(prices.emplace(code, a.at("level").get<double>()).second &&
            prices.at(code) > 0);
      r["tick"]["times"][code] = a.at("source_time");
    }
    check(latest - oldest <= 60000 && prices.size() == ids.size());
    auto levels = readFile("indices/levels.csv");
    auto m = matrix(levels);
    r["levels_hash"] = hash256(levels);
    auto it = m.lower_bound(day);
    check(it != m.begin());
    --it;
    const auto anchor_day = it->first;
    auto prior =
        floor<days>(sys_time<milliseconds>(milliseconds(decision)) + 8h) -
        days(1);
    for (int i = 0; i < 20 && idx::cn_session(prior) == false; ++i)
      prior -= days(1);
    check(idx::cn_session(floor<days>(
              sys_time<milliseconds>(milliseconds(decision)) + 8h)) == true &&
          idx::cn_session(prior) == true &&
          anchor_day ==
              bj(duration_cast<milliseconds>(prior.time_since_epoch()).count())
                  .substr(0, 8));
    V x;
    for (size_t i = 0; i < ids.size(); ++i) {
      check(abs(previous.at(ids[i]) - it->second.at(i)) <= 0.011);
      double ratio = prices.at(ids[i]) / it->second.at(i);
      check(isfinite(ratio) && ratio > .5 && ratio < 1.5);
      x.push_back(ratio - 1);
    }
    fs::path chosen;
    for (auto &e : fs::directory_iterator("service/shadow/models"))
      if (e.path().extension() == ".json" && e.path() > chosen)
        chosen = e.path();
    auto w = J::parse(readFile(chosen));
    auto ver = w.at("version").get<string>();
    w.erase("version");
    check(hash256(w.dump()) == ver && w.at("ids").get<F>() == ids &&
          w.at("evidence") == "shadow" &&
          window(w.at("received_ms"), w.at("sealed_ms"), decision) &&
          stoll(dt) < w.at("until").get<I>());
    r["model"] = ver;
    fs::path seal;
    for (auto &e : fs::directory_iterator("service/shadow/anchors"))
      if (e.path().extension() == ".json" && e.path() > seal)
        seal = e.path();
    J ticket = J::parse(readFile(seal));
    auto digest = ticket.at("hash").get<string>();
    ticket.erase("hash");
    check(hash256(ticket.dump()) == digest &&
          ticket.at("date").get<string>() == anchor_day &&
          ticket.at("sealed_ms").get<I>() <= decision &&
          ticket.at("levels").get<V>() == it->second);
    r["anchor_hash"] = digest;
    auto batch = anchors(anchor_day, decision);
    check(batch == ticket.at("nav"));
    int accepted = 0;
    for (auto &c : pool) {
      auto a = batch[c];
      if (a.is_null()) {
        r["funds"][c] = {{"status", "anchor_missing"}};
        continue;
      }
      auto &f = w.at("fits").at(c);
      ml08::Week week;
      week.release = stoll(w.at("released_at").get<string>());
      week.until = w.at("until");
      week.version = f.at("version");
      week.stable.w = f.at("stable").get<V>();
      week.cls.w = f.at("cls").get<V>();
      auto z = ml08::predict(week, stoll(dt), x, a.at("nav"));
      check(z.status == "point" && isfinite(z.cls));
      ml08::Fit ridge;
      ridge.w = f.at("shadow_baseline").get<V>();
      ridge.status = "ok";
      double ridge_nav = a.at("nav").get<double>() *
                         (1 + ml08::batch_returns({ridge}, x).at(0));
      check(isfinite(ridge_nav) && ridge_nav > 0);
      r["funds"][c] = {
          {"shadow_baseline", ridge_nav},
          {"anchor", a},
          {"cls", z.cls},
          {"stable_status", f.at("stable_status")},
          {"stable", isfinite(z.stable) ? J(z.stable) : J(nullptr)},
          {"status", "shadow_unadjusted"}};
      ++accepted;
    }
    r["status"] = accepted == 6 ? "shadow" : accepted ? "partial" : "missing";
  } catch (...) {
    r.erase("funds");
  }
  r["finished_ms"] = ms();
  put("service/shadow/runs/" + to_string(id) + ".json", r);
  cout << id << " " << r["status"] << '\n';
  check(r["status"] == "shadow" || r["status"] == "partial");
}
int main(int n, char **v) try {
  rlimit cap{384 << 20, 384 << 20};
  check(setrlimit(RLIMIT_AS, &cap) == 0);
  alarm(90);
  check(setpriority(PRIO_PROCESS, 0, 10) == 0);
  check(n >= 2);
  string cmd = v[1];
  if (cmd == "test") {
    check(inSession("150020", "150000", true) &&
          !inSession("150020", "145959", true) &&
          !inSession("150200", "150000", true) &&
          !inSession("150020", "145959", false));
    check(!window(1, 4, 3) && window(1, 4, 4) && !window(4, 2, 4) &&
          utc("2026-12-29T17:24:45Z") > 0);
    return 0;
  }
  check(fs::is_directory("service"));
  int fd = open("service/job.lock", O_CREAT | O_RDWR, 0600);
  check(fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0);
  if (cmd == "anchors" && n == 2) {
    auto decision = ms();
    auto prior =
        floor<days>(sys_time<milliseconds>(milliseconds(decision)) + 8h) -
        days(1);
    for (int i = 0; i < 20 && idx::cn_session(prior) == false; ++i)
      prior -= days(1);
    check(idx::cn_session(prior) == true);
    auto date =
        bj(duration_cast<milliseconds>(prior.time_since_epoch()).count())
            .substr(0, 8);
    auto v = anchors(date, decision);
    auto levels = readFile("indices/levels.csv");
    auto z = matrix(levels).at(date);
    for (auto x : z)
      check(isfinite(x) && x > 0);
    auto k = seq("service/shadow/anchors");
    J receipt = {{"date", date},
                 {"sequence", k},
                 {"nav", v},
                 {"levels", z},
                 {"levels_hash", hash256(levels)},
                 {"sealed_ms", ms()}};
    receipt["hash"] = hash256(receipt.dump());
    put("service/shadow/anchors/" + to_string(k) + ".json", receipt);
    cout << date << " usable=" << v.size() << "/" << pool.size()
         << " decision_ms=" << decision << '\n';
    check(v.size() == pool.size());
  } else if (cmd == "tick" && n == 2) {
    auto instant = ms();
    auto local_day =
        floor<days>(sys_time<milliseconds>(milliseconds(instant)) + 8h);
    auto tod = bj(instant).substr(8);
    check(idx::cn_session(local_day) == true &&
          ((tod >= "093000" && tod <= "113000") ||
           (tod >= "130000" && tod < "150200")));
    string selection;
    for (auto &key : ids) {
      if (!selection.empty())
        selection += ",";
      selection += key;
    }
    fs::create_directories("service/shadow");
    fs::path root = "service/shadow/ticks";
    auto record = index_task({tod >= "150000" ? "capture-close" : "capture",
                              root.string(), selection});
    infer(root / to_string(record.at("sequence").get<I>()) / "receipt.json");
  } else if (cmd == "freeze" && n == 2)
    freeze();
  else if (cmd == "infer" && n == 3)
    infer(v[2]);
  else
    return 2;
} catch (const exception &e) {
  cerr << typeid(e).name() << " shadow unavailable\n";
  return 1;
}
