"""Izvoz dejanskih casov vzorcev in osnovne meritve digitalnih signalov."""

import csv
import statistics
import zipfile


def edges(timestamps, values, channel):
    result = []
    previous = None
    for timestamp, value in zip(timestamps, values):
        state = (value >> channel) & 1
        if state != previous:
            result.append((timestamp, state))
            previous = state
    return result


def analyze(timestamps, values, channels, names):
    result = []
    for channel, name in zip(channels, names):
        transitions = edges(timestamps, values, channel)
        # Prva in zadnja faza sta lahko odrezani z zacetkom/koncem zajema.
        phases = [(state, end - start) for (start, state), (end, _)
                  in zip(transitions[1:], transitions[2:])]
        rising = [t for t, state in transitions[1:] if state == 1]
        periods = [b - a for a, b in zip(rising, rising[1:])]
        periodic = len(periods) >= 2 and max(periods) - min(periods) <= 0.1 * statistics.median(periods)
        high = [width for state, width in phases if state]
        low = [width for state, width in phases if not state]
        result.append({
            "name": name, "initial": transitions[0][1], "final": transitions[-1][1],
            "edge_count": len(transitions) - 1,
            "high_us": high,
            "low_us": low,
            "period_us": periods,
            "frequency_hz": 1_000_000 / statistics.median(periods) if periodic else None,
            "duty_percent": 100 * statistics.median(high) / statistics.median(periods) if periodic and high else None,
        })
    return result


def write_vcd(path, timestamps, values, end_us, channels, names):
    with path.open("w", encoding="ascii") as output:
        output.write("$timescale 1 us $end\n$scope module logic $end\n")
        for i, name in enumerate(names):
            output.write(f"$var wire 1 {chr(97+i)} {name} $end\n")
        output.write("$upscope $end\n$enddefinitions $end\n")
        previous = None
        for timestamp, value in zip(timestamps, values):
            packed = sum(((value >> ch) & 1) << i for i, ch in enumerate(channels))
            if packed == previous:
                continue
            output.write(f"#{timestamp}\n")
            for i in range(len(channels)):
                if previous is None or (packed ^ previous) & (1 << i):
                    output.write(f"{(packed >> i) & 1}{chr(97+i)}\n")
            previous = packed
        output.write(f"#{end_us}\n")


def write_sr(path, timestamps, values, end_us, channels, names):
    """Veljaven sigrok v2 ZIP. Pretočno ponavljanje ne zahteva velikega RAM."""
    if (not timestamps or len(timestamps) != len(values) or timestamps[0] != 0
            or end_us <= timestamps[-1]
            or any(b <= a for a, b in zip(timestamps, timestamps[1:]))):
        raise ValueError("Neveljavni casi vzorcev za izvoz SR.")
    metadata = ["[global]", "sigrok version=0.5.2", "", "[device 1]",
                "capturefile=logic-1", f"total probes={len(channels)}",
                "samplerate=1 MHz", "total analog=0", "unitsize=1"]
    metadata.extend(f"probe{i+1}={name}" for i, name in enumerate(names))
    # Mreza 1 us hrani robove; ne izboljsa dejanske merilne locljivosti.
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        archive.writestr("version", "2")
        archive.writestr("metadata", "\n".join(metadata) + "\n")
        with archive.open("logic-1-1", "w", force_zip64=True) as stream:
            transitions = []
            previous = None
            for timestamp, value in zip(timestamps, values):
                packed = sum(((value >> ch) & 1) << i for i, ch in enumerate(channels))
                if packed != previous:
                    transitions.append((timestamp, packed))
                    previous = packed
            for i, (start, value) in enumerate(transitions):
                end = transitions[i+1][0] if i+1 < len(transitions) else end_us
                remaining = end - start
                block = bytes([value]) * min(remaining, 1_000_000)
                while remaining:
                    chunk = min(len(block), remaining)
                    stream.write(block[:chunk])
                    remaining -= chunk


def write_edges(path, timestamps, values, channels, names):
    with path.open("w", newline="", encoding="utf-8") as output:
        writer = csv.writer(output)
        writer.writerow(["signal", "time_us", "state"])
        rows = [(name, timestamp, state) for channel, name in zip(channels, names)
                for timestamp, state in edges(timestamps, values, channel)]
        writer.writerows(sorted(rows, key=lambda row: (row[1], row[0])))
