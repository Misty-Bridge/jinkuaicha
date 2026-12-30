#pragma once
#include "delivery.hpp"
#include "schedule.hpp"
namespace c5 {
// The trusted quote publisher calls one bounded CLI, never the reader.
// Keep the provider's version, the publisher's digest and our receipt time
// distinct. Sequences are per exchange day AND slot.
void fieldsOnly(const J &doc, const set<string> &keys) {
  check(doc.is_object());
  for (auto &[k, _] : doc.items())
    check(keys.contains(k));
}
string tradeGrant(const Path &p, const string &series, I at) {
  auto raw = readFile(p.source / "trades/grant.json");
  auto g = J::parse(raw);
  check(g.at("schema") == "ml04.trade.grant.v1" && g.at("scope") == SCOPE &&
        g.at("series") == series);
  check(g.at("authorized") == true && g.at("allow_price_display") == true &&
        g.at("allow_derived_display") == true);
  check(integer(g, "approved_ms") <= at && integer(g, "expires_ms") > at &&
        sha(label(g, "reference")) && g.at("reference") != string(64, '0'));
  return raw;
}
J verifyTrade(const J &row, const Timed &t, I received) {
  fieldsOnly(row,
             {"source_ms", "available_ms", "received_ms", "validated_ms",
              "expires_ms", "volume", "price", "positive_trade", "same_unit",
              "unadjusted", "version", "raw_sha256", "evidence"});
  check(integer(row, "validated_ms") <= received &&
        sha(label(row, "raw_sha256")) &&
        row.at("raw_sha256") != string(64, '0'));
  check(row.at("version") != string(64, '0') &&
        label(row, "price").size() <= 26);
  auto x = trade(J{{"trade", row}}, t, received);
  check(!x.value.empty());
  return row;
}
fs::path quoteLog(const Path &p, const Timed &t, I sequence) {
  return p.source / "trades" / "receipts" / t.day / t.slot.substr(0, 4) /
         receiptName(sequence);
}
fs::path tradeTip(const Path &p, const Timed &t) {
  return p.source / "trades" / (t.slot.substr(0, 4) + ".json");
}
J latestQuotes(const Path &p, const J &cfg, const Timed &t, I at) {
  auto policy = tradeGrant(p, universe(cfg), t.cutoff);
  auto tip = load(tradeTip(p, t));
  integrity(tip);
  check(contract(tip, "ml04.c5.v1", universe(cfg), t.day, at) &&
        tip.at("cutoff_ms") == t.cutoff &&
        tip.at("slot") == t.slot.substr(0, 4));
  check(tip.at("grant_sha256") == hash256(policy) &&
        tip.at("source") == J::parse(policy).at("source"));
  check(tip == load(quoteLog(p, t, integer(tip, "sequence"))));
  return tip;
}
J deliverQuotes(const Path &p, const J &cfg, const J &g, const string &bytes,
                I got, optional<I> clock = {}) {
  check(!clock || SCOPE == "paper");
  checkGrant(g, cfg, got);
  check(!bytes.empty() && bytes.size() <= 1024 * 1024);
  auto doc = J::parse(bytes);
  fieldsOnly(doc, {"schema", "scope", "source", "sequence", "series", "day",
                   "slot", "funds"});
  const auto day = label(doc, "day"), slot = label(doc, "slot");
  check(digits(day, 8) && digits(slot, 4) && bj(got).substr(0, 8) == day);
  Timed target(untilMs(day + slot + "00"));
  check(target.supported() && got < target.cutoff);
  checkSlot(p, g, target, got);
  const auto series = universe(cfg);
  auto delegation = tradeGrant(p, series, got);
  auto policy = J::parse(delegation);
  check(integer(policy, "expires_ms") > target.cutoff &&
        integer(g, "expires_ms") > target.cutoff);
  check(doc.at("schema") == "ml04.trade.v1" && doc.at("series") == series &&
        doc.at("scope") == SCOPE && doc.at("source") == policy.at("source"));
  auto current = tradeTip(p, target);
  I before = 0;
  if (exists(current)) {
    auto last = load(current);
    integrity(last);
    check(last.at("slot") == slot && last.at("day") <= day);
    if (last.at("day") == day)
      before = integer(last, "sequence");
  }
  auto n = integer(doc, "sequence");
  check(n > 0 && n <= before + 1 && n <= 1024);
  auto fn = quoteLog(p, target, n);
  auto digest = hash256(bytes);
  J packet;
  if (exists(fn)) {
    packet = load(fn);
    integrity(packet);
    check(packet.at("payload") == digest &&
          packet.at("grant_sha256") == hash256(delegation) &&
          integer(packet, "generated_ms") <= got);
  } else {
    check(n == before + 1);
    auto &rows = doc.at("funds");
    check(rows.is_object() && rows.size() <= cfg.at("roster").size());
    J checked = J::object();
    for (auto &[c, r] : rows.items()) {
      check(cfg.at("roster").contains(c));
      checked[c] = verifyTrade(r, target, got);
    }
    auto at = clock.value_or(ms());
    check(at >= got && at < target.cutoff);
    packet = {{"schema", "ml04.c5.v1"},
              {"series", series},
              {"scope", SCOPE},
              {"source", policy.at("source")},
              {"sequence", n},
              {"day", day},
              {"slot", slot},
              {"cutoff_ms", target.cutoff},
              {"received_ms", got},
              {"generated_ms", at},
              {"grant_sha256", hash256(delegation)},
              {"authorized", true},
              {"allow_derived_display", true},
              {"payload", digest},
              {"funds", move(checked)}};
    packet["version"] = hash256(packet.dump());
    atomicJson(fn, packet, false);
  }
  auto at = clock.value_or(ms());
  check(got <= at && at < target.cutoff &&
        tradeGrant(p, series, at) == delegation);
  if (SCOPE == "forward")
    check(g == load(p.source / "selection-grant.json"));
  if (n > before)
    atomicJson(current, packet, true);
  return {{"scope", SCOPE},
          {"slot", slot},
          {"sequence", n},
          {"validated", packet.at("funds").size()},
          {"version", packet.at("version")},
          {"replay", n <= before}};
}
string receiveQuotes() {
  check(!isatty(STDIN_FILENO));
  string bytes;
  array<char, 16384> buf{};
  auto limit = steady_clock::now() + 2s;
  while (steady_clock::now() < limit && bytes.size() <= 1024 * 1024) {
    pollfd src{STDIN_FILENO, POLLIN, 0};
    int wait = poll(&src, 1, 50);
    if (wait < 0 && errno == EINTR)
      continue;
    check(wait >= 0);
    if (!wait)
      continue;
    auto n = read(STDIN_FILENO, buf.data(), buf.size());
    if (n < 0 && errno == EINTR)
      continue;
    check(n >= 0);
    if (!n) {
      check(!bytes.empty());
      return bytes;
    }
    bytes.append(buf.data(), size_t(n));
  }
  throw runtime_error("invalid quote intake");
}
} // namespace c5
