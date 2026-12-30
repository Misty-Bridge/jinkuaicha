"""Synthetic, inclusive one-basis-point test and quarantine cases."""
from event_check import check_events

pin = "b" * 64
doc = dict(code="000001", body_code="000001", title_ok="1", version=pin)
def nav(day, value, action, pct="0"):
    return dict(code=doc["code"], date="2021-03-" + day, nav=value, event=action, return_pct=pct)
def event(day, action="split", factor="2", cash="0"):
    return dict(code=doc["code"], date="2021-03-" + day, action=action,
                source_version=pin, split=factor, cash=cash)

events = [event("01"), event("02"), event("03", "dividend", "1", ".01"), event("04"), event("06")]
series = [nav("01", "1", "split"), nav("02", ".5", "split"), nav("03", ".49", "dividend", "-.01"),
          nav("04", ".49", "none"), nav("05", ".5", "unknown")]
rows = list(check_events(series, events, [doc]))
assert [x[-1] for x in rows] == ["no_prior_or_return", "consistent", "consistent",
                                "event_type_conflict", "event_source_missing", "no_nav"]
assert rows[1][4:6] == (5000, 0) and rows[2][5] == 1 and rows[3][4:6] == (0, 10000)
assert list(check_events(series[:1]+[nav("02", ".5001", "split")], events, [doc]))[1][-1] == "factor_conflict"
assert all(x[-1] == "identity_conflict" for x in check_events(series, events, [dict(doc, body_code="000002")]))
for bad in (events*2, [dict(events[0], split="0")], [dict(events[1], source_version="a"*64)]):
    try:
        list(check_events(series, bad, [doc]))
    except ValueError:
        continue
    raise AssertionError("bad evidence accepted")
print("action identity, factor, one bp, omitted date, history and split-without-adjustment checks passed")
