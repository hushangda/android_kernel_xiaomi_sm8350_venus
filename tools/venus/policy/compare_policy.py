"""Compare canonical binary-policy CIL on the original concrete type universe."""

from collections import defaultdict
import re

ATTR = re.compile(r"\(typeattributeset (\S+) \(([^()]*)\)\)")
AV = re.compile(r"\(allow (\S+) (\S+) \((\S+) \(([^()]*)\)\)\)")


class Policy:
    def __init__(self, path):
        self.lines = set(path.read_text().splitlines())
        self.types = {line[6:-1] for line in self.lines if line.startswith("(type ")}
        self.names = {line[15:-1] for line in self.lines if line.startswith("(typeattribute ")}
        self.members = {}
        for line in self.lines:
            if line.startswith("(typeattributeset "):
                match = ATTR.fullmatch(line)
                if not match:
                    raise ValueError("Unexpected binary attribute syntax: " + line[:100])
                name, members = match.groups()
                self.members[name] = set(members.split())
        if any(members - self.types for members in self.members.values()):
            raise ValueError("Non-concrete member of flattened type attribute")

    def old_sets(self, universe):
        return {**{name: {name} & universe for name in self.types},
                **{name: self.members.get(name, set()) & universe for name in self.names}}


def changed_pairs(difference, avsets, keys):
    for line in difference:
        if not line.startswith("(allow "):
            continue
        src, tgt, kind, _ = AV.fullmatch(line).groups()
        for source in avsets[src]:
            targets = {source} if tgt == "self" else avsets[tgt]
            for target in targets:
                keys[kind][target].add(source)


def permissions(policy, avsets, keys):
    result = defaultdict(set)
    for line in policy.lines:
        if not line.startswith("(allow "):
            continue
        src, tgt, kind, perms = AV.fullmatch(line).groups()
        queries = keys.get(kind)
        if not queries:
            continue
        sources = avsets[src]
        targets = sources if tgt == "self" else avsets[tgt]
        for target in (targets & queries.keys()):
            candidates = {target} if tgt == "self" else sources
            for source in candidates & queries[target]:
                result[(source, target, kind)].update(perms.split())
    return result


def verify_old_types(stock, candidate, expected_new, expected_labels=frozenset()):
    if candidate.types - stock.types != expected_new or stock.types - candidate.types:
        raise ValueError("Unexpected concrete type changes")
    if stock.names - candidate.names:
        raise ValueError("Original type attributes disappeared")
    old_sets = stock.old_sets(stock.types)
    new_sets = candidate.old_sets(stock.types)
    for name in stock.names:
        if old_sets[name] != new_sets[name]:
            raise ValueError("Original type membership changed for " + name)
    removed = stock.lines - candidate.lines
    added = candidate.lines - stock.lines
    for line in removed:
        if not line.startswith(("(allow ", "(typeattributeset ")):
            raise ValueError("Original policy statement removed: " + line[:140])
    for line in added:
        if line in expected_labels:
            continue
        op, *fields = line[1:-1].split()
        if op in {"allow", "type", "typeattribute", "typeattributeset"}:
            continue
        if op == "roletype" and fields[1] in expected_new:
            continue
        if op in {"allowx", "auditallow", "auditallowx", "dontaudit", "dontauditx",
                  "typetransition"} and (fields[0] in expected_new or fields[1] in expected_new):
            continue
        raise ValueError("Unexpected additional policy statement: " + line[:140])
    # Matching untouched rules have identical membership on the old universe.
    # Check the union of all permissions (including overlapping untouched rules)
    # for every original subject, object and class touched by a changed allow.
    keys = defaultdict(lambda: defaultdict(set))
    changed_pairs(removed, old_sets, keys)
    changed_pairs(added, new_sets, keys)
    before = permissions(stock, old_sets, keys)
    after = permissions(candidate, new_sets, keys)
    if before != after:
        for key in sorted(before.keys() | after.keys()):
            if before[key] != after[key]:
                raise ValueError(f"Original access changed: {key}, before {before[key]}, after {after[key]}")
    return sum(len(sources) for targets in keys.values() for sources in targets.values())
