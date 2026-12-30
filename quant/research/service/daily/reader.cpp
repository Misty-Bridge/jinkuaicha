#include "../snapshot.hpp"
#include <cmath>
#include <httplib.h>
#include <iomanip>
#include <mutex>
#include <numeric>
#include <openssl/sha.h>
#include <sys/resource.h>
#include <sys/stat.h>
using namespace std;
namespace {
using I = int64_t;
constexpr string_view scope = STYLE_EVIDENCE;
void only(const J &d, const set<string> &keys) {
  require(d.is_object());
  for (auto &[k, _] : d.items())
    require(keys.contains(k));
}
string textHash(const string &s) {
  unsigned char out[32];
  SHA256(reinterpret_cast<const unsigned char *>(s.data()), s.size(), out);
  ostringstream hexed;
  for (auto c : out)
    hexed << hex << setw(2) << setfill('0') << int(c);
  return hexed.str();
}
string digest(const J &doc) { return textHash(doc.dump()); }
string seal(const J &d, const char *k) {
  auto h = label(d, k);
  require(h.size() == 64 && h.find_first_not_of("0123456789abcdef") == h.npos);
  return h;
}
I integer(const J &j, const char *k, I upper = 4102444800000LL) {
  require(j.at(k).is_number_integer());
  I n = j.at(k);
  require(n >= 0 && n <= upper);
  return n;
}
string day(string s) {
  require(s.size() == 10 && s[4] == '-' && s[7] == '-');
  erase(s, '-');
  stamp(s, true);
  return s;
}
string hour(string s) {
  require(s.size() == 8 && s[2] == ':' && s[5] == ':');
  erase(s, ':');
  require(digits(s, 6));
  return s;
}
void tally(const J &a, int n, bool point) {
  only(a, {"complete", "answered", "checked", "unavailable", "pending",
           "correct", "mae_bp"});
  int answered = integer(a, "answered", n),
      checked = integer(a, "checked", answered);
  require(integer(a, "complete", n) >= answered &&
          checked + integer(a, "unavailable", n) + integer(a, "pending", n) ==
              answered);
  require(a.contains("correct") == (!point && checked >= 60) &&
          a.contains("mae_bp") == (point && checked >= 60));
  if (a.contains("correct"))
    integer(a, "correct", checked);
  if (a.contains("mae_bp"))
    val(a, "mae_bp", 0);
}
void recent(const J &r, string ts) {
  only(r, {"base", "from", "to", "nav", "direction", "premium", "discount",
           "errors"});
  int n = integer(r, "base", 126);
  require(n > 0);
  auto from = day(label(r, "from")), to = day(label(r, "to"));
  require(from <= to && to < ts);
  tally(r.at("nav"), n, true);
  tally(r.at("direction"), n, false);
  auto &d = r.at("direction");
  for (auto k : {"premium", "discount"}) {
    auto &v = r.at(k);
    only(v, {"answered", "checked", "wrong", "pending", "unavailable"});
    require(integer(v, "checked", n) + integer(v, "pending", n) +
                integer(v, "unavailable", n) ==
            integer(v, "answered", n));
    require(integer(v, "wrong", n) <= integer(v, "checked", n));
  }
  for (auto k : {"answered", "checked", "pending", "unavailable"})
    require(integer(r.at("premium"), k, n) + integer(r.at("discount"), k, n) ==
            integer(d, k, n));
  if (d.contains("correct"))
    require(integer(d, "correct", n) + integer(r.at("premium"), "wrong", n) +
                integer(r.at("discount"), "wrong", n) ==
            integer(d, "checked", n));
  auto &e = r.at("errors");
  require(e.is_array() && e.size() == size_t(integer(r.at("nav"), "checked")));
  string last;
  double sum = 0;
  for (auto &v : e) {
    require(v.is_array() && v.size() == 2 && v[0].is_string() &&
            v[1].is_number());
    auto current = day(v[0]);
    require(current > last && current >= from && current <= to);
    last = current;
    double err = v[1];
    require(err >= 0 && err < 1e7);
    sum += err;
  }
  if (e.size() >= 60)
    require(abs(sum / e.size() - val(r.at("nav"), "mae_bp", 0)) < 1e-7);
}
void weights(const J &w, size_t n) {
  require(w.is_array() && w.size() == n);
  double sum = 0;
  for (auto &v : w) {
    require(v.is_number() && v >= 0 && v <= 1);
    sum += v.get<double>();
  }
  require(abs(sum - 1) < 1e-6);
}
void style(const J &f, const J &model, size_t width) {
  only(f, {"version", "weights", "days", "n", "rmse_bp", "r2", "from", "to",
           "previous", "previous_version"});
  require(!f.contains("days") && integer(f, "n", 252) >= 126);
  seal(f, "version");
  val(f, "rmse_bp", 0);
  if (f.contains("r2"))
    val(f, "r2", -1e12, 1.000001);
  auto a = day(label(f, "from")), b = day(label(f, "to"));
  require(a <= b && b <= day(label(model, "training_end")));
  weights(f.at("weights"), width);
  require(f.contains("previous") == f.contains("previous_version"));
  if (f.contains("previous")) {
    weights(f.at("previous"), width);
    seal(f, "previous_version");
  }
}
void empirical(const J &e) {
  only(e, {"n", "lower", "upper"});
  require(integer(e, "n", 126) >= 60 && val(e, "lower") <= val(e, "upper"));
}
const set<string> state = {
    "input_missing",        "expired",     "no_release", "bounds_invalid",
    "insufficient_history", "unqualified", "pending"};
string permission(const fs::path &file, I at) {
  if (scope != "forward")
    return {};
  require(fs::is_regular_file(file) && !fs::is_symlink(file) &&
          fs::file_size(file) <= 65536);
  ifstream in(file, ios::binary);
  require(in.good());
  string bytes{istreambuf_iterator<char>(in), {}};
  auto g = J::parse(bytes);
  require(g.at("schema") == "ml05.c5.grant.v1" && g.at("scope") == scope &&
          g.at("rule") == STYLE_RULE);
  require(g.at("enabled") == true && g.at("allow_derived_display") == true &&
          g.at("allow_confirmed_display") == true);
  require(integer(g, "approved_ms") <= at && integer(g, "expires_ms") > at);
  return textHash(bytes);
}
J access(const fs::path &root, const J &expected) {
  if (scope != "forward")
    return J();
  only(expected, {"funds", "indices", "trades"});
  J seen;
  auto pin = [&](string name, fs::path p) {
    require(fs::is_regular_file(p) && !fs::is_symlink(p) &&
            fs::file_size(p) <= 65536);
    ifstream file(p, ios::binary);
    require(file.good());
    string body{istreambuf_iterator<char>(file), {}};
    require(!body.empty());
    seen[name] = textHash(body);
  };
  pin("funds", root / "funds/policy.json");
  if (expected.contains("indices"))
    pin("indices", root / "indices/authorization.json");
  if (expected.contains("trades"))
    pin("trades", root / "trades/grant.json");
  require(expected == seen);
  pin("calendar", root / "calendar/approved.json");
  return seen;
}
J retired(fs::path dir) {
  auto file = dir / "withdrawn.json";
  if (!exists(file))
    return J::object();
  auto d = load(file);
  auto tag = seal(d, "hash");
  d.erase("hash");
  require(digest(d) == tag);
  auto &list = d.at("versions");
  require(list.is_object() && list.size() <= 4096);
  return list;
}
J screen(J d, I nowMs, const fs::path &dir, string policy, bool fallback,
         const fs::path &root, J &pins) {
  auto hash = seal(d, "hash");
  d.erase("hash");
  require(digest(d) == hash);
  if (scope == "forward") {
    require(seal(d, "permit_sha256") == policy);
    seal(d, "calendar_version");
    pins = access(root, d.at("grants"));
    require(pins.at("calendar") == d.at("calendar_version"));
    require(!d.contains("model") || pins.contains("indices"));
    d.erase("grants");
    d.erase("permit_sha256");
    d.erase("calendar_version");
    if (d.contains("receipt")) {
      seal(d, "receipt");
      d.erase("receipt");
    }
    if (fallback)
      require(d.at("mode") == "reference" && !d.contains("model"));
  } else
    require(!fallback);
  auto denied = retired(dir);
  bool priorRetired = false;
  if (d.contains("prior_model")) {
    require(d.contains("model"));
    priorRetired = denied.contains(seal(d, "prior_model"));
    d.erase("prior_model");
  }
  only(d, {"schema", "scope", "strategy", "rule", "series", "day", "clock",
           "source", "mode", "calendar", "ids", "generated_ms", "rights",
           "funds", "model", "permitted_until_ms"});
  require(d.at("schema") == "style.c5.v1" &&
          d.at("strategy") == "strict-z2.v1" && d.at("scope") == scope &&
          d.at("rule") == STYLE_RULE);
  require(d.at("rights") == (scope == "local"   ? "local_only"
                             : scope == "paper" ? "paper_only"
                                                : "derived_only"));
  auto dt = day(label(d, "day")), slot = hour(label(d, "clock"));
  auto ts = stamp(dt + slot);
  auto recorded = integer(d, "generated_ms");
  if (scope == "paper")
    nowMs = recorded;
  require(recorded <= nowMs && integer(d, "permitted_until_ms") > nowMs);
  I point =
      duration_cast<milliseconds>(ts.time_since_epoch()).count() - 28800000;
  require(point <= recorded && recorded < point + 5000);
  seal(d, "series");
  label(d, "source");
  label(d, "calendar");
  require(d.at("ids").is_array() && d.at("ids").size() >= 2 &&
          d.at("ids").size() <= 32);
  for (auto &id : d.at("ids"))
    require(id.is_string() && id.get<string>().size() <= 28);
  bool decision = d.at("mode") == "decision";
  require(decision || d.at("mode") == "reference");
  if (decision)
    require(slot == "103000" || slot == "113000" || slot == "143000" ||
            slot == "150500");
  bool active = false;
  bool withdrawn = false;
  if (d.contains("model")) {
    auto &m = d.at("model");
    only(m, {"status", "version", "from", "until", "sealed", "training_end"});
    auto version = seal(m, "version");
    auto from = day(label(m, "from")), to = day(label(m, "until")),
         release = label(m, "sealed");
    require(release.size() == 19 && release[10] == ' ');
    auto t = stamp(day(release.substr(0, 10)) + hour(release.substr(11)));
    require(day(label(m, "training_end")) < from && t < stamp(from, true) &&
            t <= ts && to > from);
    active = m.at("status") == "active";
    require(active ? (decision && from <= dt && dt < to)
                   : (!decision && m.at("status") == "candidate" &&
                      scope == "local" && dt < from));
    withdrawn = denied.contains(version);
  }
  bool stale = fallback || withdrawn || (decision && nowMs >= point + 600000);
  auto &funds = d.at("funds");
  require(funds.is_array() && !funds.empty() && funds.size() <= 250);
  set<string> codes;
  for (auto &f : funds) {
    only(f, {"name", "kind", "code", "anchor", "barrier", "nav", "direction",
             "style", "recent", "price", "price_time", "adjusted_bp",
             "nominal_bp", "nav_until_ms", "price_until_ms"});
    auto c = label(f, "code");
    require(digits(c, 6) && codes.insert(c).second);
    require(f.at("kind") == "ETF" || f.at("kind") == "LOF");
    label(f, "name");
    if (f.contains("anchor")) {
      auto &a = f.at("anchor");
      only(a, {"value", "date"});
      val(a, "value");
      require(day(label(a, "date")) <= dt);
    }
    if (f.contains("style"))
      style(f.at("style"), d.at("model"), d.at("ids").size());
    if (f.contains("recent"))
      recent(f.at("recent"), dt);
    auto &nav = f.at("nav");
    if (f.contains("barrier")) {
      auto why = label(f, "barrier");
      if (why == "disclosed")
        require(nav.at("status") == "disclosed");
      else {
        require(why == "off_grid" || why == "calendar_unknown" ||
                why == "unverified_unit");
        require(!f.contains("price") && nav.at("status") != "accepted" &&
                f.at("direction") != "discount" &&
                f.at("direction") != "premium");
        if (why != "unverified_unit")
          require(f.contains("anchor"));
      }
    }
    if (nav.at("status") == "disclosed") {
      only(nav, {"status"});
      require(f.at("direction") == "disclosed" &&
              f.at("anchor").at("date") == d.at("day"));
      nav["status"] = "pending";
      f["direction"] = "pending";
    }
    auto status = label(nav, "status"), side = label(f, "direction");
    bool pointOk = status == "accepted", trade = f.contains("price"),
         answer = side == "premium" || side == "discount";
    require(state.contains(side) || answer || side == "price_missing" ||
            side == "price_expired" || side == "abstain" ||
            (side == "crosses_parity" || side == "parity"));
    if (answer || side == "abstain" ||
        (side == "crosses_parity" || side == "parity"))
      require(trade && active && f.contains("style"));
    if (pointOk) {
      require(active && f.contains("anchor") && f.contains("style"));
      only(nav, {"status", "lower", "estimate", "upper", "empirical"});
      empirical(nav.at("empirical"));
      require(val(nav, "lower") <= val(nav, "estimate") &&
              val(nav, "estimate") <= val(nav, "upper"));
    } else {
      only(nav, {"status"});
      require(state.contains(status) || status == "anchor_better" ||
              status == "risk_high");
    }
    require(f.contains("adjusted_bp") == (trade && pointOk && answer));
    require(f.contains("nominal_bp") == trade &&
            f.contains("price_time") == trade &&
            f.contains("price_until_ms") == trade);
    if (trade) {
      if (scope == "forward")
        require(pins.contains("trades"));
      require(side != "price_missing" && side != "price_expired" && decision &&
              stamp(dt + hour(label(f, "price_time"))) <= ts);
      auto bp = [&](double base) {
        return (val(f, "price") / base - 1) * 10000;
      };
      require(abs(bp(val(f.at("anchor"), "value")) -
                  val(f, "nominal_bp", -10000, 1e13)) < 1e-6);
      if (pointOk && answer)
        require(abs(bp(val(nav, "estimate")) -
                    val(f, "adjusted_bp", -10000, 1e13)) < 1e-6);
    }
    bool expired = stale || (f.contains("nav_until_ms") &&
                             integer(f, "nav_until_ms") <= nowMs);
    if (pointOk || answer)
      require(f.contains("nav_until_ms"));
    if (expired) {
      nav = {{"status", "expired"}};
      f["direction"] = "expired";
      f.erase("adjusted_bp");
    }
    if (stale || (trade && integer(f, "price_until_ms") <= nowMs)) {
      if (!stale)
        f["direction"] = "price_expired";
      for (auto k : {"price", "price_time", "nominal_bp", "adjusted_bp"})
        f.erase(k);
    }
    if (withdrawn)
      f.erase("style");
    else if (priorRetired && f.contains("style")) {
      f["style"].erase("previous");
      f["style"].erase("previous_version");
    }
    f.erase("nav_until_ms");
    f.erase("price_until_ms");
  }
  if (withdrawn)
    d.erase("model");
  d.erase("permitted_until_ms");
  d["version"] = hash;
  d["stale"] = stale;
  return d;
}
} // namespace

