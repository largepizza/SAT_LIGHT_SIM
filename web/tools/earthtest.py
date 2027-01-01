"""python web/tools/earthtest.py <log> [out folder]: what a visit with ?earthtest=1 said (page/earthtest.js).

Prints its lines and writes its small pictures beside the log (or into the folder). With --save the log's reference numbers
(?earthtest=save on a PC) go into page/earthtest.json."""
import base64
import json
import os
import re
import sys

args = [a for a in sys.argv[1:] if a != "--save"]
log = args[0]
out = args[1] if len(args) > 1 else os.path.splitext(log)[0] + "_earth"
with open(log, encoding="utf-8", errors="replace") as f:
    lines = f.read().splitlines()
for s in lines:
    if m := re.search(r"EARTHPIC (\w+) (\S+)", s):
        os.makedirs(out, exist_ok=True)
        with open(os.path.join(out, m[1] + ".jpg"), "wb") as f:
            f.write(base64.b64decode(m[2]))
    elif m := re.search(r"EARTHSAVE (\{.*\})", s):
        if "--save" in sys.argv:
            rows = json.loads(m[1])
            path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "page", "earthtest.json")
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write("{\n" + ",\n".join(f'"{k}": {json.dumps(v, separators=(",", ":"))}' for k, v in sorted(rows.items())) + "\n}\n")
    elif re.search(r"\bEARTH ", s) or " ground: " in s or " ground under the eye" in s or "[webgpu]" in s or "was lost" in s:
        print(s[:900])
print("pictures:", out)
