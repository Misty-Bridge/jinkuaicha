#include "../../indices/cn_calendar.hpp"
#include "receipts.hpp"
#include "snapshot.hpp"
#include <sys/stat.h>
using namespace std;
using namespace std::chrono;
using ClockFn = I (*)();
sys_days monday(I t) {
  auto d = floor<days>(sys_time<milliseconds>(milliseconds(t)) + 8h);
  return d - days(weekday(d).iso_encoding() - 1);
}
string key(sys_days d) {
  return bj(duration_cast<milliseconds>(d.time_since_epoch()).count() -
            28800000);
}
string digest(J v) {
  v.erase("hash");
  return hash256(v.dump());
}
bool validId(string s) {
  return s.size() == 64 &&
         s.find_first_not_of("0123456789abcdef") == string::npos;
}
struct Worker {
  fs::path dir;
  ClockFn clock;
  J input(string name, I t) {
    auto d = load(dir / name);
    require(d.at("authorized") == true &&
            d.at("sequence").is_number_unsigned() && d.at("sequence") > 0);
    I got = d.at("received_ms").get<I>();
    require(got > 0 && got <= t &&
            stamp(label(d, "source_time")) <= stamp(bj(got)));
    label(d, "source");
    label(d, "version");
    auto &fs = d.at("funds");
    require(fs.is_object() && !fs.empty() && fs.size() <= 250);
    for (auto &[c, f] : fs.items())
      require(digits(c, 6));
    return d;
  }
  fs::path folder(sys_days start) { return dir / "releases" / key(start); }
  J selectModel(I t) {
    auto start = monday(t);
    auto path = folder(start);
    if (!fs::is_directory(path))
      return nullptr;
    vector<fs::path> records;
    for (auto &e : fs::directory_iterator(path))
      if (e.path().extension() == ".json")
        records.push_back(e.path());
    require(records.size() <= 32);
    sort(records.rbegin(), records.rend());
    for (auto &p : records) {
      J d = load(p);
      string hash = label(d, "hash");
      require(validId(hash) && digest(d) == hash &&
              d.at("from") == key(start) &&
              d.at("until") == key(start + days(7)));
      I sealed = d.at("sealed_ms");
      require(monday(sealed) == start - days(7) && sealed < t &&
              d.at("release") == bj(sealed));
      if (!fs::exists(dir / "revoked" / hash))
        return d;
    }
    return nullptr;
  }
  void train() {
    auto t = clock();
    auto start = monday(t) + days(7);
    J in = input("training.json", t);
    auto labels = in.at("ids").get<F>();
    require(!labels.empty() && labels.size() <= 32 &&
            set<string>(labels.begin(), labels.end()).size() == labels.size());
    auto old = selectModel(t);
    auto path = folder(start);
    auto serial = seq(path);
    int count = 0;
    for (auto &e : fs::directory_iterator(path))
      if (e.path().extension() == ".json") {
        auto prev = load(e.path());
        require(prev.at("hash") == digest(prev));
        if (prev.at("input") == hash256(in.dump()))
          return;
        require(prev.at("sequence") < in.at("sequence") &&
                prev.at("received_ms") <= in.at("received_ms"));
        ++count;
      }
    require(count < 32);
    J record = {{"input", hash256(in.dump())},
                {"ids", labels},
                {"sequence", in.at("sequence")},
                {"version", in.at("version")},
                {"received_ms", in.at("received_ms")},
                {"source_time", in.at("source_time")},
                {"from", key(start)},
                {"until", key(start + days(7))}};
    for (auto &[code, f] : in.at("funds").items()) {
      auto &rows = f.at("rows");
      require(rows.is_array() && rows.size() <= 504);
      vector<ml08::Row> h;
      for (auto &r : rows) {
        auto end = label(r, "end"), visible = label(r, "visible");
        require(stamp(end) <= stamp(visible) &&
                visible <= bj(in.at("received_ms")));
        auto x = r.at("x").get<V>();
        require(x.size() == labels.size());
        h.push_back({stoll(end), stoll(visible), val(r, "y", -1, 5), x});
      }
      auto series = code + hash256(in.at("ids").dump());
      ml08::Week prior;
      if (!old.is_null() && old.at("ids") == labels &&
          old.at("fits").contains(code)) {
        auto &a = old.at("fits").at(code);
        prior.series = series;
        prior.release = stoll(old.at("from").get<string>());
        prior.until = stoll(key(start));
        prior.stable.status = a.at("status");
        prior.stable.w = a.at("stable").get<V>();
        record["prior"] = old.at("hash");
      }
      auto fit = ml08::train(series, h, stoll(key(start)),
                             stoll(key(start + days(7))), &prior);
      if (fit.cls.status != "ok")
        continue;
      require(!h.empty() &&
              stamp(bj(t)) - stamp(to_string(h.back().end)) <= days(10));
      auto &a = record["fits"][code];
      a = {{"version", fit.version}, {"cls", fit.cls.w},
           {"stable", fit.stable.w}, {"status", fit.stable.status},
           {"groups", fit.groups},   {"inner", fit.inner},
           {"outer", fit.outer}};
      if (!prior.stable.w.empty())
        a["previous"] = prior.stable.w;
    }
    require(record.contains("fits"));
    auto sealed = clock();
    require(sealed >= t && monday(sealed) == start - days(7));
    record["release"] = bj(sealed);
    record["sealed_ms"] = sealed;
    record["hash"] = digest(record);
    require(record.dump().size() < 8 * 1024 * 1024);
    put(path / (to_string(serial) + ".json"), record);
    cout << "sealed " << record.at("hash") << " effective " << key(start)
         << "\n";
  }
  void apply(J &r, const J &d, const J &f, const J &w, I t) {
    const auto &code = r.at("code").get<string>();
    if (w.is_null() || !w.at("fits").contains(code) || !r.contains("anchor"))
      return;
    auto &a = w.at("fits").at(code);
    auto labels = w.at("ids").get<F>();
    r["model"] = w.at("hash");
    r["release"] = w.at("release");
    r["verified_release"] = true;
    ml08::Week fit;
    fit.release = stoll(w.at("from").get<string>());
    fit.until = stoll(w.at("until").get<string>());
    fit.cls.w = a.at("cls").get<V>();
    fit.version = a.at("version");
    fit.inner = a.at("inner").get<vector<V>>();
    fit.outer = a.at("outer").get<vector<V>>();
    if (a.at("status") == "ok")
      fit.stable.w = a.at("stable").get<V>();
    for (size_t i = 0; i < fit.stable.w.size(); ++i) {
      J entry = {{"label", labels.at(i)},
                 {"weight", fit.stable.w[i]},
                 {"group", a.at("groups").at(i)}};
      if (a.contains("previous"))
        entry["previous"] = a.at("previous").at(i);
      r["weights"].push_back(entry);
    }
    if (!d.contains("returns") || d.at("ids") != labels ||
        !f.value("actions_verified", false))
      return;
    auto at = stamp(bj(t)), src = stamp(label(d, "source_time"));
    auto day = floor<days>(at);
    auto prior = day - days(1);
    for (int i = 0; i < 20 && idx::cn_session(prior) == false; ++i)
      prior -= days(1);
    if (idx::cn_session(day) != true || idx::cn_session(prior) != true ||
        key(prior).substr(0, 8) != r.at("anchor_date").get<string>() ||
        r.at("anchor_date") != d.at("previous_session") ||
        floor<days>(src) != day || at - src > 120s)
      return;
    auto tm = src - day;
    if (!((tm >= 9h + 30min && tm <= 11h + 30min) || (tm >= 13h && tm <= 15h)))
      return;
    auto x = d.at("returns").get<V>();
    require(x.size() == labels.size());
    for (double v : x)
      require(isfinite(v) && abs(v) < .5);
    auto z = ml08::predict(fit, stoll(bj(t)), x, r.at("anchor"),
                           val(f, "dividend", 0), val(f, "split"));
    if (z.status != "point" && z.status != "approx")
      return;
    r["cls"] = z.cls;
    if (isfinite(z.stable)) {
      r["estimate"] = z.stable;
      if (z.lo > 0 && z.lo <= z.cls && z.hi >= z.cls && isfinite(z.hi)) {
        r["lower"] = z.lo;
        r["upper"] = z.hi;
        r["eligible"] = true;
      }
    }
  }
  void refresh() {
    auto t = clock();
    auto d = input("feed.json", t);
    auto at = stamp(bj(t));
    J model;
    bool broken = false;
    try {
      model = selectModel(t);
    } catch (...) {
      broken = true;
    }
    J doc = {{"version", d.at("version")},
             {"asof", bj(t)},
             {"evidence", "forward"},
             {"input", hash256(d.dump())},
             {"sequence", d.at("sequence")},
             {"received_ms", d.at("received_ms")},
             {"source_time", d.at("source_time")}};
    auto dirOut = dir / "public";
    fs::create_directories(dirOut);
    fs::permissions(dirOut, fs::perms::owner_all | fs::perms::group_read |
                                fs::perms::group_exec);
    if (fs::exists(dirOut / "current.json")) {
      auto old = load(dirOut / "current.json");
      require(old.at("sequence") < d.at("sequence") ||
              (old.at("sequence") == d.at("sequence") &&
               old.at("input") == doc.at("input")));
      require(old.at("received_ms") <= d.at("received_ms"));
    }
    for (auto &[code, f] : d.at("funds").items()) {
      J r = {{"code", code},
             {"kind", f.at("kind")},
             {"name", f.at("name")},
             {"source", label(d, "source") + " · " + label(d, "source_time")}};
      if (f.contains("anchor") && !f.at("anchor").is_null()) {
        r["anchor"] = val(f, "anchor");
        r["anchor_date"] = label(f, "anchor_date");
        require(stamp(label(r, "anchor_date"), true) <=
                stamp(bj(d.at("received_ms"))));
      }
      if (f.contains("price") && !f.at("price").is_null() &&
          stamp(label(f, "clock")) <= stamp(bj(d.at("received_ms")))) {
        r["clock"] = f.at("clock");
        r["price"] = val(f, "price");
      }
      auto base = r;
      try {
        apply(r, d, f, model, t);
      } catch (...) {
        broken = true;
        r = base;
      }
      doc["funds"].push_back(r);
    }
    require(monday(clock()) == monday(t) && clock() - t <= 5000);
    auto inputPath = dir / "pending.json";
    fs::remove(inputPath);
    put(inputPath, doc);
    publish(inputPath, dirOut, at);
    fs::remove(inputPath);
    cout << "feed " << d.at("sequence") << " model "
         << (model.is_null() ? "missing" : "selected") << "\n";
    if (broken)
      throw runtime_error("partial");
  }
  void revoke(string hash) {
    require(validId(hash));
    fs::create_directories(dir / "revoked");
    if (!fs::exists(dir / "revoked" / hash))
      put(dir / "revoked" / hash, {{"ms", clock()}});
    refresh();
  }
};

