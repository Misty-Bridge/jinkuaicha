#pragma once
#include "core.hpp"
#include <sys/stat.h>

namespace style::v3 {
struct Timed {
  I at, cutoff;
  string day, slot;
  Timed(I actual)
      : at(actual), cutoff(actual - actual % 1000),
        day(bj(actual).substr(0, 8)), slot(bj(actual).substr(8)) {}
  bool close() const { return slot == "150500"; }
  string point() const { return day + slot; }
  bool supported() const {
    return (close() || slot == "103000" || slot == "113000" ||
            slot == "143000") &&
           idx::cn_session(floor<days>(stamp(point()))) == true;
  }
};
void atomicJson(fs::path p, J document, bool replace = false,
                bool readable = false) {
  if (p.parent_path().empty())
    p = fs::path(".") / p;
  fs::create_directories(p.parent_path());
  auto data = document.dump();
  require(data.size() <= 8 * 1024 * 1024);
  auto tmp = p.string() + ".tmp";
  fs::remove(tmp);
  int file = open(tmp.c_str(), O_CREAT | O_WRONLY | O_EXCL | O_CLOEXEC, 0600);
  require(file >= 0);
  try {
    for (size_t n = 0; n < data.size();) {
      auto m = write(file, data.data() + n, data.size() - n);
      require(m > 0);
      n += m;
    }
    require(!readable || fchmod(file, 0640) == 0);
    require(fsync(file) == 0);
  } catch (...) {
    close(file);
    throw;
  }
  require(close(file) == 0);
  require(replace || !exists(p));
  fs::rename(tmp, p);
  int dir = open(p.parent_path().c_str(), O_RDONLY | O_DIRECTORY);
  require(dir >= 0);
  bool saved = fsync(dir) == 0;
  close(dir);
  require(saved);
}
J verified(fs::path p) {
  auto j = load(p);
  require(j.at("hash") == hashOf(j));
  return j;
}
struct Archive {
  fs::path dir;
  string series;
  J body() {
    return {
        {"scope", SCOPE}, {"plan", PLAN}, {"rule", RULE}, {"series", series}};
  }
  J read(fs::path p) {
    auto d = verified(p);
    require(d.at("scope") == SCOPE && d.at("series") == series &&
            d.at("rule") == RULE && d.at("plan") == PLAN);
    return d;
  }
  void save(fs::path path, J d, bool replace = false) {
    d["hash"] = hashOf(d);
    atomicJson(path, d, replace);
  }
  // Only the first valid publication enters calibration. Revisions are stored
  // separately and never overwrite an earlier version.
  void observe(const J &batch, I at) {
    require(batch.at("authorized") == true && batch.at("series") == series);
    auto day = label(batch, "day");
    require(stamp(day, true) <= stamp(bj(at)) &&
            idx::cn_session(floor<days>(stamp(day, true))) == true);
    auto &funds = batch.at("funds");
    require(funds.is_object() && !funds.empty() && funds.size() <= 250);
    auto version = label(batch, "version");
    require(sha(version));
    auto path = dir / "labels" / (day + ".json");
    J d = exists(path) ? read(path) : body();
    d["day"] = day;
    bool added = false;
    auto &first = d["funds"];
    for (auto &[code, r] : funds.items()) {
      require(digits(code, 6));
      if (r.at("first_verified") != true)
        continue;
      auto visible = integer(r, "first_visible_ms"),
           received = integer(r, "received_ms"),
           validated = integer(r, "validated_ms");
      require(bj(visible).substr(0, 8) >= day && visible <= received &&
              received <= validated && validated <= at);
      auto v = label(r, "nav");
      positive(v);
      if (first.contains(code))
        continue;
      added = true;
      first[code] = {{"nav", v},
                     {"first_visible_ms", visible},
                     {"received_ms", received},
                     {"validated_ms", validated},
                     {"known_ms", at},
                     {"version", version}};
    }
    auto archived = dir / "receipts" / day / (hash256(batch.dump()) + ".json");
    if (!exists(archived))
      atomicJson(archived, batch);
    if (added) {
      invalidate(at);
      save(path, d, true);
    }
  }
  string generation() {
    auto p = dir / "generation.json";
    return exists(p) ? label(read(p), "hash") : string(64, '0');
  }
  void invalidate(I at) {
    auto d = body();
    d["prev"] = generation();
    d["at"] = at;
    save(dir / "generation.json", d, true);
  }
  // Derive calibration ahead of the slot, but bind it to both exact slot and
  // ledger revision. A newly revealed label invalidates the precomputation.
  void prepare(const Timed &t, I at) {
    require(at < t.cutoff && bj(at).substr(0, 8) == t.day && t.supported());
    auto data = body();
    data["point"] = t.point();
    data["at"] = at;
    data["generation"] = generation();
    data["rows"] = J::object();
    for (auto &[code, h] : history(t)) {
      auto c = calibrate(h, t.cutoff);
      auto &row = data["rows"][code];
      row = {{"n", c.n},
             {"first", h.first},
             {"last", h.last},
             {"nav", h.nav.view()},
             {"direction", h.direction.view()}};
      if (isfinite(c.q)) {
        row["q"] = c.q;
        row["qH"] = c.qH;
        row["p05"] = c.p05;
        row["p95"] = c.p95;
      }
      if (isfinite(c.median))
        row["median"] = c.median;
    }
    save(dir / "prepared" / (t.point() + ".json"), data, true);
  }
  map<string, History> restore(const Timed &t, string &proof) {
    auto data = read(dir / "prepared" / (t.point() + ".json"));
    require(data.at("point") == t.point() && integer(data, "at") < t.cutoff &&
            data.at("generation") == generation());
    proof = label(data, "hash");
    map<string, History> out;
    for (auto &[code, row] : data.at("rows").items()) {
      auto &h = out[code];
      Calibration c;
      c.n = row.at("n");
      require(c.n >= 0 && c.n <= 126);
      if (c.n >= 60) {
        c.q = val(row, "q", 0);
        c.qH = val(row, "qH", 0);
        c.p05 = val(row, "p05", -1e7);
        c.p95 = val(row, "p95", -1e7);
      }
      if (row.contains("median"))
        c.median = val(row, "median", 0);
      h.prepared = c;
      h.first = label(row, "first");
      h.last = label(row, "last");
      auto counts = [](const J &x) {
        return Tally{x.at("base"), x.at("scorable"), x.at("answered"),
                     x.at("labeled")};
      };
      h.nav = counts(row.at("nav"));
      h.direction = counts(row.at("direction"));
    }
    return out;
  }

