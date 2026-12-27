# Packs what TailRemote Assist unpacks when it starts, in the format of installer/LzmaBcj.h.
# Usage: pack.py PAYLOAD HELPER WEB_FOLDER LICENCE_FILE...
import io, lzma, pathlib, struct, sys, tarfile

target, helper, web, *licences = map(pathlib.Path, sys.argv[1:])
files = [("tailremote-tailcat.exe", helper.read_bytes())]  # first: AssistHost.cpp compares it with the unpacked file
files += [("Web/" + f.relative_to(web).as_posix(), f.read_bytes()) for f in sorted(web.rglob("*")) if f.is_file()]
files += [("LICENSES.txt", b"\n\n".join(f.read_bytes() for f in licences))]

buffer = io.BytesIO()
with tarfile.open(fileobj=buffer, mode="w", format=tarfile.USTAR_FORMAT) as tar:
    for name, data in files:
        info = tarfile.TarInfo(name)
        info.size = len(data)
        tar.addfile(info, io.BytesIO(data))
raw = buffer.getvalue()

lc, lp, pb, window = 3, 0, 1, 16 << 20
filters = [{"id": lzma.FILTER_X86},
           {"id": lzma.FILTER_LZMA1, "preset": 9 | lzma.PRESET_EXTREME, "lc": lc, "lp": lp, "pb": pb, "dict_size": window}]
header = struct.pack("<4sBIQ", b"TRL1", lc + 9 * lp + 45 * pb, window, len(raw))
target.write_bytes(header + lzma.compress(raw, format=lzma.FORMAT_RAW, filters=filters))
