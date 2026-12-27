# Bake config/secrets.env into a generated header.
# Do NOT put secrets on the compiler command line: SCons expands $VAR in
# BUILD_FLAGS, which turns passwords like `$mypass@` into a single `@`.
Import("env")
from pathlib import Path

secrets_path = Path(env["PROJECT_DIR"]).resolve().parents[1] / "config" / "secrets.env"
build_dir = Path(env.subst("$BUILD_DIR"))
build_dir.mkdir(parents=True, exist_ok=True)
header_path = build_dir / "hey_home_secrets.h"

mapping = {
    "OPENAI_CHAT_MODEL": "HEY_HOME_CHAT_MODEL",
    "OPENAI_STT_MODEL": "HEY_HOME_STT_MODEL",
    "OPENAI_TTS_MODEL": "HEY_HOME_TTS_MODEL",
    "OPENAI_TTS_VOICE": "HEY_HOME_TTS_VOICE",
    "OPENAI_REALTIME_MODEL": "HEY_HOME_REALTIME_MODEL",
}

kv = {}
if secrets_path.exists():
    for line in secrets_path.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        k = k.strip()
        v = v.strip()
        # Strip one layer of matching quotes only
        if len(v) >= 2 and v[0] == v[-1] and v[0] in ("'", '"'):
            v = v[1:-1]
        if v:
            kv[k] = v

macros = dict(kv)
for src, dst in mapping.items():
    if src in kv:
        macros[dst] = kv[src]

# Lat/lon must be numeric tokens, not quoted strings.
NUMERIC = {"HOME_LAT", "HOME_LON"}

lines = [
    "#pragma once",
    "/* Auto-generated from config/secrets.env — do not edit */",
]
for k, v in sorted(macros.items()):
    if k in NUMERIC:
        try:
            float(v)
        except ValueError as e:
            raise SystemExit(f"extra_flags: {k} must be a number, got {v!r}") from e
        if not v.endswith(("f", "F")):
            v = v + "f" if ("." in v or "e" in v.lower()) else v + ".0f"
        lines.append(f"#define {k} {v}")
        continue
    esc = v.replace("\\", "\\\\").replace('"', '\\"')
    lines.append(f'#define {k} "{esc}"')
if not macros:
    lines.append("/* no secrets loaded */")

header_path.write_text("\n".join(lines) + "\n")

# Force-include so every TU sees the macros. Path has no `$` secrets on argv.
env.Append(BUILD_FLAGS=[f"-include{header_path.as_posix()}"])

print(
    "extra_flags: wrote %s (%d macros, WIFI_SSID=%d WIFI_PASSWORD=%d OPENAI_API_KEY=%d)"
    % (
        header_path.name,
        len(macros),
        len(macros.get("WIFI_SSID", "")),
        len(macros.get("WIFI_PASSWORD", "")),
        len(macros.get("OPENAI_API_KEY", "")),
    )
)