int main(int argc, char **argv) try {
  rlimit memory{384 << 20, 384 << 20};
  require(setrlimit(RLIMIT_AS, &memory) == 0);
  require(argc == (scope == "forward" ? 4 : 3));
  fs::path dir = argv[1];
  fs::path policyPath = argc == 4 ? argv[3] : "";
  string command = argv[2];
  auto asof = []() {
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch())
        .count();
  };
  if (command == "check") {
    bool backup = exists(dir / "failed.json");
    auto now = asof();
    J pins;
    auto a = screen(load(dir / (backup ? "confirmed.json" : "current.json")),
                    now, dir, permission(policyPath, now), backup,
                    policyPath.parent_path(), pins);
    cout << scope << " " << a.at("mode") << " " << a.at("funds").size() << " "
         << a.at("version") << "\n";
    return 0;
  }
  int port = stoi(command);
  require(port >= 1024 && port <= 65535);
  httplib::Server app;
  app.new_task_queue = []() { return new httplib::ThreadPool(2, 24); };
  app.set_payload_max_length(1024);
  app.set_read_timeout(3, 0);
  app.set_write_timeout(3, 0);
  app.set_keep_alive_max_count(8);
  mutex guard;
  J pins;
  string body, issued, banMark;
  I valid = 0, expiry = 0;
  struct stat st {};
  app.Get("/style/api/selection", [&](const httplib::Request &req,
                                      httplib::Response &res) {
    res.set_header("Cache-Control", "private, no-store");
    res.set_header("X-Content-Type-Options", "nosniff");
    res.set_header("Content-Language", "zh-CN");
    try {
      require(req.params.empty() && req.body.empty());
      lock_guard lock(guard);
      I now = asof();
      auto rights = permission(policyPath, now);
      bool backup = exists(dir / "failed.json");
      struct stat info {};
      auto file = dir / (backup ? "confirmed.json" : "current.json");
      require(lstat(file.c_str(), &info) == 0 && S_ISREG(info.st_mode));
      auto bans = retired(dir).dump();
      if (body.empty() || rights != issued || now >= valid ||
          now < valid - 1000 || bans != banMark || st.st_ino != info.st_ino ||
          st.st_size != info.st_size ||
          st.st_mtim.tv_sec != info.st_mtim.tv_sec ||
          st.st_mtim.tv_nsec != info.st_mtim.tv_nsec) {
        auto d = load(file);
        auto until = min<I>(now + 30000, integer(d, "permitted_until_ms"));
        if (scope != "paper") {
          for (auto &f : d.at("funds"))
            for (auto k : {"nav_until_ms", "price_until_ms"})
              if (f.contains(k) && integer(f, k) > now)
                until = min<I>(until, integer(f, k));
        }
        J next;
        auto a = screen(move(d), now, dir, rights, backup,
                        policyPath.parent_path(), next);
        body = a.dump();
        pins = move(next);
        valid = min(now + 1000, until);
        expiry = until;
        st = info;
        issued = rights;
        banMark = bans;
      }
      require(backup == exists(dir / "failed.json") &&
              issued == permission(policyPath, asof()) &&
              banMark == retired(dir).dump());
      if (scope == "forward") {
        auto source = pins;
        source.erase("calendar");
        require(access(policyPath.parent_path(), source) == pins);
      }
      I ttl = expiry - asof();
      if (scope == "forward") {
        require(ttl > 0);
        res.set_header("X-Style-Valid-Ms", to_string(ttl));
      }
      res.set_content(body, "application/json; charset=utf-8");
    } catch (...) {
      res.status = 503;
      res.set_content(R"({"error":"unavailable"})", "application/json");
    }
  });
  return app.listen("127.0.0.1", port) ? 0 : 1;
} catch (...) {
  cerr << "style-daily-reader: no verified snapshot\n";
  return 1;
}
