#!/usr/bin/env bash
set -euo pipefail
test $# = 1
program=$(realpath "$1")
ulimit -c 0
run() { timeout 8 env -i "$program" --stdin; }
row() {
  printf '{"code":"%s","name":"LOCAL_ONLY_MARKER","market":"SH","category":"%s","fund_type":"index","trade_date":"2020-01-02","price":1.0,"nav":1,"close":1.0,"premium_rate":0,"nav_date":"2020-01-02","can_purchase":null,"is_suspended":false,"purchase_status":null,"purchase_fee_rate":0.001,"redemption_fee_rate":0.001,"amount":11,"turnover_rate":1,"change_pct":1}' "$1" "$2"
}
board() {
  printf '{"code":0,"message":"success","data":[%s],"meta":{"page":1,"size":3000,"total":%s,"total_pages":1,"data_type":"closing","data_timestamp":"2020-01-02T09:00:00Z","latest_trading_date":"2020-01-02","realtime_available":false}}' "$1" "${2:-1}"
}
etf=$(row 991811 ETF)
lof=$(row 991812 LOF)
a=$(board "$etf")
b=$(board "$lof")
reject(){
  if report=$(printf '%s' "$1" | run 2>&1); then echo 'Unexpected acceptance' >&2; exit 1; fi
  [[ $report == *'"status":"rejected"'* ]]
  [[ $report != *LOCAL_ONLY_MARKER* && $report != *991811* && $report != *991812* ]]
}
reject '<html>LOCAL_ONLY_MARKER</html>'
reject "$a"
reject "$a $b LOCAL_ONLY_MARKER"
reject "$(board "$etf" 2) $b"
reject "$(board "$etf,$etf" 2) $b"
reject "$(board '' 0) $b"
result=$(printf '%s\n%s' "$a" "$b" | run 2>&1)
[[ $result == *'"status":"projection_only"'* ]]
[[ $result != *LOCAL_ONLY_MARKER* && $result != *991811* && $result != *991812* ]]
wrapped=$(printf '{"etf":%s,"lof":%s}' "$a" "$b" | run 2>&1)
[[ "$result" == "$wrapped" ]]
different(){
  local code=0 report
  report=$(printf '%s\n%s' "$a" "$1" | run 2>&1) || code=$?
  [[ $code == 3 && $report == *"\"status\":\"$2\""* ]]
  [[ $report != *LOCAL_ONLY_MARKER* && $report != *991811* && $report != *991812* ]]
}
different "${b/09:00:00/10:00:00}" batch_drift
different "${b/\"premium_rate\":0/\"premium_rate\":5}" differences
echo 'Public shadow: synthetic inputs and aggregate-only output passed'
