"""Prevedi in nalozi univerzalni digitalni merilnik na ESP32-C6."""

import argparse
from pathlib import Path
import shutil
import subprocess

from capture import find_esp32


FOLDER = Path(__file__).resolve().parent
FQBN = "esp32:esp32:esp32c6:CDCOnBoot=cdc"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="Privzeto samodejno zazna ESP32.")
    parser.add_argument("--build-only", action="store_true", help="Samo preveri prevajanje.")
    args = parser.parse_args()
    cli = shutil.which("arduino-cli") or "/opt/arduino-ide/resources/app/lib/backend/resources/arduino-cli"
    build = FOLDER.parent / "build" / "esp32_tester"
    sketch = FOLDER / "esp32_tester"
    subprocess.run([cli, "compile", "--fqbn", FQBN, "--build-path", str(build), str(sketch)], check=True)
    if not args.build_only:
        port = args.port or find_esp32()
        print(f"ESP32: {port}", flush=True)
        subprocess.run([cli, "upload", "--fqbn", FQBN, "--port", port,
                        "--input-dir", str(build), str(sketch)], check=True)
        print("Univerzalni ESP32 merilnik je nalozen.")


if __name__ == "__main__":
    main()
