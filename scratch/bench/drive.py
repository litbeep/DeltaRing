# Sends a sequence of steps to bench instances: "0:A" press A, "0:DOWN", "0:lx=0,ly=32767,ms=2000", "wait=2".
import json, socket, sys, time
def send(i, text):
    with socket.create_connection(("127.0.0.1", 47700 + i), 5) as s:
        s.settimeout(8); s.sendall((text + "\n").encode()); return json.loads(s.makefile().readline())
if __name__ == "__main__":
    for step in sys.argv[1:]:
        if step.startswith("wait="): time.sleep(float(step[5:])); continue
        if step.startswith("ingame="):   # wait until every instance is in a mission
            end = time.time() + float(step[7:]); n = json.load(open(__file__.replace("drive.py", "state.json")))
            n = n if isinstance(n, list) else [n]; t0 = time.time()
            while time.time() < end and not all(send(x["Index"], "state")["ingame"] for x in n): time.sleep(1)
            print("in game after %.0fs:" % (time.time() - t0), [send(x["Index"], "state")["ingame"] for x in n]); continue
        who, what = step.split(":", 1)
        r = send(int(who), "pad " + (what.replace(",", " ") if "=" in what else "buttons=%s ms=120" % what))
        if not r.get("ok"): sys.exit("%s -> %s" % (step, r))
        time.sleep(0.6)
