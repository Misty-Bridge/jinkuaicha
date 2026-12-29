"""Local acceptance fixtures. No inherited database, Redis or provider configuration."""
from __future__ import annotations

import contextlib
import json
import os
from pathlib import Path
import pwd
import shutil
import socket
import subprocess
import tempfile
import time


ROOT = Path(__file__).resolve().parents[1]
PORT = 25436


class Sandbox:
    """A fresh Unix socket only cluster. Nothing runs against an existing DSN."""

    def __init__(self):
        self.pg = Path(os.environ.get("JKC_PG14", "/usr/lib/postgresql/14/bin"))
        self.redis = Path(os.environ.get("JKC_REDIS_BIN", "/usr/bin")) / "redis-server"
        self.cli = shutil.which("psql")
        self.redis_proc = None
        self.postgres_proc = None
        self.paths = tempfile.TemporaryDirectory(prefix="jkc-qa-", dir="/tmp")
        self.home = Path(self.paths.name)
        self.data = self.home / "pg"
        self.socket = self.home / "redis.sock"
        self.run_as = {}
        if os.geteuid() == 0:
            # The test DB and server run without root, even on a root-based CI runner.
            account = pwd.getpwnam("nobody")
            self.run_as = dict(user=account.pw_uid, group=account.pw_gid, extra_groups=[])
            os.chown(self.home, account.pw_uid, account.pw_gid)
        self.env = {
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
            "LD_LIBRARY_PATH": os.environ.get("LD_LIBRARY_PATH", ""),
            "LANG": "C.UTF-8", "LC_ALL": "C.UTF-8", "TZ": "Asia/Shanghai",
            "HOME": str(self.home), "PGHOST": str(self.home), "PGUSER": "qa_owner",
            "PGDATABASE": "postgres", "PGPORT": str(PORT), "PGCONNECT_TIMEOUT": "3",
            "PGOPTIONS": "-c statement_timeout=12000 -c lock_timeout=3000",
            "PGPASSFILE": "/dev/null", "NO_PROXY": "127.0.0.1,localhost",
        }

    def __enter__(self):
        try:
            if not self.cli:
                raise RuntimeError("psql is required")
            self.run([self.pg / "initdb", "-D", self.data, "--locale=C", "-E", "UTF8",
                      "-U", "qa_owner", "--auth-local=trust", "--auth-host=reject"])
            self.start_pg()
            self.start_redis()
            return self
        except BaseException:
            self.__exit__(None, None, None)
            raise

    def run(self, args, *, text=None, env=None, check=True, timeout=30):
        result = subprocess.run(args, cwd=self.home, input=text, capture_output=True,
                                text=True, timeout=timeout, env=env or self.env, **self.run_as)
        if check and result.returncode:
            detail = result.stderr.splitlines()[:2]
            raise RuntimeError(f"{Path(args[0]).name} exited {result.returncode}: {detail}")
        return result

    def child(self, args, log, env=None):
        with (self.home / log).open("ab") as out:
            return subprocess.Popen(args, cwd=self.home, stdin=subprocess.DEVNULL,
                                    stdout=out, stderr=subprocess.STDOUT,
                                    env=env or self.env, **self.run_as)

    def start_pg(self):
        if self.postgres_proc is not None:
            raise RuntimeError("PG already started")
        self.postgres_proc = self.child([
            self.pg / "postgres", "-D", self.data, "-k", self.home, "-h", "",
            "-p", str(PORT), "-c", "max_connections=32", "-c", "shared_buffers=16MB",
            "-c", "unix_socket_permissions=0700", "-c", "timezone=Asia/Shanghai",
            "-c", "log_min_messages=warning", "-c", "jit=off",
        ], "pg.log")
        self.ready(self.postgres_proc, lambda: self.sql("SELECT 1") == "1", "pg.log")
        if self.sql("SHOW listen_addresses") or self.sql("SHOW fsync") != "on":
            raise RuntimeError("unexpected PG server settings")

    def start_redis(self):
        if self.redis_proc is not None:
            raise RuntimeError("Redis already started")
        env = dict(self.env)
        if "JKC_REDIS_LIB" in os.environ:
            env["LD_LIBRARY_PATH"] = os.environ["JKC_REDIS_LIB"]
        self.redis_proc = self.child([
            self.redis, "--port", "0", "--unixsocket", self.socket, "--unixsocketperm", "700",
            "--bind", "127.0.0.1", "--dir", self.home, "--appendonly", "no", "--save", "",
            "--loglevel", "warning", "--daemonize", "no",
        ], "redis.log", env)
        self.ready(self.redis_proc, lambda: self.redis_line("PING") == "+PONG", "redis.log")

    def ready(self, child, probe, log):
        end = time.monotonic() + 15
        while time.monotonic() < end:
            if child.poll() is not None:
                tail = (self.home / log).read_text(errors="replace").splitlines()[-2:]
                raise RuntimeError(f"private service failed: {tail}")
            with contextlib.suppress(RuntimeError, OSError, subprocess.TimeoutExpired):
                if probe():
                    return
            time.sleep(.05)
        raise TimeoutError(f"private service not ready: {log}")

    def redis_line(self, command):
        with socket.socket(socket.AF_UNIX) as conn:
            conn.settimeout(2)
            conn.connect(str(self.socket))
            conn.sendall(command.encode("ascii")+b"\r\n")
            return conn.recv(4096).decode().rstrip()

    def sql(self, statement, db="postgres", *, user="qa_owner"):
        return self.run([self.cli, "-X", "-qAt", "-v", "ON_ERROR_STOP=1",
                         "-d", db, "-U", user], text=statement).stdout.strip()

    def scalar(self, statement):
        return json.loads(self.sql(statement))

    def schema(self, *files, db="postgres"):
        for name in files:
            self.sql((ROOT / name).read_text(encoding="utf8"), db)

    def dsn(self, role="qa_worker", db="postgres"):
        return f"host={self.home} port={PORT} user={role} dbname={db} connect_timeout=3"

    def runtime(self, role="qa_worker", db="postgres"):
        return {**self.env, "PGUSER": role, "PGDATABASE": db,
                "JKC_DATABASE_URL": self.dsn(role, db)}

    @staticmethod
    def stop(process):
        if process is not None and process.poll() is None:
            process.terminate()
            try:
                process.wait(8)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(5)

    def stop_pg(self):
        self.stop(self.postgres_proc)
        self.postgres_proc = None

    def stop_redis(self):
        self.stop(self.redis_proc)
        self.redis_proc = None

    def __exit__(self, *exc):
        try:
            self.stop_redis()
        finally:
            try:
                self.stop_pg()
            finally:
                self.paths.cleanup()

