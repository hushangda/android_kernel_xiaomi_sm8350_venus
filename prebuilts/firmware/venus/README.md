# Venus firmware build inputs

These five device-specific firmware files are byte-identical to the inputs used
for the verified 2026-12-02 Venus 6.18.65 build. They are retained locally so
the kernel source can be moved without depending on an external firmware path.
They are not newly generated kernel binaries. Preserve the original device
calibration; do not replace them with files from a different phone.

Verify: `cd prebuilts/firmware/venus && sha256sum -c SHA256SUMS`.
