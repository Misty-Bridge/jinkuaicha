// ML09 scenario-pilot8-full only. Never promote this replay to forward data.
#include "model.hpp"
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <sstream>
using namespace std;
using J = nlohmann::json;
using F = vector<string>;
void check(bool ok) {
  if (!ok)
    throw runtime_error("incompatible pilot");
}
vector<F> rows(filesystem::path path, bool csv = false) {
  check(filesystem::file_size(path) < 64000000);
  ifstream in(path);
  string s;
  vector<F> out;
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
    check(!f.empty() && out.size() < 100000);
    out.push_back(f);
  }
  check(!out.empty());
  return out;
}
int main(int argc, char **argv) try {
  check(argc == 2);
  filesystem::path root = argv[1];
  const F ids = {"sh000300", "sh000016", "sh000905", "sh000852",
                 "sz399006", "sh000928", "sh000932", "sh000933"};
  const F names = {"沪深300",  "上证50",   "中证500",  "中证1000",
                   "创业板指", "中证能源", "中证消费", "中证医药"};
  map<string, string> funds = {
      {"510300", "沪深300"},  {"510050", "上证50"},
      {"159915", "创业板"},   {"161725", "招商中证白酒"},
      {"163406", "兴全合润"}, {"161005", "富国天惠成长"}};
  map<string, F> latest;
  string day;
  for (auto &r : rows(root / "pred.txt")) {
    check(r.size() == 21 && funds.contains(r[1]));
    if (day < r[0])
      day = r[0];
    if (latest[r[1]].empty() || latest[r[1]][0] < r[0])
      latest[r[1]] = r;
  }
  auto returns = rows(root / "returns.csv", true);
  ml08::V x;
  for (auto &r : returns) {
    string d = r[0];
    erase(d, '-');
    if (d != day)
      continue;
    for (auto &id : ids)
      x.push_back(stod(r.at(find(returns[0].begin(), returns[0].end(), id) -
                            returns[0].begin())));
  }
  check(x.size() == ids.size());
  map<string, vector<F>> weights, loss;
  for (auto &r : rows(root / "contrast.txt")) {
    check(r.size() == 11);
    if (latest.at(r[0])[6] == r[1])
      weights[r[0]].push_back(r);
  }
  for (auto &r : rows(root / "loss.csv", true)) {
    check(r.size() == 6);
    erase(r[1], '-');
    if (r[1] < day)
      loss[r[0]].push_back(r);
  }
  J result = {{"asof", day + "150500"},
              {"evidence", "scenario"},
              {"version", "pilot8-" + day},
              {"funds", J::array()}};
  for (auto &[code, name] : funds) {
    auto &r = latest.at(code);
    check(r[0] == day && r[10] == "NA" && r[3] == day + "150000" &&
          r[4] <= day + "150500" && r[5] <= day + "150500");
    auto &f = result["funds"].emplace_back(
        J{{"code", code},
          {"name", name},
          {"kind", r[2]},
          {"source", "天天基金历史净值 · 境内指数收盘回补 · 仅本地研究"},
          {"anchor", stod(r[9])},
          {"anchor_date", r[8]},
          {"model", r[7]},
          {"release", r[6]},
          {"eligible", false},
          {"history", J::array()}});
    ml08::Week w;
    w.release = stoll(r[6]);
    w.until = stoll(day + "150501");
    w.version = r[7];
    auto &a = weights.at(code);
    check(a.size() == 8);
    for (size_t i = 0; i < a.size(); ++i) {
      check(stoul(a[i][2]) == i);
      w.cls.w.push_back(stod(a[i][7]));
      w.stable.w.push_back(stod(a[i][8]));
      f["weights"].push_back({{"label", names[i]},
                              {"group", stoi(a[i][3])},
                              {"weight", w.stable.w.back()},
                              {"previous", stod(a[i][6])}});
    }
    auto p = ml08::predict(w, stoll(day + "150500"), x, stod(r[9]));
    check(abs(p.stable - stod(r[20])) < 1e-9 &&
          abs(p.cls - stod(r[11])) < 1e-9);
    f["estimate"] = p.stable;
    f["cls"] = p.cls;
    if (r[12] != "NA" && r[13] != "NA") {
      f["lower"] = stod(r[12]);
      f["upper"] = stod(r[13]);
    }
    auto &h = loss.at(code);
    for (size_t i = h.size() > 60 ? h.size() - 60 : 0; i < h.size(); ++i) {
      auto &v = h[i];
      f["history"].push_back({{"day", v[1]},
                              {"cls", stod(v[2])},
                              {"stable", stod(v[3])},
                              {"off", stod(v[4])},
                              {"unit", stod(v[5])}});
    }
  }
  cout << result.dump() << '\n';
} catch (...) {
  cerr << "pilot rejected\n";
  return 1;
}
