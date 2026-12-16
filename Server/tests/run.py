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
function onPassengerEnter(p,car,seat) return seat~=2 end
function onDriverEnter(p,car,seat) return seat==0 end
local race = createInstance()
npc(race, 82, 1, 2, 3)
vehicle(race, 3, 2, 2, 3)
function onPacket(p, tag, data)
    if tag=="skin" then
        swapSkin(p,82,data=="alt")
        assert(variant(p)==(data=="alt"))
    elseif tag=="strip" then
        stripWeapons(p)
        assert(not equippedWeapon(p))
    elseif tag=="move" then
        movePlayer(p, race)
        teleport(p, 1, 2, 3)
    elseif tag=="return" then deleteInstance(race)
    elseif tag=="resetHealth" then spawn(p,82,0,0,0)
    elseif tag=="origin" then teleport(p,0,0,0)
    elseif tag=="far" then teleport(p,1000,0,0)
    elseif tag=="echo" then send(p, tag, data)
    end
end
""")
    (probe / "client.lua").write_text("""
function onPassengerEnter(p,car,seat) return seat~=3 end
assert(not os and not io and not require and not load and not dofile and not debug)
function onPacket(tag, data)
    if tag=="echo" then notify(data) end
end
""")
    with socket.socket(socket.AF_INET6, socket.SOCK_DGRAM) as sock:
        sock.bind(("::", 0))
        port = sock.getsockname()[1]
    config = tmp / "server.ini"
    config.write_text("era=90\n")
    invalid = subprocess.run([sys.argv[1]], cwd=tmp, capture_output=True, timeout=3)
    assert invalid.returncode and b"Invalid era" in invalid.stderr
    for setting, year in [("", "2006"), ("era=78", "1978"), ("era=06", "2006")]:
        config.write_text(f"port={port}\n{setting}\npackages=sandbox,probe\n")
        server = subprocess.Popen([sys.argv[1]], cwd=tmp, stdout=subprocess.PIPE)
        try:
            assert b"Listening" in server.stdout.readline()
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as query:
                query.settimeout(2)
                query.connect(("127.0.0.1", port))
                query.send(b"DPLMP/9 ERA?")
                assert query.recv(64) == b"DPLMP/9 " + year[-2:].encode()
            if setting:
                subprocess.run([sys.argv[2], str(port), year], check=True, timeout=12)
        finally:
            server.terminate()
            server.wait(timeout=3)
