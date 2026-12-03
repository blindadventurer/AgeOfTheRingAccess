"""Client of the mod's development server (dev builds, 127.0.0.1:27071, src/devserver.cpp).

    python tools/dev.py help
    python tools/dev.py key ctrl+pagedown home
    python tools/dev.py said 20

The accelerator of Claude's live runs (src/accel.cpp; "help" lists them from the running mod):
    python tools/dev.py kill visible | near <metres> | selected-target | obj <hex> | name <part>  [force] [dry]
    python tools/dev.py immortal on|off
    python tools/dev.py teleport <hex object> | <x> <y> [z]
    python tools/dev.py speed [multiplier]     (x2 is the ceiling on this machine: the render stays near 60 fps)

One command per run; the answer is printed as the mod sent it (UTF-8).
"""
import socket
import sys


def ask(line: str, timeout: float = 30.0) -> str:
    with socket.create_connection(("127.0.0.1", 27071), timeout=timeout) as s:
        s.sendall((line + "\n").encode("utf-8"))
        chunks = []
        while True:
            data = s.recv(65536)
            if not data:
                break
            chunks.append(data)
    return b"".join(chunks).decode("utf-8", errors="replace")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    try:
        out = ask(" ".join(sys.argv[1:]))
    except OSError as e:
        print(f"no dev server: {e}")
        sys.exit(2)
    sys.stdout.reconfigure(encoding="utf-8")
    print(out, end="")
