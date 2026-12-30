"""Explicitly authorized disconnected-board relay/readback check, not field proof."""
import argparse
import json
import time
import urllib.error
import urllib.request


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="solstice.local")
    parser.add_argument("--expected-version", required=True)
    parser.add_argument("--disconnected-outputs-confirmed", action="store_true", required=True)
    args = parser.parse_args()
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def api(path, payload=None):
        request = urllib.request.Request("http://" + args.host + path,
            data=None if payload is None else json.dumps(payload).encode(),
            headers={"Content-Type": "application/json"})
        try:
            with opener.open(request, timeout=10) as response:
                return json.load(response)
        except urllib.error.HTTPError as error:
            raise RuntimeError(str(error.code) + ": " + error.read().decode()) from error

    def command(channel, mode):
        result = api("/api/v1/commands", {
            "target": "relay", "operation": "mode", "value": mode, "channel": str(channel),
            "request_id": "bench-" + str(time.time_ns()),
        })
        if not all(result.get(key) for key in ("accepted", "acknowledged", "readback_matched")):
            raise RuntimeError(str(result))

    initial = api("/api/v1/snapshot")
    if initial["version"] != args.expected_version:
        raise RuntimeError("Installed version does not match the requested bench candidate")
    modes = {row["channel"]: row["mode"] for row in initial["local_io"]["outputs"]}
    for channel in range(1, 9):
        try:
            for mode in ("on", "off"):
                command(channel, mode)
                expected = mode == "on"
                # Output latch commands are immediate; pin snapshots are sampled
                # by serviceLocalIo. Require convergence within a bounded deadline.
                deadline = time.monotonic() + 5
                while True:
                    time.sleep(0.25)
                    row = api("/api/v1/snapshot")["local_io"]["outputs"][channel - 1]
                    matched = (row["mode"] == mode and row["latch_known"] and row["pin_known"]
                        and row["latch_high"] == expected and row["pin_high"] == expected)
                    if matched or time.monotonic() >= deadline:
                        break
                if not matched:
                    raise RuntimeError("Output mismatch: " + json.dumps(row))
        finally:
            command(channel, "off")
            command(channel, modes[channel])
        print("RO" + str(channel) + ": ON/OFF latch and pin readback matched; restored " + modes[channel], flush=True)
    final = api("/api/v1/snapshot")
    print(json.dumps({"outputs": final["local_io"]["outputs"], "ats": final["ats"]}), flush=True)


if __name__ == "__main__":
    main()