#ifdef STYLE_TEST_ONLY
I fake;
I simulated() { return fake; }
int main() {
  auto tmp = (fs::temp_directory_path() / "style-sim-XXXXXX").string();
  require(mkdtemp(tmp.data()) != nullptr);
  Worker w{tmp, simulated};
  auto day = sys_days{2026y / November / 2};
  auto set = [&](int n) {
    fake = duration_cast<milliseconds>((day + days(n) + 2h).time_since_epoch())
               .count();
  };
  auto feed = [&](int n) {
    set(n);
    J root = {{"authorized", true},
              {"source", "test"},
              {"sequence", n + 1},
              {"version", "fixture"},
              {"received_ms", fake},
              {"source_time", bj(fake)},
              {"ids", F{"A", "B", "C", "D"}},
              {"returns", V{.01, .02, .03, .04}},
              {"previous_session", key(day + days(n - 3)).substr(0, 8)}};
    root["funds"]["000001"] = {{"name", "fixture"},
                               {"kind", "ETF"},
                               {"price", 1.15},
                               {"clock", bj(fake)},
                               {"anchor", 1.0},
                               {"anchor_date", root.at("previous_session")},
                               {"actions_verified", true},
                               {"split", 1.0},
                               {"dividend", 0.0}};
    fs::remove(w.dir / "feed.json");
    put(w.dir / "feed.json", root);
    return root;
  };
  auto get = [&]() {
    w.refresh();
    return project(load(w.dir / "public/current.json"), stamp(bj(fake)))
        .at("funds")
        .at(0)
        .get<J>();
  };
  auto rejected = [](auto fn) {
    try {
      fn();
    } catch (...) {
      return;
    }
    throw runtime_error("expected rejection");
  };
  auto train = [&](int n) {
    J root = feed(n);
    for (int i = 0; i < 252; i++) {
      auto d = key(day + days(n - 252 + i));
      V x{sin(i * .3) * .01, cos(i * .23) * .01, sin(i * 1.7) * .01,
          cos(i * 2.4) * .01};
      root["funds"]["000001"]["rows"].push_back(
          {{"end", d},
           {"visible", d},
           {"x", x},
           {"y", .2 * x[0] + .3 * x[1] + .5 * x[2]}});
    }
    fs::remove(w.dir / "training.json");
    put(w.dir / "training.json", root);
    w.train();
  };
  feed(0);
  auto a = get();
  check(a.contains("nominal_bp") && !a.contains("estimate") &&
        a.contains("anchor"));
  train(4);
  train(5);
  check(w.selectModel(fake).is_null());
  feed(7);
  auto b = get();
  check(b.contains("estimate") && b.contains("cls") && b.contains("lower"));
  auto h = b.at("model").get<string>();
  train(9);
  check(w.selectModel(fake).at("hash") == h);
  feed(14);
  auto c = get();
  check(c.at("model") != h && c.contains("estimate"));
  feed(21);
  check(!get().contains("estimate"));
  train(25);
  train(26);
  feed(28);
  auto e = get();
  auto latest = e.at("model").get<string>();
  fake += 2000;
  w.revoke(latest);
  auto prior = w.selectModel(fake).at("hash").get<string>();
  check(prior != latest);
  fake += 2000;
  w.revoke(prior);
  check(w.selectModel(fake).is_null());
  fake += 2000;
  check(!get().contains("estimate"));
  auto root = load(w.dir / "training.json");
  root["received_ms"] = fake + 1;
  fs::remove(w.dir / "training.json");
  put(w.dir / "training.json", root);
  rejected([&] { w.train(); });
  fs::remove_all(w.dir);
  cout << "5 simulated weeks passed\n";
}
#else
int main(int n, char **argv) {
  if (n < 2 || n > 3)
    return 2;
  bool locked = false;
  string cmd = argv[1];
  Worker w{"formal", ms};
  umask(0077);
  try {
    rlimit cap{384 << 20, 384 << 20};
    require(setrlimit(RLIMIT_AS, &cap) == 0);
    alarm(180);
    require(setpriority(PRIO_PROCESS, 0, 10) == 0);
    fs::create_directories(w.dir);
    int fd = open((w.dir / "lock").c_str(), O_CREAT | O_RDWR, 0600);
    require(fd >= 0 && flock(fd, LOCK_EX) == 0);
    locked = true;
    if (cmd == "train" && n == 2)
      w.train();
    else if (cmd == "refresh" && n == 2)
      w.refresh();
    else if (cmd == "revoke" && n == 3)
      w.revoke(argv[2]);
    else
      return 2;
    return 0;
  } catch (const exception &e) {
    if (locked && (cmd == "refresh" || cmd == "revoke") &&
        string(e.what()) != "partial" && fs::exists(w.dir / "public"))
      ofstream(w.dir / "public/failed") << "refresh_failed";
    cerr << ms() << " formal worker failed\n";
    return 1;
  }
}
#endif
