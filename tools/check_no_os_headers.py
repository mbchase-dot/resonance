#!/usr/bin/env python3
"""Fail if a portable module includes an OS header (architecture.md section 2.1).

Usage: check_no_os_headers.py <repo-root>
"""
import pathlib
import re
import sys

PORTABLE = ["res_dsp", "res_fx", "res_spatial", "res_config"]
# res_ipc and res_device keep OS code only under a win/ subfolder.
PORTABLE_EXCEPT_WIN = ["res_ipc", "res_device"]
FORBIDDEN = re.compile(
    r'^\s*#\s*include\s*[<"]('
    r'windows\.h|winbase\.h|winnt\.h|objbase\.h|combaseapi\.h|mmdeviceapi\.h|audioclient\.h|'
    r'unistd\.h|pthread\.h|sys/.*|mach/.*|CoreAudio/.*|alsa/.*|pulse/.*|'
    r'mutex|shared_mutex|condition_variable|thread|fstream|iostream'
    r')[>"]', re.MULTILINE)
# iostream/fstream/thread/mutex are banned in the DSP modules because they are
# not rt-safe; res_config may do file I/O, so it is checked for OS headers only.
OS_ONLY = re.compile(FORBIDDEN.pattern.replace(r"|mutex|shared_mutex|condition_variable|thread|fstream|iostream", ""), re.MULTILINE)


def scan(root: pathlib.Path) -> list[str]:
    errors = []
    src = root / "src"
    for module in PORTABLE + PORTABLE_EXCEPT_WIN:
        pattern = OS_ONLY if module in ("res_config", "res_ipc", "res_device") else FORBIDDEN
        for path in (src / module).rglob("*"):
            if path.suffix not in {".h", ".hpp", ".cpp", ".cc", ".inl"}:
                continue
            rel = path.relative_to(src / module)
            if module in PORTABLE_EXCEPT_WIN and rel.parts and rel.parts[0] in {"win", "tools"}:
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            for m in pattern.finditer(text):
                line = text.count("\n", 0, m.start()) + 1
                errors.append(f"{path.relative_to(root)}:{line}: forbidden include <{m.group(1)}>")
    return errors


def main() -> int:
    root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else ".").resolve()
    errors = scan(root)
    for e in errors:
        print(e)
    if errors:
        print(f"{len(errors)} forbidden include(s). Portable modules must not use OS or non-rt-safe headers.")
        return 1
    print("OK: portable modules include no OS headers.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
