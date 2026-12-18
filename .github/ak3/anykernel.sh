### AnyKernel3 Ramdisk Mod Script
## osm0sis @ xda-developers
## 与 DSL-kernel-6.18.21-venus 保持同一刷写形态：只换内核，不动 ramdisk

### AnyKernel setup
# global properties
properties() { '
kernel.string=venus 6.18.21 + usb OTG host fix
do.devicecheck=1
do.modules=0
do.systemless=0
do.cleanup=1
do.cleanuponabort=0
device.name1=venus
device.name2=
device.name3=
device.name4=
device.name5=
supported.versions=
supported.patchlevels=
supported.vendorpatchlevels=
'; } # end properties


### AnyKernel install
# boot shell variables
BLOCK=boot;
IS_SLOT_DEVICE=1;
RAMDISK_COMPRESSION=auto;
PATCH_VBMETA_FLAG=auto;

# import functions/variables and setup patching - see for reference (DO NOT REMOVE)
. tools/ak3-core.sh;

# boot install
split_boot;
flash_boot;
## end boot install
