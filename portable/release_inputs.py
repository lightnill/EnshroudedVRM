"""Recover the retained input loader and licensed voice dependency from the 0.6.3 player ZIP."""
import hashlib
from pathlib import Path
import sys
import zipfile


ARCHIVE_SHA256 = "20916ad95736f5f4ca963b213fb3cce804dc15e1e6c929a69aa2cdd0f65e2122"
LOADER_SHA256 = "d3364faff981f7c781315e556dff8d3c2f973239132b66a6c2a2ce03b517e934"
VOICE_SHA256 = "f20e7bcb50f1591e1c4fdf5fb16ceda876ec599c1731fd857779b977b4e585b7"


def prepare(archive, output):
    with archive.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != ARCHIVE_SHA256:
            raise ValueError("Supply the exact reviewed EnshroudedVRM-0.6.3.zip player asset")
    with zipfile.ZipFile(archive) as package:
        loader = package.read("dinput8.dll")
        voice = package.read("EnshroudedVRM/Runtime/OVRLipSync.dll")
    if hashlib.sha256(voice).hexdigest() != VOICE_SHA256:
        raise ValueError("Voice library does not match the licensed release input")
    if hashlib.sha256(loader).hexdigest() != LOADER_SHA256:
        raise ValueError("Input loader differs from the retained release binary")
    output.mkdir(parents=True, exist_ok=True)
    (output / "dinput8.dll").write_bytes(loader)
    (output / "OVRLipSync.dll").write_bytes(voice)


if __name__ == "__main__":
    prepare(Path(sys.argv[1]), Path(sys.argv[2]))
