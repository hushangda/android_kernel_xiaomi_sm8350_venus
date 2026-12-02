# Venus ROM SELinux overlay

Build on the host with the mounted or extracted ROM. The files in the system,
system_ext, product, vendor and odm directories must match snapshot.sha256.
The manifest specifies the split CIL input order. Use a new output directory.
Its odm and vendor trees belong in the corresponding ROM partitions.

```sh
cc -O2 -Wall -Wextra -o dump_policy tools/venus/policy/dump_policy.c -lsepol
python3 tools/venus/policy/build_overlay.py /path/to/snapshot /path/to/output \
  --secilc /path/to/rom-secilc-wrapper --check-secilc /path/to/secilc \
  --dumper "$PWD/dump_policy"
```

Use libsepol and secilc with support for Android extended netlink permissions,
policy version 33 and CIL deny rules. Libsepol 3.11 was tested. When linking
against a distribution that hides internal libsepol symbols, pass the full
path to the corresponding static libsepol.a in place of -lsepol. The ROM
compiler can run under qemu-aarch64 and PRoot with its original Android linker
and bootstrap libraries. Bind the host snapshot, output parent and /dev/null
at their original absolute paths in the guest. The compiler wrapper must
forward arguments and exit status. Both compiler paths may point to the same
compatible executable.

The stock split inputs contain platform/vendor neverallow conflicts. Android
init compiles this split policy with runtime flags. A second build runs strict
neverallow and neverallowx checks over every original assertion with either a
new concrete subject or a new concrete object. The restrictions for the three
new vendor processes and their executables remove inherited accesses rejected
by the other policy generation. The stock precompiled policy omits six UFS
allow statements produced by an unmodified split rebuild. The UFS restrictions
remove only the individual permissions absent from that stock binary.

The build reads back the staged binary and checks the original concrete type
universe, existing type-attribute memberships, non-access policy statements,
and effective permissions for every changed subject/object/class triple. It
also checks service registrations, the named minetd socket transition and the
KGSL collector ioctls. The staged vendor file contains the very same merged CIL
used to produce the precompiled policy for the ROM's runtime fallback.
Service registration, transactions and AVCs require separate device validation.
