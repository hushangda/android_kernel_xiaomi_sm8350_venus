#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Apply and verify explicit Venus display metadata without changing the ABI."""
import argparse
import gzip
import hashlib
import json
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys

ENV_FIELDS = {
    "VENUS_KERNEL_RELEASE": "kernel_release",
    "KBUILD_BUILD_USER": "build_user",
    "KBUILD_BUILD_HOST": "build_host",
    "KBUILD_BUILD_VERSION": "build_number",
    "KBUILD_BUILD_TIMESTAMP": "build_timestamp",
    "KBUILD_BUILD_COMPILER": "compiler_display",
}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_profile(path):
    profile = json.loads(path.read_text())
    if profile.get("schema_version") != 1:
        raise ValueError("unsupported identity profile schema")
    for name in [*ENV_FIELDS.values(), "uts_version", "linux_banner", "machine",
                 "source_kernelversion"]:
        value = profile.get(name)
        if not isinstance(value, str) or not value or any(
                ord(c) < 32 or ord(c) > 126 for c in value):
            raise ValueError("identity field must be nonempty printable ASCII: " + name)
    if not re.fullmatch(r"[A-Za-z0-9._+-]{1,64}", profile["kernel_release"]):
        raise ValueError("invalid or oversized UTS_RELEASE")
    if not re.fullmatch(r"[0-9]+", profile["build_number"]):
        raise ValueError("build number must be decimal")
    for name in ("build_user", "build_host"):
        if not re.fullmatch(r"[A-Za-z0-9_.@+-]{1,64}", profile[name]):
            raise ValueError("invalid build identity token: " + name)
    # init/Makefile interpolates this value into a shell recipe. Restrict it
    # before that second expansion; shell quoting the exported value alone
    # would not protect a custom profile containing command substitutions.
    if not re.fullmatch(r"[A-Z][a-z]{2} [A-Z][a-z]{2} {0,1}[0-9]{1,2} "
                        r"[0-9]{2}:[0-9]{2}:[0-9]{2} [A-Za-z0-9+:-]{1,16} [0-9]{4}",
                        profile["build_timestamp"]):
        raise ValueError("build timestamp must use a plain date(1) format")
    if len(profile["uts_version"].encode("ascii")) > 64:
        raise ValueError("UTS_VERSION exceeds 64 bytes")
    banner = ("Linux version {kernel_release} ({build_user}@{build_host}) "
              "({compiler_display}) {uts_version}").format(**profile)
    if profile["linux_banner"] != banner:
        raise ValueError("profile fields do not reconstruct the reference Linux banner")
    return profile


def macro(path, name):
    match = re.search(r"^#define\s+" + re.escape(name) + r"\s+(\".*\")$",
                      path.read_text(), re.MULTILINE)
    if not match:
        raise ValueError("missing macro " + name + " in " + str(path))
    return json.loads(match.group(1))


def verify(profile, profile_path, out):
    source = Path(__file__).resolve().parent.parent
    makefile = (source / "Makefile").read_text()
    source_version = ".".join(re.search(r"^" + key + r"\s*=\s*(\d+)$",
                             makefile, re.MULTILINE).group(1)
                             for key in ("VERSION", "PATCHLEVEL", "SUBLEVEL"))
    raw = gzip.decompress((out / "arch/arm64/boot/Image.gz").read_bytes())
    banners = sorted({x.decode("ascii") for x in
                      re.findall(rb"Linux version [0-9][^\0\r\n]{1,2048}", raw)})
    generated = out / "include/generated"
    actual = {
        "kernel_release": macro(generated / "utsrelease.h", "UTS_RELEASE"),
        "uts_version": macro(generated / "utsversion.h", "UTS_VERSION"),
        "machine": macro(generated / "compile.h", "UTS_MACHINE"),
        "build_user": macro(generated / "compile.h", "LINUX_COMPILE_BY"),
        "build_host": macro(generated / "compile.h", "LINUX_COMPILE_HOST"),
        "compiler_display": macro(generated / "compile.h", "LINUX_COMPILER"),
    }
    errors = [name + " does not match reference" for name, value in actual.items()
              if value != profile[name]]
    if banners != [profile["linux_banner"]]:
        errors.append("Image contains a missing, different, or additional Linux banner")
    if source_version != profile["source_kernelversion"]:
        errors.append("underlying source version changed")
    config = (out / ".config").read_text()
    config_cc = re.search(r'^CONFIG_CC_VERSION_TEXT=(.*)$', config, re.MULTILINE)
    tools = {}
    for name, command in (("cc", ["clang", "--version"]), ("ld", ["ld.lld", "--version"])):
        result = subprocess.run(command, check=True, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        tools[name] = {"version": result.stdout.strip(),
                       "path": str(Path(shutil.which(command[0])).resolve())}
    version_header = (generated / "uapi/linux/version.h").read_text()
    version_code = int(re.search(r"^#define LINUX_VERSION_CODE ([0-9]+)$",
                                version_header, re.MULTILINE).group(1))
    major, minor, patch = map(int, source_version.split("."))
    if version_code != (major << 16) + (minor << 8) + min(patch, 255):
        errors.append("generated LINUX_VERSION_CODE differs from the real source")
    comment = subprocess.run(["llvm-readelf", "--string-dump=.comment", str(out / "vmlinux")],
                             check=True, text=True, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT).stdout.strip()
    real_clang = re.search(r"clang version [^\s]+", tools["cc"]["version"])
    if not real_clang or real_clang.group(0) not in comment:
        errors.append("vmlinux compiler .comment differs from the actual compiler")
    report = {
        "ok": not errors,
        "errors": errors,
        "metadata_only": True,
        "profile": str(profile_path.resolve()),
        "profile_sha256": digest(profile_path),
        "reference": profile["reference"],
        "display": actual,
        "linux_banners": banners,
        "actual_build": {
            "source_root": str(source),
            "source_kernelversion": source_version,
            "linux_version_code": version_code,
            "generated_version_header": version_header,
            "vmlinux_comment": comment,
            "config_cc_version_text": json.loads(config_cc.group(1)) if config_cc else None,
            "toolchain": tools,
            "config_sha256": digest(out / ".config"),
        },
        "image_gz_sha256": digest(out / "arch/arm64/boot/Image.gz"),
        "raw_image_sha256": hashlib.sha256(raw).hexdigest(),
        "device_identity_policy": "Keep Venus DT, boot layout and ROM properties; "
                                  "reference AVB properties are provenance only.",
    }
    path = out / "venus-build-identity-verification.json"
    path.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print("Venus build identity:", "PASS" if report["ok"] else "FAIL")
    print("Full report:", path)
    for error in errors:
        print(error, file=sys.stderr)
    return 0 if report["ok"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", required=True, type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--emit-shell", action="store_true")
    mode.add_argument("--verify-out", type=Path)
    args = parser.parse_args()
    try:
        profile = load_profile(args.profile)
        if args.emit_shell:
            for variable, key in ENV_FIELDS.items():
                print("export " + variable + "=" + shlex.quote(profile[key]))
            return 0
        return verify(profile, args.profile, args.verify_out)
    except (OSError, ValueError, UnicodeError, subprocess.CalledProcessError) as error:
        print("Venus build identity:", error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
