"""Optional offline comparison of one authorized raw response with one normalized file."""
import argparse
import json
import re
import socket
from importlib import metadata
from pathlib import Path
from unittest.mock import patch

from panel import check, sha


def material(symbol, folder):
    check(re.fullmatch(r"(?:sh|sz)[0-9]{6}", symbol), "invalid symbol")
    raw = (folder / "source").read_bytes()
    note = json.loads((folder / "version.json").read_bytes())
    url = "https://finance.sina.com.cn/realstock/company/" + symbol + "/hisdata_klc2/klc_kl.js"
    check(note["url"] == url and sha(raw) == note["hash"], "source or identity mismatch")
    local = (folder / "data.csv").read_bytes()
    if "normalized_sha256" in note:
        check(note["normalized_sha256"] == sha(local), "local CSV has changed")
    return url, raw, local.replace(b"\r\n", b"\n")


def compare(symbol, folder):
    url, raw, expected = material(symbol, folder)
    check(metadata.version("akshare") == "1.18.56", "review the adapter version before changing it")
    import akshare
    import requests

    def deny(*args, **kwargs):
        raise RuntimeError("offline comparison only")

    def stored(requested, **kwargs):
        check(requested == url and not kwargs, "unexpected adapter request")
        response = requests.Response()
        response.status_code = 200
        response._content = raw
        response.encoding = "utf-8"
        return response

    # The Windows event loop uses loopback for its internal socket pair.
    native = socket.socket.connect
    def local_pair(sock, addr):
        if isinstance(addr, tuple) and addr[0] in ("127.0.0.1", "::1"):
            return native(sock, addr)
        return deny()

    with patch.object(requests, "get", stored), patch.object(requests.Session, "request", deny), \
            patch.object(socket.socket, "connect", local_pair):
        table = akshare.fund_etf_hist_sina(symbol)
    result = table.to_csv(index=False, lineterminator="\n").encode("utf8")
    check(result == expected, "normalized CSV differs from upstream adapter output")
    return sha(result)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("symbol")
    p.add_argument("folder", type=Path)
    args = p.parse_args()
    print(compare(args.symbol, args.folder))
