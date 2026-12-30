// Reads the frozen ML09 expanded-hex scenario only. Never produces forward
// data.
#include "model.hpp"
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <numeric>
#include <sstream>
#include <sys/resource.h>
using namespace std;
using J = nlohmann::json;
using F = vector<string>;
void check(bool ok) {
  if (!ok)
    throw runtime_error("incompatible scenario");
}
void scan(filesystem::path path, bool csv, auto fn) {
  check(filesystem::file_size(path) < 64000000);
  ifstream in(path);
  string s;
  size_t count = 0;
  while (getline(in, s)) {
    if (s.ends_with('\r'))
      s.pop_back();
    istringstream stream(s);
    F f;
    string v;
    if (csv) {
      while (getline(stream, v, ','))
        f.push_back(v);
    } else
      while (stream >> v)
        f.push_back(v);
    check(!f.empty() && ++count <= 200000);
    fn(f);
  }
  check(count > 0 && !in.bad());
}
struct Obs {
  string day, ver, rel;
  double nav, base, cls, stable;
};
struct Model {
  string ver;
  ml08::Week w;
  ml08::V prev, off, unit;
};
int main(int argc, char **argv) try {
  rlimit limit{384 << 20, 384 << 20};
  check(setrlimit(RLIMIT_AS, &limit) == 0);
  check(argc == 2 || argc == 3);
  filesystem::path root = argv[1];
  const F ids = {"sh000300", "sh000016", "sh000905", "sh000852",
                 "sz399006", "sh000928", "sh000932", "sh000933"};
  const F names = {"沪深300",  "上证50",   "中证500",  "中证1000",
                   "创业板指", "中证能源", "中证消费", "中证医药"};
  map<string, string> funds;
  map<string, F> latest;
  string day;
  scan(root / "audit.csv", true, [&](F &r) {
    if (r[0] == "date")
      return;
    check(r.size() == 22 && r[10] == "True" && r[0] == "2024-03-29");
    check(funds.emplace(r[3], r[18]).second);
  });
  check(funds.size() == 200);
  map<string, map<string, Obs>> history;
  map<string, F> audit;
  scan(root / "audit.tsv", false, [&](F &r) {
    if (r[0] == "mode")
      return;
    check(r.size() == 23 && r[0] == "scenario");
    if (!audit.contains(r[2]) || audit.at(r[2])[1] < r[1])
      audit[r[2]] = r;
    if (r[22] != "1" || r[21] == "NA" || r[9] == "NA")
      return;
    if (!(stod(r[21]) > 0 && stod(r[8]) > 0 && stod(r[9]) > 0))
      return;
    check(history[r[2]]
              .emplace(r[1], Obs{r[1], "", "", stod(r[9]), stod(r[7]),
                                 stod(r[8]), stod(r[21])})
              .second);
  });
  for (auto &[_, h] : history)
    while (h.size() > 61)
      h.erase(h.begin());
  scan(root / "pred.txt", false, [&](F &r) {
    check(r.size() == 21 && funds.contains(r[1]));
    if (day < r[0])
      day = r[0];
    auto &h = history[r[1]];
    if (h.contains(r[0])) {
      auto &o = h[r[0]];
      check(o.ver.empty() && o.cls == stod(r[11]) && o.stable == stod(r[20]));
      o.ver = r[7];
      o.rel = r[6];
    }
    if (latest[r[1]].empty() || latest[r[1]][0] < r[0])
      latest[r[1]] = r;
  });
  map<string, ml08::V> xs;
  vector<size_t> cols;
  scan(root / "returns.csv", true, [&](F &r) {
    if (r[0] == "date") {
      for (auto &id : ids)
        cols.push_back(find(r.begin(), r.end(), id) - r.begin());
      return;
    }
    erase(r[0], '-');
    for (auto j : cols)
      xs[r[0]].push_back(r.at(j).empty() ? ml08::NA : stod(r.at(j)));
  });
  map<string, Model> models;
  scan(root / "contrast.txt", false, [&](F &r) {
    check(r.size() == 14 && r[13].size() == 64);
    auto &m = models[r[0] + r[1]];
    auto &w = m.w;
    check(w.cls.w.size() == stoul(r[2]));
    if (w.cls.w.empty()) {
      w.version = r[13];
      w.release = stoll(r[1]);
      w.until = stoll(day + "150501");
    }
    check(w.version == r[13]);
    w.cls.w.push_back(stod(r[7]));
    w.stable.w.push_back(stod(r[8]));
    w.groups.push_back(stoi(r[3]));
    m.prev.push_back(stod(r[6]));
    m.off.push_back(stod(r[9]));
    m.unit.push_back(stod(r[10]));
  });
  map<string, F> close;
  if (argc == 3) {
    check(filesystem::file_size(argv[2]) < 100000000);
    ifstream in(argv[2]);
    string line;
    size_t count = 0;
    string iso =
        day.substr(0, 4) + "-" + day.substr(4, 2) + "-" + day.substr(6);
    while (getline(in, line)) {
      check(++count <= 600000 && line.size() < 1000);
      if (line.substr(7, 10) != iso)
        continue;
      if (line.ends_with('\r'))
        line.pop_back();
      istringstream s(line);
      F a;
      string v;
      while (getline(s, v, ','))
        a.push_back(v);
      check(a.size() == 8 && funds.contains(a[0]) && a[7] == "0" &&
            a[6].size() == 64);
      if (a[4] == "positive_volume" && stod(a[3]) > 0 && stod(a[2]) > 0)
        check(close.emplace(a[0], a).second);
    }
    check(!close.empty() && !in.bad());
  }
  cerr << "dated_closes=" << close.size() << "\n";
  J result = {{"asof", day + "150500"},
              {"evidence", "scenario"},
              {"version", "expanded-hex-" + day},
              {"funds", J::array()}};
  size_t checked = 0;
  for (auto &[code, name] : funds) {
    auto &r = latest.at(code);
    check(r[0] == day && r[10] == "NA" && r[3] == day + "150000" &&
          r[4] <= day + "150500" && r[5] <= day + "150500");
    auto &f = result["funds"].emplace_back(
        J{{"code", code},
          {"name", name},
          {"kind", r[2]},
          {"source", "天天基金及境内指数收盘回补 · 2024-03-29 场内规模代理样本 "
                     "· 仅本地研究"},
          {"anchor", stod(r[9])},
          {"anchor_date", r[8]},
          {"model", r[7]},
          {"release", r[6]},
          {"eligible", false},
          {"history", J::array()}});
    auto &row = audit.at(code);
    check(row[1] == day && abs(stod(row[7]) - stod(r[9])) < 1e-9 &&
          abs(stod(row[8]) - stod(r[11])) < 1e-9);
    f["cls"] = stod(r[11]);
    if (close.contains(code)) {
      f["price"] = stod(close.at(code)[2]);
      f["close_day"] = day;
      f["quote_version"] = close.at(code)[6];
      f["quote_received"] = close.at(code)[5];
      f["source"] =
          f.at("source").get<string>() + " · 正成交日收盘回补，无逐笔时间";
      f["eligible"] = row[22] == "1" && row[5] == "1" && r[8] == "20261224";
    }
    auto verify = [&](const Obs &o) -> const Model & {
      const auto &m = models.at(code + o.rel);
      auto &w = m.w;
      check(w.version == o.ver && w.cls.w.size() == 8);
      auto p = ml08::predict(w, stoll(o.day + "150500"), xs.at(o.day), o.base);
      check(abs(p.stable - o.stable) < 1e-9 && abs(p.cls - o.cls) < 1e-9);
      ++checked;
      return m;
    };
    if (r[20] != "NA") {
      auto &m =
          verify({day, r[7], r[6], 0, stod(r[9]), stod(r[11]), stod(r[20])});
      for (size_t i = 0; i < 8; ++i)
        f["weights"].push_back({{"label", names[i]},
                                {"group", m.w.groups[i]},
                                {"weight", m.w.stable.w[i]},
                                {"previous", m.prev[i]}});
      f["estimate"] = stod(r[20]);
      f["cls"] = stod(r[11]);
      if (r[12] != "NA" && r[13] != "NA") {
        f["lower"] = stod(r[12]);
        f["upper"] = stod(r[13]);
      }
    }
    auto &h = history.at(code);
    h.erase(day);
    while (h.size() > 60)
      h.erase(h.begin());
    for (auto &[d, o] : h) {
      auto &m = verify(o);
      auto error = [&](double x) { return 10000 * abs(log(x / o.nav)); };
      auto loss = [&](const ml08::V &v) {
        auto &x = xs.at(d);
        return error(o.base *
                     (1 + inner_product(v.begin(), v.end(), x.begin(), 0.)));
      };
      f["history"].push_back({{"day", d},
                              {"stable", error(o.stable)},
                              {"cls", error(o.cls)},
                              {"off", loss(m.off)},
                              {"unit", loss(m.unit)}});
    }
  }
  cerr << "verified_pairs=" << checked << "\n";
  cout << result.dump() << '\n';
} catch (const exception &e) {
  cerr << "scenario rejected: " << typeid(e).name() << '\n';
  return 1;
}
