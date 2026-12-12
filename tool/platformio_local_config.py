"""Generate the firmware's optional cloud settings from a local JSON file."""
import json
import os
from pathlib import Path
from urllib.parse import urlsplit

Import("env")


def cloud_url(cloud, key, *, origin=False):
    value = cloud.get(key, "")
    if value == "":
        return value
    message = f"Local config cloud.{key} must be an HTTPS " + ("origin" if origin else "URL")
    if not isinstance(value, str) or any(not 33 <= ord(char) <= 126 or char in '\\"' for char in value):
        raise ValueError(message)
    try:
        url = urlsplit(value)
        port = url.port
    except ValueError:
        raise ValueError(message) from None
    if url.scheme != "https" or not url.hostname or url.username is not None or port == 0:
        raise ValueError(message)
    if origin and (url.path not in ("", "/") or "?" in value or "#" in value or len(value) > 120):
        raise ValueError(message)
    return value.rstrip("/") if origin else value


root = Path(env.subst("$PROJECT_DIR"))
override = os.environ.get("TERMINATOR_LOCAL_CONFIG")
config_path = root / (override or ".local/config.json")
config = {}
if override != "-" and (override or config_path.is_file()):
    try:
        config = json.loads(config_path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError):
        raise ValueError("Could not read the local configuration JSON") from None
    if not isinstance(config, dict):
        raise ValueError("Local configuration must be a JSON object")

cloud = config.get("cloud", {})
if not isinstance(cloud, dict):
    raise ValueError("Local config cloud must be a JSON object")

build_dir = Path(env.subst("$BUILD_DIR"))
build_dir.mkdir(parents=True, exist_ok=True)
header = build_dir / "reader_local_config.h"
contents = (
    "#pragma once\n\n"
    f"constexpr char kReaderCloudOrigin[] = {json.dumps(cloud_url(cloud, 'auth_origin', origin=True))};\n"
    f"constexpr char kReaderCloudEditorUrl[] = {json.dumps(cloud_url(cloud, 'editor_url'))};\n"
)
if not header.is_file() or header.read_text(encoding="ascii") != contents:
    header.write_text(contents, encoding="ascii")
env.Append(CPPPATH=[str(build_dir)])
