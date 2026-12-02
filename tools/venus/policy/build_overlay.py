#!/usr/bin/env python3
"""Stage the Venus SELinux overlay only after validating the pinned Android ROM."""
import argparse
import hashlib
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
from check_new_types import write_audit_inputs
from compare_policy import Policy, permissions, verify_old_types

HERE = Path(__file__).resolve().parent
VENDOR = Path("vendor/etc/selinux")
ODM = Path("odm/etc/selinux")
PARTS = [HERE.parent / "minet", HERE.parent / "mipowerhal", HERE.parent / "nodes", HERE.parent / "wifipower", HERE.parent / "cdsppower"]
FRAGMENTS = [PARTS[0] / "minet.cil", PARTS[1] / "mipowerhal.cil",
             PARTS[2] / "nodes.cil", PARTS[3] / "wifi.cil", PARTS[4] / "cdsp.cil", HERE / "venus_hal_restrictions.cil", HERE / "stock_ufs_restrictions.cil"]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def snapshot(root):
    inputs = []
    for record in (HERE / "snapshot.sha256").read_text().splitlines():
        expected, relative = record.split()
        path = root / relative
        if digest(path) != expected:
            raise ValueError(f"ROM snapshot mismatch: {relative}")
        if path.suffix == ".cil":
            inputs.append(path)
    return inputs


def append_fragments(base, additions, dest):
    data = base.read_bytes()
    with dest.open("wb") as out:
        out.write(data)
        if not data.endswith(b"\n"):
            out.write(b"\n")
        for path in additions:
            out.write(path.read_bytes().rstrip(b"\n") + b"\n")


def build(secilc, files, output, runtime=False):
    args = [secilc, "-m", "-M", "true", "-G", "-c", "33"]
    # Android init's split-policy path omits compile-time assertions. The
    # independent strict build below checks every assertion involving a new
    # type; binary comparison protects the entire installed old universe.
    if runtime:
        args.append("-N")
    subprocess.run([*args, "-f", "/dev/null", "-o", output, *files], check=True)


def read_policy(dumper, binary, output):
    with output.open("wb") as stream:
        subprocess.run([dumper, binary], stdout=stream, check=True)
    return Policy(output)


def check_required(policy):
    mi, power = "hal_minetaidlservice_default", "hal_mipowerservice_default"
    cdsp = "venus_cdsp_power"
    explicit = {
        '(typetransition minetd socket_device sock_file "minetd" minetd_socket)',
        '(allowx hal_mipowerservice_default powerinsight_device (ioctl chr_file (((range 0x1 0x2)))))',
    }
    explicit.update({
        f"(allowx {power} powerinsight_device (ioctl chr_file ((0x301))))",
        f"(allowx {cdsp} ion_device (ioctl chr_file (((range 0x4900 0x4901)))))",
        f"(allowx {cdsp} vendor_xdsp_device (ioctl chr_file ((0x5201 0x5204 0x5206 0x5208 "
        "0x520c (range 0x520e 0x520f) (range 0x5211 0x5212)))))",
    })
    for domain in (mi, power, "minetd", "venus_wifi_powerd", cdsp):
        explicit.add(f"(typetransition init {domain}_exec process {domain})")
    missing = explicit - policy.lines
    if missing:
        raise ValueError("Required compiled statement missing: " + str(missing))
    required = {
        ("init", "minetd_socket", "sock_file"): "create getattr setattr unlink",
        ("init", "minetd", "unix_stream_socket"): "create bind",
        ("minetd", "minetd", "unix_stream_socket"): "read write bind listen accept",
        (mi, "minetd", "unix_stream_socket"): "connectto",
        (mi, "minetd_socket", "sock_file"): "getattr read write",
        (power, "powerinsight_device", "chr_file"): "getattr ioctl open read write",
        (power, "hal_mipowerhalservice_service", "service_manager"): "add find",
    }
    required.update({
        ("hal_graphics_composer_default", "venus_panel_calibration_status_prop", "property_service"): "set",
        (cdsp, "venus_cdsp_stats_device", "chr_file"): "open read write",
        (cdsp, "vendor_xdsp_device", "chr_file"): "ioctl open read",
        (cdsp, "ion_device", "chr_file"): "ioctl open read",
        (cdsp, "adsprpcd_file", "file"): "getattr open read",
        (cdsp, "adsprpcd_file", "dir"): "search",
        (cdsp, cdsp, "process"): "fork sigchld",
        (cdsp, cdsp, "fifo_file"): "read write",
    })
    for service in ("hal_minetaidlservice_service", "hal_miwillservice_service", "hal_slaaidlservice_service"):
        required[mi, service, "service_manager"] = "add find"
    queries = {}
    for s, t, k in required:
        queries.setdefault(k, {}).setdefault(t, set()).add(s)
    nodes = queries["chr_file"]
    nodes["venus_cdsp_stats_device"] = policy.members["domain"]
    for target in ("device", "vendor_qdsp_device", "dmabuf_heap_device", "dmabuf_system_heap_device"):
        nodes[target] = {cdsp}
    actual = permissions(policy, policy.old_sets(policy.types), queries)
    relay_io = {"open", "read", "write", "ioctl"}
    for (subject, target, kind), access in actual.items():
        if kind != "chr_file" or not access & relay_io:
            continue
        if target == "venus_cdsp_stats_device" and (subject != cdsp or "ioctl" in access):
            raise ValueError("Unexpected CDSP relay consumer: " + subject)
        if subject == cdsp and target != "venus_cdsp_stats_device":
            if target not in ("ion_device", "vendor_xdsp_device") or "write" in access:
                raise ValueError("Unexpected CDSP device access: " + target)

    for key, wanted in required.items():
        if set(wanted.split()) - actual[key]:
            raise ValueError("Missing effective permissions for " + str(key))


