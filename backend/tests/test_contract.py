"""Self-tests for the independent JSON oracle. No external data or services."""
from copy import deepcopy
import unittest
from public_contract import Violation,board,chart,decode,detail

TODAY="2024-12-24"
YESTERDAY="2024-12-23"


def snapshot():
    row=dict(code="160001",name="合成LOF",category="LOF",price=1.031,price_date=TODAY,
             price_time=TODAY+"T07:00:00Z",trade_date=TODAY,nav=1,nav_date=YESTERDAY,
             latest_nav=1,latest_nav_date=YESTERDAY,premium_rate=3.1,is_stale=False,
             is_suspended=None,suspension_status="unknown",status_unknown=True,
             can_purchase=None,amount=200,volume=2,batch_id="one")
    meta=dict(page=1,size=600,total=1,total_pages=1,data_type="closing",realtime_available=False,
              generated_at=TODAY+"T15:05:30+08:00",source_time=TODAY+"T15:05:00+08:00",
              latest_trading_date=TODAY)
    return dict(code=0,meta=meta,data=[row])


class Oracle(unittest.TestCase):
    def test_old_client_success(self):
        packet=snapshot()
        snap=board(packet,"lof")
        self.assertEqual(snap["current"],{"160001"})
        old_detail=dict(code=0,data=dict(packet["data"][0],meta=packet["meta"]))
        self.assertEqual(detail(old_detail,"160001",snap)["premium_rate"],3.1)
        old_detail["data"].update(price=1.021,premium_rate=2.1)
        with self.assertRaises(Violation):
            detail(old_detail,"160001",snap)

    def test_ambiguous_response_denied(self):
        for body in ("<html/>","[]x",'{"code":0,"code":4}','{"code":NaN}','{"code":Infinity}'):
            with self.subTest(body=body):
                with self.assertRaises(Violation):
                    decode(body)
        for patch in (dict(code=False),dict(code="0"),dict(data=[]),dict(data=None),dict(meta=None)):
            with self.assertRaises(Violation):
                board(dict(snapshot(),**patch),"lof")

    def test_unusable_row_errors(self):
        for patch in (dict(price=0),dict(price=-1),dict(price=True),dict(price="1"),dict(price=None),
                      dict(amount=-1),dict(code="１６０００１"),dict(name=" "),dict(nav_date="2024-12-25"),
                      dict(price_time=TODAY+"T15:00:00"),dict(price_time=YESTERDAY+"T15:00:00+08:00"),
                      dict(status_unknown=False),dict(can_purchase=True,purchase_status="suspended"),
                      dict(price=1,premium_rate=0.0001),dict(premium_rate=3.1051),dict(premium_rate=-3.1)):
            with self.subTest(patch=patch):
                packet=snapshot()
                packet["data"][0].update(patch)
                with self.assertRaises(Violation):
                    board(packet,"lof")

    def test_confirmed_zero_and_reference_isolation(self):
        packet=snapshot()
        row=packet["data"][0]
        row.update(price=1,premium_rate=0)
        self.assertEqual(board(packet,"lof")["current"],{"160001"})
        row.update(price_date=YESTERDAY,price_time=None,is_stale=True,premium_rate=None,
                   latest_nav_date=TODAY,latest_nav=1.1)
        self.assertFalse(board(packet,"lof")["current"])
        row["profit_premium_rate"]=0
        with self.assertRaises(Violation):
            board(packet,"lof")

    def test_version_loss(self):
        packet=snapshot()
        prev=board(packet,"lof")
        for patch in (dict(latest_trading_date=YESTERDAY),dict(size=100),dict(total_pages=2),
                      dict(total=0),dict(source_time=None),dict(realtime_available=True),
                      dict(source_time=TODAY+"T15:03:00+08:00"),
                      dict(generated_at=TODAY+"T15:05:29+08:00")):
            with self.subTest(patch=patch):
                next_doc=deepcopy(packet)
                next_doc["meta"].update(patch)
                with self.assertRaises(Violation):
                    board(next_doc,"lof",prev)
        packet["data"].append(dict(packet["data"][0]))
        packet["meta"]["total"]=2
        with self.assertRaises(Violation):
            board(packet,"lof")

    def test_chart_ascending_and_no_future_nav(self):
        first=dict(date=YESTERDAY,price=1,nav=1,nav_date=YESTERDAY,premium_rate=0)
        second=dict(first,date=TODAY)
        self.assertEqual(len(chart(dict(code=0,data=[first,second]),2)),2)
        for points in ([second,first],[first,first],[dict(first,nav_date=TODAY)]):
            with self.assertRaises(Violation):
                chart(dict(code=0,data=points),2)


if __name__=="__main__":
    unittest.main(verbosity=2)
