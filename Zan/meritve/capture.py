#!/usr/bin/env python3
"""Univerzalni zajem osmih digitalnih signalov z ESP32-C6."""

import argparse
from datetime import datetime
import json
import math
from pathlib import Path
import re
import shutil
import struct
import subprocess
import time

import serial
from serial.tools import list_ports

from logic_data import analyze, write_edges, write_sr, write_vcd


FOLDER = Path(__file__).resolve().parent
GPIO_PINS = [0, 1, 2, 3, 6, 7, 10, 11]
DEFAULT_SECONDS = 30
DEFAULT_STEP_US = 1000
PROFILES = {
    "univerzalno": ([f"D{i}" for i in range(8)], list(range(8))),
    "perioda": (["PE08"], [1]),
    "tipka": (["PA0", "PE08", "PE09", "PE10", "PE15"], list(range(5))),
    "impulz": (["PA0", "PE08", "PE09", "PE10", "PE15"], list(range(5))),
}


def find_esp32():
    ports = [p.device for p in list_ports.comports() if p.vid == 0x303A]
    if len(ports) != 1:
        raise RuntimeError("Navedi prikljucek ESP32 z --port /dev/ttyACM0.")
    return ports[0]


def read_exact(esp, count, seconds=15):
    data = bytearray()
    deadline = time.monotonic() + seconds
    while len(data) < count:
        chunk = esp.read(count - len(data))
        if chunk:
            data.extend(chunk)
        elif time.monotonic() >= deadline:
            raise TimeoutError(f"Nepopoln prenos: {len(data)}/{count} bajtov.")
    return bytes(data)


def query_device(esp):
    esp.write(b"?")
    esp.flush()
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        line = esp.readline().decode("ascii", errors="replace").strip()
        if line.startswith("LA2 "):
            fields = line.split()
            if len(fields) != 6:
                raise RuntimeError("Neveljaven odgovor ESP32.")
            pins = [int(pin) for pin in fields[5].split(",")]
            if int(fields[1]) != 8 or len(pins) != 8 or len(set(pins)) != 8 or not all(0 <= pin < 32 for pin in pins):
                raise RuntimeError(f"Neveljavni GPIO priklopi ESP32: {pins}.")
            return {"max_samples": int(fields[2]), "min_step_us": int(fields[3]),
                    "max_step_us": int(fields[4]), "pins": pins}
    return None


def read_capture(esp, count, step_us, duration, timed):
    deadline = time.monotonic() + duration * 1.5 + 15
    while time.monotonic() < deadline:
        line = esp.readline().decode("ascii", errors="replace").strip()
        if line.startswith("ERR "):
            raise RuntimeError(line)
        if line.startswith("DATA2 "):
            fields = line.split()
            if len(fields) != 6 or not timed:
                raise RuntimeError("Nepricakovana glava zajema.")
            received, actual_step, missed, max_late, end_us = map(int, fields[1:])
            if received != count or actual_step != step_us:
                raise RuntimeError("ESP32 je vrnil drugacne nastavitve zajema.")
            timestamps = list(struct.unpack(f"<{count}I", read_exact(esp, 4 * count)))
            values = read_exact(esp, count)
            if any(b <= a for a, b in zip(timestamps, timestamps[1:])):
                raise RuntimeError("Casi vzorcev niso strogo narascajoci.")
            origin = timestamps[0]
            timestamps = [t - origin for t in timestamps]
            end_us -= origin
            if end_us <= timestamps[-1]:
                raise RuntimeError("Neveljaven cas konca zajema.")
            return timestamps, values, end_us, {
                "protocol": "LA2", "missed_slots": missed, "max_lateness_us": max_late,
            }
        if line.startswith("DATA "):
            if timed or line != f"DATA {count}":
                raise RuntimeError("Nepricakovana glava starega zajema.")
            values = read_exact(esp, count)
            return list(range(0, count * step_us, step_us)), values, count * step_us, {
                "protocol": "legacy", "missed_slots": None, "max_lateness_us": None,
            }
    raise TimeoutError("ESP32 ni vrnil zajema. Preveri nalozeni merilni program.")