def context_key(line, kind):
    fields = line.split()
    if kind == "property_contexts":
        # Android stores exact and prefix matches separately. Legacy entries
        # with no match marker are prefixes, including keys without a final dot.
        match = fields[2] if len(fields) > 2 else "prefix"
        return fields[0], match
    return fields[0]


def add_contexts(root, stage, kind, policy):
    start = root / VENDOR / ("vendor_" + kind)
    fragments = [part / kind for part in PARTS if (part / kind).is_file()]
    keys = {context_key(line, kind) for line in start.read_text().splitlines()
            if line.strip() and not line.lstrip().startswith("#")}
    for fragment in fragments:
        for line in fragment.read_text().splitlines():
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            key = context_key(line, kind)
            context = line.split()[1]
            if key in keys or not re.fullmatch(r'u:object_r:\w+:s0', context) or context.split(":")[2] not in policy.types:
                raise ValueError("Conflicting or invalid context: " + line)
            keys.add(key)
    append_fragments(start, fragments, stage / VENDOR / start.name)


def run(args):
    root = args.snapshot.resolve()
    inputs = snapshot(root)
    output = args.output.resolve()
    if output.exists():
        raise ValueError("Output directory must be new: " + str(output))
    if inputs[-1] != root / VENDOR / "vendor_sepolicy.cil":
        raise ValueError("Invalid ROM input ordering")
    output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".venus-policy-", dir=output.parent) as tmp:
        work = Path(tmp)
        stage = work / "overlay"
        for partition in (VENDOR, ODM):
            (stage / partition).mkdir(parents=True)
        vendor_cil = stage / VENDOR / "vendor_sepolicy.cil"
        append_fragments(inputs[-1], FRAGMENTS, vendor_cil)
        scoped, count = write_audit_inputs(inputs, FRAGMENTS, work)
        binary = stage / ODM / "precompiled_sepolicy"
        with ThreadPoolExecutor(max_workers=2) as jobs:
            strict = jobs.submit(build, args.check_secilc or args.secilc, scoped, work / "scoped.policy")
            build(args.secilc, inputs[:-1] + [vendor_cil], binary, runtime=True)
            strict.result()
        old = read_policy(args.dumper, root / ODM / binary.name, work / "original.cil")
        new = read_policy(args.dumper, binary, work / "compiled.cil")
        types = set()
        for fragment in FRAGMENTS:
            types.update(re.findall(r"^\(type ([\w.-]+)\)$", fragment.read_text(), re.M))
        labels = {line for path in FRAGMENTS for line in path.read_text().splitlines()
                  if line.startswith("(genfscon ")}
        if not labels <= new.lines:
            raise ValueError("Missing compiled kernel node labels: " + str(labels - new.lines))
        pairs = verify_old_types(old, new, types, labels)
        check_required(new)
        for kind in ("file_contexts", "service_contexts", "property_contexts"):
            add_contexts(root, stage, kind, new)
        for partition, name in [("system", "plat"), ("system_ext", "system_ext"), ("product", "product")]:
            source = root / partition / "etc/selinux" / (name + "_sepolicy_and_mapping.sha256")
            tag = "precompiled_sepolicy." + source.name
            if source.read_bytes() != (root / ODM / tag).read_bytes():
                raise ValueError("ODM platform lookup digest mismatch: " + tag)
            shutil.copyfile(source, stage / ODM / tag)
        print(f"{count} scoped assertions, {len(old.types)} original types, "
              f"{len(types)} added types, {pairs} affected original subject/object/class triples")
        print("precompiled_sepolicy sha256", digest(binary))
        stage.rename(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("snapshot", type=Path, help="directory with system, system_ext, product, vendor, odm")
    parser.add_argument("output", type=Path, help="new host-side staging directory")
    parser.add_argument("--secilc", required=True, help="ROM secilc executable or host wrapper")
    parser.add_argument("--check-secilc", help="secilc for the independent strict audit")
    parser.add_argument("--dumper", required=True, help="dump_policy executable linked with libsepol")
    run(parser.parse_args())
