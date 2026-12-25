"""Storage buffers with fields past 64 KB, read as one flat array.

Qualcomm's Vulkan driver (Galaxy S22, Adreno 7xx, 2026-12) keeps 16 bits of a struct member's offset: a field 458,944
bytes into a buffer is read at byte 192. An array index is not cut, so there `X.field[i].part` becomes
`load(X, words)` with X declared as array<vec4<u32>> (array<atomic<u32>> where the buffer holds atomics).

build_shaders.py ends a shader that has such a buffer with the changes, as comments (`//!e <start> <length> <text>`, byte
positions in the text before them). web/vkwgpu applies them on a device that fails the check at start (resources.cpp).
"""
import re

LIMIT = 65536


def _close(t, i):
    pairs, d = {"(": ")", "[": "]", "{": "}"}, 0
    a, b = t[i], pairs[t[i]]
    for j in range(i, len(t)):
        d += (t[j] == a) - (t[j] == b)
        if d == 0:
            return j + 1
    raise ValueError("unbalanced " + t[i:i + 60])


class Types:
    def __init__(self, t):
        self.structs = {}
        for m in re.finditer(r"\bstruct (\w+)\s*\{(.*?)\n\};?", t, re.S):
            self.structs[m[1]] = [(int(a or 0), n, ty.strip()) for a, n, ty in
                                  re.findall(r"(?:@align\((\d+)\) )?(\w+) : (.+?),[ \t]*(?=\n|$)", m[2] + "\n")]

    @staticmethod
    def array(ty):      # (element, count or None)
        inner, d = ty[6:-1], 0
        for i in range(len(inner) - 1, -1, -1):
            d += (inner[i] in ">)") - (inner[i] in "<(")
            if inner[i] == "," and d == 0:
                return inner[:i].strip(), int(re.fullmatch(r"(?:[iu]32\()?(\d+)[iu]?\)?", inner[i + 1:].strip())[1])
        return inner.strip(), None

    def align(self, ty):
        m = re.match(r"vec(\d)<", ty)
        if m:
            return (8, 16, 16)[int(m[1]) - 2]
        if ty.startswith("array<"):
            return self.align(self.array(ty)[0])
        if ty in self.structs:
            return max(max(a, self.align(x)) for a, _, x in self.structs[ty])
        if ty in ("u32", "i32", "f32", "atomic<u32>", "atomic<i32>"):
            return 4
        raise ValueError("no layout for " + ty)

    def stride(self, ty):
        a = self.align(ty)
        return -(-self.size(ty) // a) * a

    def size(self, ty):
        m = re.match(r"vec(\d)<", ty)
        if m:
            return 4 * int(m[1])
        if ty.startswith("array<"):
            e, n = self.array(ty)
            return self.stride(e) * (n or 0)
        if ty in self.structs:
            a = self.align(ty)
            return -(-max(o + self.size(x) for o, x in self.fields(ty).values()) // a) * a
        self.align(ty)
        return 4

    def fields(self, name):     # field -> (byte offset, type)
        o, r = 0, {}
        for a, n, ty in self.structs[name]:
            a = max(a, self.align(ty))
            o = -(-o // a) * a
            r[n] = (o, ty)
            o += self.size(ty)
        return r

    def atomic(self, ty):
        if ty.startswith("array<"):
            return self.atomic(self.array(ty)[0])
        return any(self.atomic(x) for _, _, x in self.structs[ty]) if ty in self.structs else ty.startswith("atomic<")


class Buffer:
    """One buffer's accesses, rewritten; `need` collects the helper functions they call."""
    def __init__(self, types, var, ty):
        self.t, self.var, self.need = types, var, {}
        self.ty, self.atomic = ty, types.atomic(ty)

    def words(self, n):
        name = f"far{n}_{self.var}"
        if name not in self.need:
            v = self.var
            one = (lambda k: f"atomicLoad(&({v}[w + {k}u]))") if self.atomic else (lambda k: f"{v}[(w + {k}u) >> 2u][(w + {k}u) & 3u]")
            if n == 1:
                body = f"atomicLoad(&({v}[w]))" if self.atomic else f"{v}[w >> 2u][w & 3u]"
            elif n >= 3 and not self.atomic:        # 16-byte aligned: one element
                body = f"{v}[w >> 2u]" + (".xyz" if n == 3 else "")
            else:
                body = f"vec{n}<u32>({', '.join(one(k) for k in range(n))})"
            self.need[name] = f"fn {name}(w : u32) -> {'u32' if n == 1 else f'vec{n}<u32>'} {{ return {body}; }}"
        return name

    def load(self, ty, w):
        m = re.fullmatch(r"(?:vec(\d)<)?(u32|i32|f32)>?", ty)
        if m:
            raw = f"{self.words(int(m[1] or 1))}({w})"
            return raw if m[2] == "u32" else f"bitcast<{ty}>({raw})"
        if ty.startswith("array<"):
            e, n = self.t.array(ty)
            if not n or n > 16:
                raise ValueError(f"{self.var}: a whole {ty} is read at once")
            return f"{ty}({', '.join(self.load(e, f'{w} + {k * self.t.stride(e) // 4}u') for k in range(n))})"
        if ty in self.t.structs:
            name = f"farS_{ty}_{self.var}"
            if name not in self.need:
                self.need[name] = None      # (its fields' helpers come first)
                f = ", ".join(self.load(x, f"w + {o // 4}u") for o, x in self.t.fields(ty).values())
                self.need[name] = f"fn {name}(w : u32) -> {ty} {{ return {ty}({f}); }}"
            return f"{name}({w})"
        raise ValueError(f"{self.var}: no load for {ty}")

    def store(self, ty, w, value):
        m = re.fullmatch(r"(?:vec(\d)<)?(u32|i32|f32)>?", ty)
        if not m:
            raise ValueError(f"{self.var}: no store for {ty}")
        n = int(m[1] or 1)
        name = f"farW{n}_{self.var}"
        if name not in self.need:
            v, p = self.var, (lambda k: "p" if n == 1 else f"p[{k}]")
            put = (lambda k: f"atomicStore(&({v}[w + {k}u]), {p(k)});") if self.atomic else (lambda k: f"{v}[(w + {k}u) >> 2u][(w + {k}u) & 3u] = {p(k)};")
            body = f"{v}[w >> 2u] = p;" if n == 4 and not self.atomic else " ".join(put(k) for k in range(n))
            self.need[name] = f"fn {name}(w : u32, p : {'u32' if n == 1 else f'vec{n}<u32>'}) {{ {body} }}"
        raw = value if m[2] == "u32" else f"bitcast<{'u32' if n == 1 else f'vec{n}<u32>'}>({value})"
        return f"{name}({w}, {raw})"

    def chain(self, t, i, inner):
        """From the access's name at i: (its end, its type, its offset in words as an expression)."""
        i += len(self.var)
        ty, const, dyn = self.ty, 0, []
        while i < len(t):
            if t[i] == "." and ty in self.t.structs:
                m = re.compile(r"\.(\w+)").match(t, i)
                o, ty = self.t.fields(ty)[m[1]]
                const, i = const + o // 4, m.end()
            elif t[i] == "[" and ty.startswith("array<"):
                j = _close(t, i)
                ty = self.t.array(ty)[0]
                step, index = self.t.stride(ty) // 4, inner(t[i + 1:j - 1]).strip()
                m = re.fullmatch(r"(?:[iu]32\()?(\d+)[iu]?\)?", index)
                if m:
                    const += int(m[1]) * step
                else:
                    dyn.append(f"u32({index})" + (f" * {step}u" if step > 1 else ""))
                i = j
            else:
                break
        return i, ty, " + ".join([f"{const}u"] + dyn)


def far_edits(t):
    """[(start, end, new text)] over t, empty when no storage buffer has a used field past the limit."""
    types, bufs = Types(t), {}
    decl = re.compile(r"var<(storage[^>]*)> (\w+) : ([^;]+);")
    for m in decl.finditer(t):
        ty = m[3].strip()
        top = types.array(ty)[0] if ty.startswith("array<") else ty
        if top not in types.structs:
            continue
        far = [f for f, (o, _) in types.fields(top).items() if o >= LIMIT]
        if any(re.search(re.escape(m[2]) + r"(?:\[[^\]]*\])?\." + f + r"\b", t) for f in far):
            bufs[m[2]] = (Buffer(types, m[2], ty), m)
    if not bufs:
        return []
    name = re.compile(r"\b(" + "|".join(map(re.escape, bufs)) + r")\b")

    def rewrite(s, top=False):
        """s with every access rewritten; at the top level the list of changes."""
        out, edits, i = [], [], re.match(r"(?://[^\n]*\n)*", s).end() if top else 0     # past the `//!` records
        for m in iter(lambda: name.search(s, i), None):
            b = bufs[m[1]][0]
            if top and s[:m.start()].endswith("> ") and s[m.end():m.end() + 3] == " : ":       # its declaration
                a, e = m.end() + 3, s.index(";", m.end())
                new = "array<atomic<u32>>" if b.atomic else "array<vec4<u32>>"
            else:
                a = m.start()
                e, ty, w = b.chain(s, a, rewrite)
                part = _close(s, e) if s[e:e + 1] == "[" else e      # one component by a number: v[k] = ...
                set_ = re.compile(r"((?:\.[xyzw])?)\s*=(?!=)\s*").match(s, part)
                before = s[:a].rstrip()
                if before.endswith("arrayLength(&(") or before.endswith("arrayLength(&"):
                    raise ValueError(f"{b.var}: arrayLength")
                if before.endswith("&(") or before.endswith("&") and not before.endswith("&&"):
                    if not ty.startswith("atomic<"):
                        raise ValueError(f"{b.var}: a pointer to {ty}")
                    new = f"{b.var}[{w}]"
                elif top and set_ and re.search(r"[;{}]\s*$", s[:a]):
                    at = f"u32({rewrite(s[e + 1:part - 1])})" if part > e else f"{'xyzw'.index(set_[1][1])}u" if set_[1] else ""
                    if at:
                        w, ty = f"{w} + {at}", re.fullmatch(r"vec\d<(\w+)>", ty)[1]
                    e = s.index(";", set_.end())
                    new = b.store(ty, w, rewrite(s[set_.end():e]))
                else:
                    if ty.startswith("atomic<"):
                        raise ValueError(f"{b.var}: an atomic read plainly")
                    new = b.load(ty, w)
            edits.append((a, e, new))
            out += [s[i:a], new]
            i = e
        return edits if top else "".join(out) + s[i:]

    edits = rewrite(t, top=True)
    end = max(m.end() for _, m in bufs.values())
    helpers = [f for b, _ in bufs.values() for f in b.need.values()]
    if helpers:
        edits.append((end, end, " " + " ".join(helpers)))
    return sorted(edits)


def apply_edits(t, edits):
    out, i = [], 0
    for a, e, new in edits:
        out += [t[i:a], new]
        i = e
    return "".join(out) + t[i:]


def with_far_edits(t):
    """The text with its changes behind it, for build_shaders.py."""
    edits = far_edits(t)
    if not edits:
        return t
    if not t.isascii() or any("\n" in n for _, _, n in edits):
        raise ValueError("far fields: the changes do not fit on their lines")
    t = t.rstrip("\n") + "\n"
    return t + "".join(f"//!e {a} {e - a} {n}\n" for a, e, n in edits)
