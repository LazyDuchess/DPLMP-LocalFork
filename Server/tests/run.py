"""Start a real server with the sandbox and a test-only control package."""
import pathlib
import shutil
import socket
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as path:
    tmp = pathlib.Path(path)
    shutil.copytree(root / "packages", tmp / "packages")
    probe = tmp / "packages" / "probe"
    probe.mkdir()
    (probe / "server.lua").write_text("""
local race = createInstance()
npc(race, 82, 1, 2, 3)
vehicle(race, 3, 2, 2, 3)
function onPacket(p, tag, data)
    if tag=="move" then
        movePlayer(p, race)
        teleport(p, 1, 2, 3)
    elseif tag=="return" then deleteInstance(race)
    elseif tag=="origin" then teleport(p,0,0,0)
    elseif tag=="far" then teleport(p,1000,0,0)
    elseif tag=="echo" then send(p, tag, data)
    end
end
""")
    (probe / "client.lua").write_text("""
assert(not os and not io and not require and not load and not dofile and not debug)
function onPacket(tag, data)
    if tag=="echo" then notify(data) end
end
""")
    with socket.socket(socket.AF_INET6, socket.SOCK_DGRAM) as sock:
        sock.bind(("::", 0))
        port = sock.getsockname()[1]
    (tmp / "server.ini").write_text(f"port={port}\npackages=sandbox,probe\n")
    server = subprocess.Popen([sys.argv[1]], cwd=tmp, stdout=subprocess.PIPE)
    try:
        assert b"Listening" in server.stdout.readline()
        subprocess.run([sys.argv[2], str(port)], check=True, timeout=20)
    finally:
        server.terminate()
        server.wait(timeout=3)
