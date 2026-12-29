"""Read only the first bounded event from a loopback market feed."""
from __future__ import annotations
from contextlib import closing,contextmanager
import http.client
import unittest
from fixtures import TUE
from release_fixture import CLOSE_BATCH
from market_http import HOST,ROOT,ORIGINS,accepted_close,local_market
from public_contract import decode,instant


@contextmanager
def stream(api):
    with closing(http.client.HTTPConnection(HOST,api.port,timeout=8)) as connection:
        connection.request("GET","/api/v1/stream",headers={"Origin":ORIGINS[0],"Accept":"text/event-stream"})
        with closing(connection.getresponse()) as reply:
            yield reply


def first(reply):
    if reply.status!=200 or not reply.getheader("Content-Type","").startswith("text/event-stream"):
        raise AssertionError(f"expected SSE, status={reply.status}")
    if "no-store" not in reply.getheader("Cache-Control",""):
        raise AssertionError("live feed must not be cached")
    if reply.readline(256).strip()!=b"retry: 15000":
        raise AssertionError("expected bounded reconnect")
    raw=reply.readline(2_000_000)
    if not raw.startswith(b"data: ") or reply.readline(16).strip():
        raise AssertionError("malformed first event")
    return decode(raw[6:])


class EventStream(unittest.TestCase):
    def test_idle_feed_and_reserved_capacity(self):
        with local_market() as api:
            with stream(api) as idle:
                event=first(idle)
                self.assertEqual(event["type"],"heartbeat")
                self.assertEqual(event["latest_trading_date"],TUE)
                self.assertNotIn("changes",event)
                with stream(api) as busy:
                    self.assertEqual(busy.status,503)
                    self.assertEqual(busy.getheader("Retry-After"),"15")
                self.assertEqual(api.request(ROOT+"/160001").status,200)

    def test_quote_timestamps_not_connection_time(self):
        with local_market() as api:
            accepted_close(api.box)
            with stream(api) as sub:
                event=first(sub)
                self.assertEqual(event["type"],"realtime")
                self.assertEqual(event["latest_trading_date"],TUE)
                self.assertEqual(str(instant(event["source_time"]).date()),TUE)
                changes={item["code"]:item["fields"] for item in event["changes"]}
                self.assertIn("160009",changes)
                self.assertNotIn("160012",changes)
                self.assertEqual(len(changes),len(event["changes"]))
                for row in changes.values():
                    self.assertEqual(row["batch_id"],CLOSE_BATCH)
                    self.assertEqual(row["price_date"],TUE)
                    self.assertEqual(str(instant(row["price_time"]).date()),TUE)
                    self.assertGreater(row["volume"],0)
                    self.assertGreater(row["realtime_price"],0)


if __name__=="__main__":
    unittest.main(verbosity=2)