def capture(port, args):
    with serial.Serial(port, 115200, timeout=0.25, exclusive=True) as esp:
        time.sleep(1)
        esp.reset_input_buffer()
        device = query_device(esp)
        timed = device is not None and args.profil != "impulz"
        if not timed:
            if args.step_us not in (None, 1000) or args.seconds != DEFAULT_SECONDS:
                raise RuntimeError("Za nastavljiv zajem nalozi novi program: python meritve/upload_esp32.py")
            count, step_us = 30000, 1000
            if device is None:
                if args.pull == "up":
                    raise RuntimeError("Stari program ne podpira --pull up. Nalozi novi program ESP32.")
                print("Stari program: 30 s / 1 ms, brez notranjih uporov. Novi program omogoca vec nastavitev.")
        else:
            step_us = args.step_us or max(DEFAULT_STEP_US,
                math.ceil(args.seconds * 1_000_000 / device["max_samples"]))
            count = math.ceil(args.seconds * 1_000_000 / step_us)
            if not device["min_step_us"] <= step_us <= device["max_step_us"]:
                raise ValueError(f"Korak mora biti {device['min_step_us']}-{device['max_step_us']} us.")
            if not 2 <= count <= device["max_samples"]:
                maximum = device["max_samples"] * step_us / 1_000_000
                raise ValueError(f"Stevilo vzorcev mora biti 2-{device['max_samples']}. Pri tem koraku je najvec {maximum:g} s.")
        print(f"ESP32: {port}; {count} vzorcev; korak {step_us} us; priblizno {count * step_us / 1e6:g} s.")
        if args.profil == "impulz":
            print("Prvih 5 sekund pusti tipko pri miru. Nato naredi en kratek pritisk.")
        if not args.yes:
            input("Pripravi preizkus in pritisni ENTER za zacetek ... ")
        if timed:
            pull = {"none": 0, "down": 1, "up": 2}[args.pull]
            command = f"CAP {step_us} {count} {pull}\n".encode("ascii")
        else:
            command = b"3" if args.profil == "impulz" else b"2"
        esp.write(command)
        esp.flush()
        print("ZAJEM POTEKA. Zdaj izvedi preizkus.", flush=True)
        result = read_capture(esp, count, step_us, count * step_us / 1e6, timed)
        result[3]["gpio_pins"] = device["pins"] if device else GPIO_PINS
        return (*result, step_us)


