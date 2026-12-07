"""Light counters: fixed keys and fixed buckets, no history and no payloads.

Shown under ``gateway.metrics`` in ``GET /api/state`` (HTTP only, never
pushed to browsers). Every value is a number; nothing names a device, a
command, a client or a request.
"""

from collections import Counter

# Reply-time buckets, upper bounds in milliseconds; the last catches the rest.
LATENCY_BUCKETS_MS = (50, 100, 200, 500, 1000, 2000, 5000)
# Hub commands are grouped into these few kinds; anything else is "other".
_COMMAND_KINDS = {
    "harmony.engine?holdaction": "holdaction",
    "harmony.engine?startactivity": "startactivity",
    "connect.statedigest?get": "statedigest",
}


def command_kind(cmd: str) -> str:
    return _COMMAND_KINDS.get(cmd, "other")


class Latency:
    __slots__ = ("count", "total_ms", "max_ms", "buckets")

    def __init__(self) -> None:
        self.count = 0
        self.total_ms = 0.0
        self.max_ms = 0.0
        self.buckets = [0] * (len(LATENCY_BUCKETS_MS) + 1)

    def add(self, ms: float) -> None:
        self.count += 1
        self.total_ms += ms
        self.max_ms = max(self.max_ms, ms)
        for index, bound in enumerate(LATENCY_BUCKETS_MS):
            if ms <= bound:
                self.buckets[index] += 1
                return
        self.buckets[-1] += 1

    def as_dict(self) -> dict:
        labels = [f"le{bound}" for bound in LATENCY_BUCKETS_MS] + ["over"]
        return {
            "count": self.count,
            "avgMs": round(self.total_ms / self.count, 1) if self.count else None,
            "maxMs": round(self.max_ms, 1),
            "buckets": dict(zip(labels, self.buckets)),
        }


class Metrics:
    def __init__(self) -> None:
        self.counters: Counter[str] = Counter()
        self.latency: dict[str, Latency] = {}
        self.queue_depth_max = 0

    def count(self, name: str, amount: int = 1) -> None:
        self.counters[name] += amount

    def reply_time(self, cmd: str, ms: float) -> None:
        kind = command_kind(cmd)
        if kind not in self.latency:
            self.latency[kind] = Latency()
        self.latency[kind].add(ms)

    def queue_depth(self, depth: int) -> None:
        self.queue_depth_max = max(self.queue_depth_max, depth)

    def snapshot(self, **gauges: int) -> dict:
        return {
            "counters": dict(sorted(self.counters.items())),
            "gauges": {**gauges, "queueDepthMax": self.queue_depth_max},
            "replyTimes": {kind: latency.as_dict() for kind, latency in sorted(self.latency.items())},
        }
