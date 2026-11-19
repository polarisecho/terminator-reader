"""Expose the raw UI resource image in PlatformIO Project Tasks."""
from pathlib import Path
from runpy import run_path
import subprocess

Import("env")

root = Path(env.subst("$PROJECT_DIR"))
builder = root / "tool" / "build_ui_assets.py"
image = root / "tmp" / "ui_assets.bin"
table_bin = "$BUILD_DIR/partitions.bin"


def build_assets(target, source, env):
    return subprocess.call([env.subst("$PYTHONEXE"), str(builder)], cwd=root)


def upload_assets(target, source, env):
    if env.subst("$UPLOAD_PROTOCOL") != "esptool":
        print("Upload UI Assets requires the USB esptool upload protocol.")
        return 1
    try:
        packer = run_path(str(builder))
        address, capacity = packer["partition"](env.subst("$PARTITIONS_TABLE_CSV"))
        if not image.is_file():
            print("Run Build UI Assets first.")
            return 1
        header = packer["HEADER"]
        if not header.size <= image.stat().st_size <= capacity:
            raise ValueError("UI asset image size is outside the partition bounds.")
        data = image.read_bytes()
        magic, size, count, crc = header.unpack_from(data)
        if (magic != b"TUIAS01\0" or size != len(data) or not 1 <= count <= 64
                or packer["crc32"](data[header.size:]) != crc):
            raise ValueError("UI asset image is invalid. Run Build UI Assets again.")
    except (OSError, ValueError) as exc:
        print(exc)
        return 1

    env.AutodetectUploadPort()
    board = env.BoardConfig()
    esptool = [env.subst("$PYTHONEXE"), env.subst("$UPLOADER"),
               "--chip", board.get("build.mcu"), "--port", env.subst("$UPLOAD_PORT"),
               "--baud", env.subst("$UPLOAD_SPEED")]
    # Keep the loader running between verification and the data-only write.
    verify = esptool + ["--before", board.get("upload.before_reset", "default_reset"),
                        "--after", "no_reset_stub", "verify_flash", "0x8000",
                        env.subst(table_bin)]
    if subprocess.call(verify, cwd=root):
        print("Partition table verification failed. Run General > Upload on this device first.")
        return 1
    return subprocess.call(esptool + ["--before", "no_reset", "--after",
                           board.get("upload.after_reset", "hard_reset"),
                           "write_flash", "-z", hex(address), str(image)], cwd=root)


env.AddCustomTarget("build_ui_assets", None, build_assets, title="Build UI Assets",
                    description="Generate the ASCII font and UI resource image")
env.AddCustomTarget("upload_ui_assets", table_bin, upload_assets, title="Upload UI Assets",
                    description="Verify the device partition table and upload the raw UI resource image")
