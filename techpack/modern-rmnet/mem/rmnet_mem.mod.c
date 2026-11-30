#include <linux/module.h>
#include <linux/export-internal.h>
#include <linux/compiler.h>

MODULE_INFO(name, KBUILD_MODNAME);

__visible struct module __this_module
__section(".gnu.linkonce.this_module") = {
	.name = KBUILD_MODNAME,
	.init = init_module,
#ifdef CONFIG_MODULE_UNLOAD
	.exit = cleanup_module,
#endif
	.arch = MODULE_ARCH_INIT,
};

KSYMTAB_FUNC(rmnet_mem_page_ref_inc_entry, "");
SYMBOL_FLAGS(rmnet_mem_page_ref_inc_entry, 0x01);
KSYMTAB_DATA(rmnet_mem_notifier, "");
SYMBOL_FLAGS(rmnet_mem_notifier, 0x01);
KSYMTAB_FUNC(rmnet_mem_get_pool_size, "");
SYMBOL_FLAGS(rmnet_mem_get_pool_size, 0x01);
KSYMTAB_FUNC(rmnet_mem_register_notifier, "");
SYMBOL_FLAGS(rmnet_mem_register_notifier, 0x01);
KSYMTAB_FUNC(rmnet_mem_unregister_notifier, "");
SYMBOL_FLAGS(rmnet_mem_unregister_notifier, 0x01);
KSYMTAB_FUNC(rmnet_mem_get_pages_entry, "");
SYMBOL_FLAGS(rmnet_mem_get_pages_entry, 0x01);
KSYMTAB_FUNC(rmnet_mem_put_page_entry, "");
SYMBOL_FLAGS(rmnet_mem_put_page_entry, 0x01);
KSYMTAB_FUNC(rmnet_mem_pb_ind, "");
SYMBOL_FLAGS(rmnet_mem_pb_ind, 0x01);

MODULE_INFO(depends, "");

