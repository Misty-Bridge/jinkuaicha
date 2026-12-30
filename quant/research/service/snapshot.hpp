#pragma once
#include <chrono>
#include <cmath>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <set>
#include <sstream>
#include <stdexcept>
#include <sys/file.h>
#include <unistd.h>
using J = nlohmann::json;
namespace fs = std::filesystem;
using namespace std::chrono;
using namespace std::chrono_literals;
void require(bool b) {
  if (!b)
    throw std::runtime_error("invalid snapshot");
}
bool digits(std::string s, size_t n) {
  return s.size() == n && s.find_first_not_of("0123456789") == s.npos;
}
sys_seconds stamp(std::string s, bool day = false) {
  require(digits(s, day ? 8 : 14));
  year_month_day d{year(std::stoi(s.substr(0, 4))),
                   month(std::stoi(s.substr(4, 2))),
                   std::chrono::day(std::stoi(s.substr(6, 2)))};
  require(d.ok() && int(d.year()) >= 1990);
  if (day)
    return sys_days(d);
  int h = stoi(s.substr(8, 2)), m = stoi(s.substr(10, 2)),
      v = stoi(s.substr(12));
  require(h < 24 && m < 60 && v < 60);
  return sys_days(d) + hours(h) + minutes(m) + seconds(v);
}
std::string label(const J &a, const char *k) {
  auto x = a.at(k).get<std::string>();
  require(!x.empty() && x.size() <= 160 && x.find_first_of("\r\n\t") == x.npos);
  return x;
}
double val(const J &a, const char *k, double lo = 1e-8, double hi = 1e7) {
  auto &v = a.at(k);
  require(v.is_number());
  double x = v;
  require(x >= lo && x <= hi);
  return x;
}
sys_seconds now() { return floor<seconds>(system_clock::now()) + 8h; }
J project(const J &doc, sys_seconds t, bool fallback = false) {
  const auto asof = stamp(label(doc, "asof"));
  auto scope = label(doc, "evidence");
  require((scope == "scenario" || scope == "forward") && asof <= t);
  const auto &funds = doc.at("funds");
  require(funds.is_array() && !funds.empty() && funds.size() <= 250);
  bool expired = fallback || (scope == "forward" && t - asof > 10min);
  J out = {{"asof", doc.at("asof")},
           {"version", label(doc, "version")},
           {"evidence", scope},
           {"fallback", expired},
           {"funds", J::array()}};
  std::set<std::string> codes;
  for (auto &r : funds) {
    auto code = label(r, "code"), kind = label(r, "kind");
    require(digits(code, 6) && codes.insert(code).second &&
            (kind == "ETF" || kind == "LOF"));
    J f = {{"code", code},
           {"kind", kind},
           {"name", r.contains("name") ? label(r, "name") : code},
           {"source", label(r, "source")},
           {"direction", "unknown"},
           {"weights", J::array()},
           {"history", J::array()}};
    auto has = [&](const char *k) { return r.contains(k) && !r[k].is_null(); };
    if (has("anchor")) {
      require(stamp(label(r, "anchor_date"), true) <= asof);
      f["anchor"] = val(r, "anchor");
      f["anchor_date"] = r["anchor_date"];
    }
    if (!expired && scope == "scenario" && has("close_day") && has("price")) {
      require(stamp(label(r, "close_day"), true) == floor<days>(asof));
      f["close_day"] = r.at("close_day");
      f["price"] = val(r, "price");
      if (f.contains("anchor"))
        f["nominal_bp"] = (val(r, "price") / val(r, "anchor") - 1) * 10000;
    } else if (!expired && has("price")) {
      auto time = stamp(label(r, "clock"));
      require(time <= asof);
      f["clock"] = r["clock"];
      if ((scope == "scenario" || t - time <= 5min) && asof - time <= 5min &&
          floor<days>(time) == floor<days>(asof)) {
        f["price"] = val(r, "price");
        if (f.contains("anchor"))
          f["nominal_bp"] = (val(r, "price") / val(r, "anchor") - 1) * 10000;
      }
    }
    if (!expired && has("release")) {
      auto release = stamp(label(r, "release"));
      require(release <= asof);
      f["release"] = r["release"];
      f["model"] = label(r, "model");
      auto today = floor<days>(asof);
      auto monday = today - days(weekday(today).iso_encoding() - 1);
      bool usable = scope == "scenario"
                        ? asof - release <= days(7)
                        : floor<days>(t) < monday + days(7) &&
                              release >= monday - days(7) && release < monday &&
                              r.value("verified_release", false);
      f["expired"] = !usable;
      if (usable && has("weights")) {
        auto &ws = r["weights"];
        require(ws.is_array() && ws.size() <= 150);
        double sum = 0, prev = 0;
        size_t prior = 0;
        std::set<std::string> ids;
        for (auto &w : ws) {
          auto id = label(w, "label");
          require(ids.insert(id).second);
          double x = val(w, "weight", 0, 1);
          sum += x;
          J item = {{"label", id}, {"weight", x}};
          if (w.contains("group")) {
            require(w["group"].is_number_integer());
            item["group"] = val(w, "group", 0, 150);
          }
          if (w.contains("previous") && !w["previous"].is_null()) {
            double p = val(w, "previous", 0, 1);
            prev += p;
            ++prior;
            item["previous"] = p;
          }
          f["weights"].push_back(item);
        }
        require(ws.empty() || std::abs(sum - 1) < 1e-5);
        require(!prior || (prior == ws.size() && std::abs(prev - 1) < 1e-5));
      }
      if (usable && has("cls") && f.contains("anchor"))
        f["cls"] = val(r, "cls");
      if (usable && has("estimate") && f.contains("anchor")) {
        double x = val(r, "estimate");
        f["estimate"] = x;
        if (f.contains("price"))
          f["adjusted_bp"] = (val(r, "price") / x - 1) * 10000;
        if (has("lower") && has("upper")) {
          double a = val(r, "lower"), b = val(r, "upper");
          double ref = has("cls") ? val(r, "cls") : x;
          require(a <= ref && ref <= b);
          f["lower"] = a;
          f["upper"] = b;
          if (f.contains("price") && r.value("eligible", false) &&
              !f["weights"].empty() &&
              stamp(label(r, "anchor_date"), true) < floor<days>(asof)) {
            double p = val(r, "price");
            f["direction"] = p > b && p > x   ? "premium"
                             : p < a && p < x ? "discount"
                                              : "unknown";
          }
        }
      }
    }
    if (!expired && has("history")) {
      auto &h = r["history"];
      require(h.is_array() && h.size() <= 260);
      std::string last;
      for (auto &p : h) {
        auto d = label(p, "day");
        require(d > last && stamp(d, true) < floor<days>(asof));
        last = d;
        f["history"].push_back({{"day", d},
                                {"stable", val(p, "stable", 0, 1e6)},
                                {"cls", val(p, "cls", 0, 1e6)}});
        for (auto key : {"off", "unit"})
          if (p.contains(key))
            f["history"].back()[key] = val(p, key, 0, 1e6);
      }
    }
    out["funds"].push_back(f);
  }
  return out;
}
J load(const fs::path &p) {
  require(fs::is_regular_file(p) && fs::file_size(p) <= 8 * 1024 * 1024);
  std::ifstream in(p);
  return J::parse(in, [](int depth, J::parse_event_t, J &) {
    require(depth < 12);
    return true;
  });
}
void publish(fs::path src, fs::path dir, sys_seconds at = now()) {
  fs::create_directories(dir);
  auto active = dir / "current.json", backup = dir / "prior.json",
       tmp = dir / "next.tmp";
  int lock = open((dir / "lock").c_str(), O_CREAT | O_RDWR, 0600);
  require(lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) == 0);
  struct Close {
    int fd;
    ~Close() { close(fd); }
  } close_lock{lock};
  try {
    J doc = load(src);
    auto check = project(doc, at);
    require(!check["fallback"].get<bool>());
    if (fs::exists(active)) {
      auto old = load(active);
      require(old.at("asof") < doc.at("asof") &&
              old.at("evidence") == doc.at("evidence"));
      fs::copy_file(active, dir / "backup.tmp",
                    fs::copy_options::overwrite_existing);
      fs::rename(dir / "backup.tmp", backup);
    }
    std::ofstream file(tmp);
    file << doc.dump();
    file.close();
    require(file.good());
    fs::permissions(tmp, fs::perms::owner_read | fs::perms::owner_write |
                             fs::perms::group_read);
    fs::rename(tmp, active);
    fs::remove(dir / "failed");
  } catch (...) {
    std::ofstream(dir / "failed") << "invalid_update";
    throw;
  }
}