  fs::path events(const string &slot) const { return dir / "events" / slot; }
  fs::path event(const Timed &t) const {
    return events(t.slot) / (t.day + ".json");
  }
  map<string, History> history(const Timed &t) {
    map<string, History> all;
    vector<fs::path> paths;
    if (!exists(events(t.slot)))
      return all;
    for (auto &e : fs::directory_iterator(events(t.slot))) {
      if (e.path().extension() != ".json")
        continue;
      auto day = e.path().stem().string();
      require(digits(day, 8));
      if (day < t.day)
        paths.push_back(e.path());
    }
    require(paths.size() <= 4096);
    sort(paths.begin(), paths.end());
    for (size_t i = 0; i < paths.size(); ++i) {
      auto day = paths[i].stem().string();
      auto d = read(paths[i]);
      require(d.at("point") == day + t.slot);
      auto decided = integer(d, "decision_ms"),
           sealed = integer(d, "sealed_ms");
      require(bj(decided) == day + t.slot && decided <= sealed &&
              sealed < t.cutoff);
      auto labelsPath = dir / "labels" / (day + ".json");
      auto labels = exists(labelsPath) ? read(labelsPath) : J();
      if (!labels.is_null())
        require(labels.at("day") == day);
      for (auto &[code, f] : d.at("funds").items()) {
        auto &h = all[code];
        bool known = false;
        if (!labels.is_null() && labels.at("funds").contains(code)) {
          auto &obs = labels.at("funds").at(code);
          auto unlocked = integer(obs, "known_ms");
          known =
              unlocked <= t.cutoff && integer(obs, "first_visible_ms") > sealed;
          if (known && f.contains("cls")) {
            double target = positive(label(obs, "nav"));
            auto loss = [&](double x) { return abs(log(x / target)) * 1e4; };
            h.errors.push_back({unlocked, day, label(obs, "version"),
                                log(target / positive(label(f, "cls"))) * 1e4,
                                loss(val(f, "anchor"))});
          }
        }
        if (f.contains("R"))
          h.prior_risks.push_back(val(f, "R", 0));
        if (paths.size() - i <= 126) {
          if (h.first.empty())
            h.first = day;
          h.last = day;
          h.nav.add(f.at("nav_eligible"), f.at("nav") == "accepted", known);
          h.direction.add(f.at("direction_eligible"),
                          f.at("direction") == "premium" ||
                              f.at("direction") == "discount",
                          known);
        }
      }
    }
    return all;
  }
};
} // namespace style::v3
