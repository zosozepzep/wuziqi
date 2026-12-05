"""Line-protocol subprocess client. Drains both pipes and enforces deadlines."""
from collections import deque
from pathlib import Path
import os
import queue
import subprocess
import threading
import time


class EngineError(Exception):
    def __init__(self, reason, detail):
        super().__init__(detail)
        self.reason = reason


def parse_stats(line):
    result = {}
    for field in line.split()[1:]:
        if "=" in field:
            key, value = field.split("=", 1)
            try:
                value = int(value)
            except ValueError:
                pass
            result[key] = value
    return result


class Engine:
    def __init__(self, command, cwd, timeout_ms=2000, shutdown_command="quit"):
        self.timeout_ms = timeout_ms
        self.shutdown_command = shutdown_command
        self.lines = queue.Queue(maxsize=64)
        self.logs = deque(maxlen=10000)
        self.closed = threading.Event()
        self.stats_supported = False
        self.peak_rss_bytes = 0
        flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        try:
            self.process = subprocess.Popen(command, cwd=cwd, stdin=subprocess.PIPE,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                encoding="utf-8", errors="replace", bufsize=1, creationflags=flags)
        except OSError as exc:
            raise EngineError("startup_error", str(exc)) from exc
        self.readers = [threading.Thread(target=self._read, args=(self.process.stdout, False), daemon=True),
                        threading.Thread(target=self._read, args=(self.process.stderr, True), daemon=True)]
        for reader in self.readers:
            reader.start()

    def _read(self, stream, diagnostic):
        try:
            while not self.closed.is_set():
                line = stream.readline(4097)
                if not line:
                    break
                if len(line) > 4096:
                    if diagnostic:
                        self.logs.append(line[:4096])
                        continue
                    self._enqueue(EngineError("protocol_error", "output line exceeds 4096 characters"))
                    break
                if diagnostic:
                    self.logs.append(line.rstrip())
                else:
                    self._enqueue(line.rstrip("\r\n"))
        except (ValueError, OSError):
            pass
        finally:
            if not diagnostic:
                self._enqueue(None)

    def _enqueue(self, value):
        while not self.closed.is_set():
            try:
                self.lines.put(value, timeout=0.1)
                return
            except queue.Full:
                continue

    def send(self, command):
        try:
            self.process.stdin.write(command + "\n")
            self.process.stdin.flush()
        except (BrokenPipeError, OSError, ValueError) as exc:
            raise EngineError("crash", "engine stdin is closed") from exc

    def receive(self, timeout_ms=None):
        timeout = self.timeout_ms if timeout_ms is None else timeout_ms
        try:
            response = self.lines.get(timeout=max(0.001, timeout / 1000))
        except queue.Empty as exc:
            raise EngineError("timeout", f"no response within {timeout:g} ms") from exc
        if isinstance(response, EngineError):
            raise response
        if response is None:
            raise EngineError("crash", "engine exited before replying")
        self._observe_memory()
        return response

    def request(self, command, timeout_ms=None):
        started = time.perf_counter()
        self.send(command)
        timeout = self.timeout_ms if timeout_ms is None else timeout_ms
        response = self.receive(timeout - (time.perf_counter() - started) * 1000)
        elapsed = (time.perf_counter() - started) * 1000
        return response, elapsed

    def _observe_memory(self):
        try:
            if os.name == "nt":
                import ctypes
                from ctypes import wintypes
                class Counters(ctypes.Structure):
                    _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD),
                                ("peak_working_set", ctypes.c_size_t), ("working_set", ctypes.c_size_t),
                                ("peak_paged", ctypes.c_size_t), ("paged", ctypes.c_size_t),
                                ("peak_nonpaged", ctypes.c_size_t), ("nonpaged", ctypes.c_size_t),
                                ("pagefile", ctypes.c_size_t), ("peak_pagefile", ctypes.c_size_t)]
                counters = Counters()
                counters.cb = ctypes.sizeof(counters)
                api = ctypes.WinDLL("psapi").GetProcessMemoryInfo
                api.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD]
                api.restype = wintypes.BOOL
                if api(wintypes.HANDLE(int(self.process._handle)), ctypes.byref(counters), counters.cb):
                    self.peak_rss_bytes = max(self.peak_rss_bytes, counters.peak_working_set)
            else:
                path = Path(f"/proc/{self.process.pid}/status")
                if path.exists():
                    for line in path.read_text().splitlines():
                        if line.startswith("VmHWM:"):
                            self.peak_rss_bytes = max(self.peak_rss_bytes, int(line.split()[1]) * 1024)
        except (OSError, ValueError, AttributeError):
            pass  # Optional measurement; unavailable on some platforms.

    def detect(self):
        response, _ = self.request("info")
        self.stats_supported = response.startswith("INFO ") and "stats=1" in response.split()
        return response

    def stats(self):
        if not self.stats_supported:
            return {}
        response, _ = self.request("stats")
        if not response.startswith("STATS "):
            raise EngineError("protocol_error", "expected STATS response")
        return parse_stats(response)

    def close(self):
        if self.process.poll() is None:
            try:
                self.send(self.shutdown_command)
                self.process.wait(timeout=0.2)
            except (EngineError, subprocess.TimeoutExpired):
                self.process.kill()
                self.process.wait(timeout=2)
        for reader in self.readers:
            reader.join(timeout=0.5)
        self.closed.set()
        for reader in self.readers:
            reader.join(timeout=0.2)
        for stream in (self.process.stdin, self.process.stdout, self.process.stderr):
            try:
                stream.close()
            except OSError:
                pass  # Windows may flush a pipe whose peer crashed.
