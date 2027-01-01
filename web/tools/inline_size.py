"""How big a converted shader gets once every function is written out at each of its calls, which is what Windows'
shader compiler does, and which functions make it so: compile time follows this, not the file's length.
    python web/tools/inline_size.py web/build/shaders/<name>.spv [...] [--top 12 | --of <function>]
Size = operators, calls and texture reads; `copies` = how often the function's body ends up in the program."""
import re, sys

BODY = re.compile(r"^(?:@\w+(?:\([^)]*\))?\s*)*fn (\w+)\s*\(", re.M)


def functions(t):
    out = {}
    for m in BODY.finditer(t):
        i = t.index("{", m.end())
        d, j = 1, i + 1
        while d:
            c = t[j]
            d += (c == "{") - (c == "}")
            j += 1
        out[m.group(1)] = t[i:j]
    return out


def report(path, top, of):
    with open(path, encoding="utf-8") as f:
        t = re.sub(r"//[^\n]*", "", f.read())
    fn = functions(t)
    own, calls = {}, {}
    for n, b in fn.items():
        names = re.findall(r"\b([A-Za-z_]\w*)\s*\(", b)
        calls[n] = {}
        for c in names:
            if c in fn:
                calls[n][c] = calls[n].get(c, 0) + 1
        own[n] = len(re.findall(r"[-+*/%<>=&|^]|\btexture\w+|\w\(", b))
    full, copies = {}, {n: 0 for n in fn}

    def size(n):
        if n not in full:
            full[n] = own[n] + sum(k * size(c) for c, k in calls[n].items())
        return full[n]
    main = "main" if "main" in fn else list(fn)[-1]
    size(main)

    def walk(n, k):
        copies[n] += k
        for c, m in calls[n].items():
            walk(c, k * m)
    walk(main, 1)
    print(f"{path.replace(chr(92), '/').split('/')[-1]}: {full[main]} written out, {sum(own[n] for n in fn if copies[n])} as written")
    if of:      # who calls it, and with everything it calls written out
        print(f"  {of}: {full.get(of, 0)} written out, {copies.get(of, 0)} copies")
        for n in sorted((n for n in fn if copies[n] and of in calls[n]), key=lambda n: -copies[n] * calls[n][of]):
            print(f"    {copies[n] * calls[n][of]:5d}  {calls[n][of]} in {n} ({copies[n]} copies)")
        return
    for n in sorted((n for n in fn if copies[n]), key=lambda n: -copies[n] * own[n])[:top]:
        print(f"  {copies[n] * own[n]:8d}  {copies[n]:5d} copies of {own[n]:5d} ({full[n]} written out)  {n}")


args, opt = [], {"--top": "8", "--of": ""}
it = iter(sys.argv[1:])
for a in it:
    if a in opt:
        opt[a] = next(it)
    else:
        args.append(a)
for a in args:
    report(a, int(opt["--top"]), opt["--of"])
