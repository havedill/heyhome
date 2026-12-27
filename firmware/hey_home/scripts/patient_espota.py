"""OTA env only: run espota.py with a 60 s per-chunk ACK limit instead of its hardcoded 10 s.

On a lossy link TCP recovers, but single stalls have been measured at up to 38 s.
"""
from pathlib import Path

Import("env")  # noqa: F821

STOCK = "connection.settimeout(10)"

src = Path(env.subst("$UPLOADER"))  # noqa: F821
code = src.read_text()
if code.count(STOCK) != 1:
    raise SystemExit(f"patient_espota: {src} changed upstream, recheck the chunk timeout")
out = Path(env.subst("$BUILD_DIR")) / "espota_patient.py"  # noqa: F821
out.parent.mkdir(parents=True, exist_ok=True)
out.write_text(code.replace(STOCK, "connection.settimeout(60)"))
env.Replace(UPLOADER=str(out))  # noqa: F821
