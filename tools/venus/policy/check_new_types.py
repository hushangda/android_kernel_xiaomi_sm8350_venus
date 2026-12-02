"""Check the ROM's neverallows against every pair involving a new concrete type."""

import re

ASSERTION = re.compile(r"^\((neverallowx?) ([\w.-]+) ([\w.-]+) (.+)\)$")


def write_audit_inputs(inputs, fragments, directory):
    """Make audit-only CIL. The original inputs are used for the shipped policy."""
    types = set()
    for f in fragments:
        types.update(re.findall(r"^\(type ([\w.-]+)\)$", f.read_text(), re.M))
    if not types:
        raise ValueError("No new concrete types")
    attributes = {}
    files = []
    count = 0

    def intersect(name):
        if name not in attributes:
            attributes[name] = f"venus_policy_audit_{len(attributes)}"
        return attributes[name]

    for path in inputs:
        filtered = []
        for line in path.read_text().splitlines():
            if line.lstrip().startswith(";") or not re.search(r"\(neverallowx?\s", line):
                filtered.append(line)
                continue
            m = ASSERTION.fullmatch(line)
            if not m:
                raise ValueError(f"Unsupported assertion syntax in {path}: {line[:100]}")
            op, src, tgt, perms = m.groups()
            if tgt in ("notself", "other"):
                raise ValueError("Unexpected CIL relative target " + tgt)
            filtered.append(f"({op} {intersect(src)} {tgt} {perms})")
            if tgt != "self":
                filtered.append(f"({op} {src} {intersect(tgt)} {perms})")
            count += 1
        dest = directory / f"audit-{len(files)}.cil"
        dest.write_text("\n".join(filtered) + "\n")
        files.append(dest)
    if not count:
        raise ValueError("No neverallow assertions in the ROM input")
    declarations = directory / "audit-types.cil"
    lines = ["(typeattribute venus_policy_new_concrete)",
             "(typeattributeset venus_policy_new_concrete (" + " ".join(sorted(types)) + "))"]
    for original, name in attributes.items():
        lines += [f"(typeattribute {name})",
                  f"(typeattributeset {name} ((and ({original}) (venus_policy_new_concrete))))"]
    declarations.write_text("\n".join(lines) + "\n")
    return files + list(fragments) + [declarations], count