def open_pulseview(path):
    program = shutil.which("pulseview")
    if program:
        with open(path.parent / "pulseview.log", "a") as log:
            subprocess.Popen([program, "-c", "-D", "-i", str(path)],
                             stdout=log, stderr=log, start_new_session=True)
    else:
        print(f"Odpri v PulseView: {path}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profil", nargs="?", choices=PROFILES, default="univerzalno")
    parser.add_argument("--port", help="Privzeto samodejno zazna Espressif USB prikljucek.")
    parser.add_argument("--seconds", type=float, default=DEFAULT_SECONDS)
    parser.add_argument("--step-us", type=int, help="Korak v us; privzeto 1000 ali vec za dolg zajem.")
    parser.add_argument("--channels", nargs="+", type=int, help="Kanali D0-D7, na primer --channels 0 1 4.")
    parser.add_argument("--names", nargs="+", help="Imena izbranih kanalov, na primer --names PA0 PE08.")
    parser.add_argument("--pull", choices=["none", "down", "up"], default="down",
                        help="Sibek upor na vhodih; down umiri neprikljucene vhode.")
    parser.add_argument("--name", default=None, help="Ime mape novega zajema.")
    parser.add_argument("--no-open", action="store_true", help="Ne odpre PulseView.")
    parser.add_argument("--yes", action="store_true", help="Zacne brez cakanja na ENTER.")
    parser.add_argument("--last", action="store_true", help="Odpre zadnji zajem brez nove meritve.")
    args = parser.parse_args()
    last_file = FOLDER / "zajemi" / "zadnji.txt"
    if args.last:
        open_pulseview(Path(last_file.read_text().strip()))
        return
    if not math.isfinite(args.seconds) or not 0 < args.seconds <= 600:
        parser.error("--seconds mora biti vec kot 0 in najvec 600.")
    if args.step_us is not None and args.step_us <= 0:
        parser.error("--step-us mora biti pozitiven.")
    label = args.name or args.profil
    if not re.fullmatch(r"[A-Za-z0-9_-]+", label):
        parser.error("--name: uporabi crke, stevilke, podcrtaj ali vezaj.")
    names, channels = PROFILES[args.profil]
    names, channels = list(names), list(channels)
    if args.channels is not None:
        channels = args.channels
        names = [f"D{i}" for i in channels]
    if len(set(channels)) != len(channels) or not all(0 <= ch < 8 for ch in channels):
        parser.error("Kanali morajo biti razlicne stevilke od 0 do 7.")
    if args.names:
        if len(args.names) != len(channels):
            parser.error("Stevilo imen mora biti enako stevilu izbranih kanalov.")
        names = args.names
    if len(set(names)) != len(names) or not all(re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", n) for n in names):
        parser.error("Imena morajo biti razlicna: crke brez sumnikov, stevilke in podcrtaj.")
    timestamps, values, end_us, metadata, step_us = capture(args.port or find_esp32(), args)
    created = datetime.now().astimezone()
    folder = FOLDER / "zajemi" / f"{created:%Y%m%d_%H%M%S_%f}_{label}"
    folder.mkdir(parents=True, exist_ok=False)
    gaps = [b - a for a, b in zip(timestamps, timestamps[1:])]
    summary = analyze(timestamps, values, channels, names)
    gpio_pins = metadata.pop("gpio_pins")
    metadata.update({
        "created_at": created.isoformat(), "profile": args.profil,
        "sample_count": len(values), "requested_step_us": step_us,
        "duration_us": end_us, "min_gap_us": min(gaps), "max_gap_us": max(gaps),
        "pull": args.pull if metadata["protocol"] == "LA2" else "none",
        "channels": [{"name": name, "channel": ch, "gpio": gpio_pins[ch]}
                     for name, ch in zip(names, channels)],
        "signals": summary,
        "storage_note": "Mreza SR je 1 us; merilno locljivost dolocajo dejanski razmiki vzorcev.",
    })
    write_vcd(folder / "zajem.vcd", timestamps, values, end_us, channels, names)
    write_sr(folder / "zajem.sr", timestamps, values, end_us, channels, names)
    write_edges(folder / "robovi.csv", timestamps, values, channels, names)
    (folder / "rezultati.json").write_text(json.dumps(metadata, ensure_ascii=False, indent=2) + "\n")
    last_file.write_text(str(folder / "zajem.sr") + "\n")
    print(f"Shranjeno: {folder}")
    print(f"Dejanski razmiki vzorcev: {min(gaps)}-{max(gaps)} us.")
    if metadata["missed_slots"]:
        print(f"Izpusceni casovni termini: {metadata['missed_slots']}; preveri razmike vzorcev.")
    for row in summary:
        text = f"{row['name']}: {row['edge_count']} robov"
        if not row["edge_count"]:
            text += f"; stalno {row['initial']}"
        if row["high_us"]:
            text += f"; visoko {min(row['high_us']) / 1000:g}-{max(row['high_us']) / 1000:g} ms"
        if row["frequency_hz"] is not None:
            text += f"; priblizno {row['frequency_hz']:.6g} Hz"
        if row["duty_percent"] is not None:
            text += f"; aktivni delez {row['duty_percent']:.4g} %"
        print(text)
    if not args.no_open:
        open_pulseview(folder / "zajem.sr")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, TimeoutError) as error:
        raise SystemExit(f"NAPAKA: {error}") from error
