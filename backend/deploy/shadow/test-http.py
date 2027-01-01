#!/usr/bin/env python3
"""Protocol failures are simulated entirely in memory. No server is opened."""
from pathlib import Path
import http.client
import json
import sys
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import probe


ORIGIN = 'https://www.example.invalid'
ROUTE = '/api/v1/funds?filter_mode=lof&size=3'
SENTINEL = 'private-fixture-do-not-emit'


class FakeConnection:
    def __init__(self, body, status, changes, error):
        self.status = status
        self.body = body
        self.headers = {'Content-Type': 'Application/JSON; charset=utf-8',
                        'Content-Length': str(len(body)), 'Access-Control-Allow-Origin': ORIGIN}
        self.headers.update(changes)
        self.error = error
        self.read_attempts = self.requests = 0
        self.closed = False

    def request(self, method, path, headers):
        self.requests += 1
        assert method == 'GET' and path == ROUTE
        assert headers == {'Accept':'application/json','Connection':'close','Origin':ORIGIN}

    def getresponse(self):
        if self.error:
            raise self.error
        return self

    def getheader(self, key, fallback=None):
        return self.headers.get(key, fallback)

    def read(self, limit):
        self.read_attempts += 1
        assert limit == probe.MAX_BYTES+1
        return self.body[:limit]

    def close(self):
        self.closed = True


checks = 0


def check(expected, *, body=b'{"code":0}', status=200, headers=None, error=None, read=True):
    global checks
    fake = FakeConnection(body, status, headers or {}, error)
    result = {}
    got = None
    with patch.object(http.client, 'HTTPConnection', return_value=fake):
        try:
            probe.read(ROUTE, origin=ORIGIN, measure=result)
        except probe.Blocked as failure:
            got = str(failure)
    assert fake.requests == 1 and fake.closed and fake.read_attempts == int(read)
    assert got == expected, (expected,got)
    assert 'ms' in result and result['ms'] >= 0
    if not error:
        assert result['http'] == status and type(result['json_mime']) == bool
    assert set(result) <= {'http','ms','json_mime','cookie','announced_bytes','received_bytes','cors','success_code'}
    assert SENTINEL not in json.dumps(result)
    checks += 1


check(None)
check(None, headers={'Content-Length':None})
check('http_status', status=503, headers={'Content-Type':'text/html'}, read=False)
check('unexpected_cookie', headers={'Set-Cookie':SENTINEL}, read=False)
check('content_type', headers={'Content-Type':'text/plain'}, read=False)
check('cors', headers={'Access-Control-Allow-Origin':'*'}, read=False)
for invalid in ('-1','1.2',' 5','10,10',SENTINEL):
    check('invalid_length',headers={'Content-Length':invalid},read=False)
check('announced_size', headers={'Content-Length':'0'}, read=False)
check('announced_size', headers={'Content-Length':str(probe.MAX_BYTES+1)}, read=False)
check('response_size', body=b'x'*(probe.MAX_BYTES+2), headers={'Content-Length':None})
check('response_size', body=b'', headers={'Content-Length':None})
check('incomplete_body', headers={'Content-Length':'11'})
check('json_encoding', body=SENTINEL.encode())
check('json_encoding', body=b'\xff')
check('response_keys', body=b'{"code":1,"code":0}')
check('response_number', body=b'{"code":0,"value":NaN}')
check('response_shape', body=b'[]')
for invalid in (b'{}',b'{"code":false}', b'{"code":1}',b'{"code":0.0}'):
    check('semantic_code', body=invalid)
check('http_timeout',error=TimeoutError(SENTINEL),read=False)
check('incomplete_body',error=http.client.IncompleteRead(SENTINEL.encode()),read=False)
check('http_transport',error=OSError(SENTINEL),read=False)
print(f'PASS {checks} in-memory protocol checks')

# An OS pressure failure after receiving a complete response should preserve its
# transport receipt without claiming the whole endpoint assertion was evaluated.
class Child:
    pid = 1

    @staticmethod
    def poll():
        return None


def stop_after_response():
    stop_after_response.count += 1
    if stop_after_response.count > 1:
        raise probe.Blocked('pressure_total')


stop_after_response.count = 0
events = []
with patch.object(probe.socket, 'create_connection'), \
     patch.object(probe, '_point', return_value={'at':'t','uptime_us':1,'usage':{},'cgroup':{},'process':{}}), \
     patch.object(probe.http.client, 'HTTPConnection',
                  return_value=FakeConnection(b'{"status":"alive"}', 200, {}, None)) as client:
    client.return_value.request = lambda method, path, headers: None
    try:
        probe.exercise(Child(), stop_after_response, {}, [], trace=events.append)
        raise AssertionError('expected pressure rejection')
    except probe.Blocked as err:
        assert str(err) == 'pressure_total'
assert len(events) == 2
failure = events[1]['failed_request']
assert failure['stage'] == 'live' and failure['checkpoint'] == 'limits'
assert failure['http'] == 200 and failure['received_bytes'] == failure['announced_bytes']
assert failure['json_mime'] and failure['gate'] == 'pressure_total'
assert 'alive' not in str(events) and SENTINEL not in str(events) and '/healthz' not in str(events)
print('PASS post-read closure with redacted status, length and limit reason')
