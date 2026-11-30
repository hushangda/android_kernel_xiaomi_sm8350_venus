#!/usr/bin/env python3
"""Compile actual display functions against failure-injection host mocks.

No phone access. Requires a host C compiler with ASan/UBSan and pthreads.
Mocks check ownership/lock ordering; this does not replace kernel lockdep,
DMA/IOMMU hardware or runtime-PM validation on Venus.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DISPLAY = ROOT / "techpack/display/msm"
FUNCTIONS = {
    "binding": {"msm_drv.c": ["msm_drm_component_init", "msm_drm_bind"]},
    "smmu": {"msm_smmu.c": ["msm_smmu_attach"]},
    "admission": {"msm_gem.c": ["msm_gem_get_iova_locked"]},
    "imports": {"msm_gem.c": ["msm_gem_map_import", "msm_gem_rebind_import"]},
    "domains": {
        "msm_gem.c": ["msm_gem_put_aspace_snapshot", "msm_gem_aspace_domain_attach_detach_update"],
        "sde/sde_kms.c": ["sde_kms_mmu_detach_one", "sde_kms_mmu_attach_one", "sde_kms_mmu_detach", "sde_kms_mmu_attach"],
    },
    "dsi": {"dsi/dsi_display.c": ["dsi_display_aspace_cb_locked", "dsi_host_alloc_cmd_tx_buffer", "dsi_host_free_cmd_tx_buffer"]},
}


def extract(path, name):
    source = path.read_text()
    # A definition has no semicolon between its name and opening brace.
    match = re.search(r"^([\w *]+\n)?[\w *]*\b" + re.escape(name) + r"\([^;{}]*\)\n\{", source, re.M)
    if not match:
        raise ValueError(f"definition missing: {path}:{name}")
    start = match.start()
    pos = match.end()
    depth = 1
    # Ignore braces inside comments and string literals.
    tokens = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[{}]', re.S)
    for token in tokens.finditer(source, pos):
        if token.group() == "{":
            depth += 1
        elif token.group() == "}":
            depth -= 1
            if not depth:
                line = source.count("\n", 0, start) + 1
                return f'#line {line} "{path}"\n' + source[start:token.end()] + "\n"
    raise ValueError(f"unterminated function: {name}")


with tempfile.TemporaryDirectory(prefix="venus-display-tests-") as tmp:
    tmp = Path(tmp)
    for case, sources in FUNCTIONS.items():
        body = "\n".join(extract(DISPLAY / path, name) for path, names in sources.items() for name in names)
        fixture = (HERE / f"{case}.c").read_text()
        assert fixture.count("/* PRODUCTION */") == 1
        generated = tmp / f"{case}.c"
        generated.write_text(fixture.replace("/* PRODUCTION */", body))
        binary = tmp / case
        subprocess.run([os.environ.get("HOSTCC", "cc"), "-std=gnu11", "-g", "-O1", "-pthread", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie", str(generated), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True, timeout=30)
    print("PASS: all extracted-function host tests (ASan + UBSan)", flush=True)
