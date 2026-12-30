"""Synthetic boundary checks. No external membership or later prices."""
from cohort import rank, split


def fund(code, board, unit, reason=""):
    return dict(code=code, board=board, date="2020-09-30", scope="listed_shares", unit="shares",
                shares="100000", nav=unit, reason=reason)


fixtures = [
    fund("100002", "ETF", "1.0001"), fund("100001", "ETF", "1.0001"),
    fund("100003", "ETF", "1.0000", "recovered"), fund("100004", "ETF", "", "missing"),
    fund("100005", "ETF", "1.2345", "money"), fund("100006", "ETF", "0.9999"),
    fund("100013", "LOF", "0.9000"), fund("100012", "LOF", "2"), fund("100011", "LOF", "1.5")
]
ranked = rank(fixtures, "2020-09-30")
assert [r["code"] for r in ranked[:4]] == ["100001", "100002", "100003", "100006"]
assert [r["size_rank"] for r in ranked] == [1, 2, 3, 4, None, None, 1, 2, 3]
r, u, unknown, previous = split(ranked, ["100002", "100012"], [["100013"]], 1)
assert r == ["100003", "100006", "100011", "100013"]
assert u == ["100003", "100006", "100011"]
assert unknown == {"100004", "100005"} and previous == {"100002"}
for edit in (dict(date="2020-09-29"), dict(nav="0"), dict(code="100002"),
             dict(unit="lots"), dict(scope="all_classes"), dict(shares="1.5")):
    try:
        rank(fixtures[:-1] + [dict(fixtures[-1], **edit)], "2020-09-30")
    except ValueError:
        continue
    raise AssertionError("invalid census accepted")
print("decimal ranking, tie break, board reset, exclusions, mixed date and unit cases passed")
