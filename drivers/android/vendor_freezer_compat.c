// SPDX-License-Identifier: GPL-2.0-only
/*
 * Raw-netlink router for Android vendor freezers.
 *
 * Protocol 29 is shared by OPlus HANS and legacy Xiaomi MILLET.  Some
 * Xiaomi ROMs select protocol 31.  The first valid handshake selects both
 * a backend and its transport; replies must use that same kernel socket.
 */

#define pr_fmt(fmt) "vendor_freezer: " fmt

#include <linux/atomic.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netlink.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/srcu.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/vendor_freezer_compat.h>
#include <net/net_namespace.h>
#include <net/sock.h>

#define NETLINK_VENDOR_FREEZER	29
#define NETLINK_VENDOR_MILLET	31
#define VENDOR_FREEZER_ROUTE_SHIFT	8
#define VENDOR_FREEZER_BACKEND_MASK	0xff

static DEFINE_MUTEX(vendor_freezer_lock);
static DEFINE_SPINLOCK(vendor_freezer_route_lock);
DEFINE_STATIC_SRCU(vendor_freezer_srcu);
static const struct vendor_freezer_backend_ops
	*vendor_freezer_ops[VENDOR_FREEZER_BACKEND_MAX];
static struct sock **vendor_freezer_sock_refs[VENDOR_FREEZER_BACKEND_MAX];
static struct sock *vendor_freezer_sock;
static struct sock *vendor_millet_sock;
static struct kobject *vendor_freezer_kobj;
/* Zero means no handshake; otherwise protocol << 8 | backend. */
static atomic_t vendor_freezer_route = ATOMIC_INIT(0);
static enum vendor_freezer_backend vendor_freezer_forced =
	VENDOR_FREEZER_AUTO;

static enum vendor_freezer_backend vendor_freezer_route_backend(int route)
{
	return route & VENDOR_FREEZER_BACKEND_MASK;
}

/* Callers that dereference an ops name hold vendor_freezer_srcu. */
static const char *vendor_freezer_backend_name(enum vendor_freezer_backend id)
{
	const struct vendor_freezer_backend_ops *ops;

	if (id == VENDOR_FREEZER_AUTO)
		return "auto";
	if (id <= VENDOR_FREEZER_AUTO || id >= VENDOR_FREEZER_BACKEND_MAX)
		return "invalid";

	ops = smp_load_acquire(&vendor_freezer_ops[id]);
	return ops && ops->name ? ops->name :
		(id == VENDOR_FREEZER_HANS ? "hans" : "millet");
}

static int __init vendor_freezer_setup(char *str)
{
	if (!str || !strcmp(str, "auto"))
		vendor_freezer_forced = VENDOR_FREEZER_AUTO;
	else if (!strcmp(str, "hans"))
		vendor_freezer_forced = VENDOR_FREEZER_HANS;
	else if (!strcmp(str, "millet"))
		vendor_freezer_forced = VENDOR_FREEZER_MILLET;
	else
		return 0;

	/* A forced backend still needs a valid handshake to choose its socket. */
	return 1;
}
__setup("vendor_freezer=", vendor_freezer_setup);

static ssize_t backend_show(struct kobject *kobj,
			    struct kobj_attribute *attr, char *buf)
{
	enum vendor_freezer_backend active;
	ssize_t ret;
	int idx;

	idx = srcu_read_lock(&vendor_freezer_srcu);
	active = vendor_freezer_route_backend(
		atomic_read_acquire(&vendor_freezer_route));
	if (active == VENDOR_FREEZER_AUTO)
		active = vendor_freezer_forced;
	ret = scnprintf(buf, PAGE_SIZE, "%s%s\n",
			vendor_freezer_backend_name(active),
			vendor_freezer_forced == VENDOR_FREEZER_AUTO ? "" :
			" (forced)");
	srcu_read_unlock(&vendor_freezer_srcu, idx);
	return ret;
}

static struct kobj_attribute backend_attr = __ATTR_RO(backend);

static void vendor_freezer_receive(struct sk_buff *skb, unsigned int protocol)
{
	const struct vendor_freezer_backend_ops *ops;
	enum vendor_freezer_backend active;
	unsigned long flags;
	struct sock *sock;
	bool selected = false;
	int id, idx, route;

	/* Both backends can sleep in their Binder query receive callbacks. */
	idx = srcu_read_lock(&vendor_freezer_srcu);
	route = atomic_read_acquire(&vendor_freezer_route);
	if (!route) {
		for (id = VENDOR_FREEZER_HANS;
		     id < VENDOR_FREEZER_BACKEND_MAX; id++) {
			if (protocol == NETLINK_VENDOR_MILLET &&
			    id != VENDOR_FREEZER_MILLET)
				continue;
			if (vendor_freezer_forced != VENDOR_FREEZER_AUTO &&
			    id != vendor_freezer_forced)
				continue;
			ops = smp_load_acquire(&vendor_freezer_ops[id]);
			if (!ops || !ops->match_handshake(skb))
				continue;

			spin_lock_irqsave(&vendor_freezer_route_lock, flags);
			route = atomic_read(&vendor_freezer_route);
			sock = protocol == NETLINK_VENDOR_MILLET ?
				vendor_millet_sock : vendor_freezer_sock;
			if (!route && sock && vendor_freezer_sock_refs[id] &&
			    vendor_freezer_ops[id] == ops) {
				WRITE_ONCE(*vendor_freezer_sock_refs[id], sock);
				route = (protocol << VENDOR_FREEZER_ROUTE_SHIFT) | id;
				/* Publish the selected send socket before activation. */
				atomic_set_release(&vendor_freezer_route, route);
				selected = true;
			}
			spin_unlock_irqrestore(&vendor_freezer_route_lock, flags);
			if (selected)
				pr_info("selected %s backend on protocol %u\n",
					ops->name, protocol);
			/* Do not dispatch a losing handshake to a different backend. */
			if (vendor_freezer_route_backend(route) != id)
				goto out;
			break;
		}
		route = atomic_read_acquire(&vendor_freezer_route);
	}

	if (!route || (route >> VENDOR_FREEZER_ROUTE_SHIFT) != protocol)
		goto out;
	active = vendor_freezer_route_backend(route);
	if (active <= VENDOR_FREEZER_AUTO ||
	    active >= VENDOR_FREEZER_BACKEND_MAX)
		goto out;

	ops = smp_load_acquire(&vendor_freezer_ops[active]);
	if (ops)
		ops->receive(skb);
 out:
	srcu_read_unlock(&vendor_freezer_srcu, idx);
}

static void vendor_freezer_receive_29(struct sk_buff *skb)
{
	vendor_freezer_receive(skb, NETLINK_VENDOR_FREEZER);
}

static void vendor_freezer_receive_31(struct sk_buff *skb)
{
	vendor_freezer_receive(skb, NETLINK_VENDOR_MILLET);
}

bool vendor_freezer_backend_active(enum vendor_freezer_backend backend)
{
	if (backend <= VENDOR_FREEZER_AUTO ||
	    backend >= VENDOR_FREEZER_BACKEND_MAX)
		return false;

	return vendor_freezer_route_backend(
		       atomic_read_acquire(&vendor_freezer_route)) == backend &&
	       smp_load_acquire(&vendor_freezer_ops[backend]);
}
EXPORT_SYMBOL_GPL(vendor_freezer_backend_active);

int vendor_freezer_register_backend(
		const struct vendor_freezer_backend_ops *ops,
		struct sock **sock)
{
	struct netlink_kernel_cfg cfg_29 = {
		.input = vendor_freezer_receive_29,
	};
	struct netlink_kernel_cfg cfg_31 = {
		.input = vendor_freezer_receive_31,
	};
	struct sock *new_29 = NULL, *new_31 = NULL;
	unsigned long flags;
	int ret = 0;

	if (!ops || !sock || !ops->name || !ops->match_handshake ||
	    !ops->receive || ops->backend <= VENDOR_FREEZER_AUTO ||
	    ops->backend >= VENDOR_FREEZER_BACKEND_MAX)
		return -EINVAL;

	mutex_lock(&vendor_freezer_lock);
	if (vendor_freezer_ops[ops->backend]) {
		ret = -EEXIST;
		goto out;
	}

	if (!vendor_freezer_sock) {
		new_29 = netlink_kernel_create(&init_net,
				NETLINK_VENDOR_FREEZER, &cfg_29);
		if (!new_29) {
			pr_err("cannot register raw-netlink protocol %d\n",
			       NETLINK_VENDOR_FREEZER);
			ret = -ENOMEM;
			goto out;
		}
	}
	if (ops->backend == VENDOR_FREEZER_MILLET && !vendor_millet_sock) {
		new_31 = netlink_kernel_create(&init_net,
				NETLINK_VENDOR_MILLET, &cfg_31);
		if (!new_31) {
			pr_err("cannot register raw-netlink protocol %d\n",
			       NETLINK_VENDOR_MILLET);
			/* Never tear down an existing HANS protocol 29 socket. */
			if (new_29)
				netlink_kernel_release(new_29);
			ret = -ENOMEM;
			goto out;
		}
	}

	spin_lock_irqsave(&vendor_freezer_route_lock, flags);
	if (new_29)
		vendor_freezer_sock = new_29;
	if (new_31)
		vendor_millet_sock = new_31;
	WRITE_ONCE(*sock, ops->backend == VENDOR_FREEZER_MILLET ?
		   vendor_millet_sock : vendor_freezer_sock);
	vendor_freezer_sock_refs[ops->backend] = sock;
	/* A receiver must not see ops before its return socket is initialized. */
	smp_store_release(&vendor_freezer_ops[ops->backend], ops);
	spin_unlock_irqrestore(&vendor_freezer_route_lock, flags);

	if (!vendor_freezer_kobj) {
		vendor_freezer_kobj = kobject_create_and_add("vendor_freezer",
							    kernel_kobj);
		if (vendor_freezer_kobj &&
		    sysfs_create_file(vendor_freezer_kobj, &backend_attr.attr)) {
			kobject_put(vendor_freezer_kobj);
			vendor_freezer_kobj = NULL;
		}
	}
	if (new_29)
		pr_info("raw-netlink protocol %d registered\n",
			NETLINK_VENDOR_FREEZER);
	if (new_31)
		pr_info("raw-netlink protocol %d registered\n",
			NETLINK_VENDOR_MILLET);
 out:
	mutex_unlock(&vendor_freezer_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(vendor_freezer_register_backend);

void vendor_freezer_unregister_backend(enum vendor_freezer_backend backend)
{
	struct sock *old_29 = NULL, *old_31 = NULL;
	struct sock **sock_ref;
	unsigned long flags;
	int id;
	bool any = false;

	if (backend <= VENDOR_FREEZER_AUTO ||
	    backend >= VENDOR_FREEZER_BACKEND_MAX)
		return;

	/* The backend must quiesce its asynchronous event producers first. */
	mutex_lock(&vendor_freezer_lock);
	if (!vendor_freezer_ops[backend])
		goto out;

	spin_lock_irqsave(&vendor_freezer_route_lock, flags);
	smp_store_release(&vendor_freezer_ops[backend], NULL);
	if (vendor_freezer_route_backend(
		    atomic_read(&vendor_freezer_route)) == backend)
		atomic_set_release(&vendor_freezer_route, 0);
	sock_ref = vendor_freezer_sock_refs[backend];
	vendor_freezer_sock_refs[backend] = NULL;
	if (backend == VENDOR_FREEZER_MILLET) {
		old_31 = vendor_millet_sock;
		vendor_millet_sock = NULL;
	}
	for (id = VENDOR_FREEZER_HANS;
	     id < VENDOR_FREEZER_BACKEND_MAX; id++)
		any |= !!vendor_freezer_ops[id];
	if (!any) {
		old_29 = vendor_freezer_sock;
		vendor_freezer_sock = NULL;
	}
	spin_unlock_irqrestore(&vendor_freezer_route_lock, flags);

	/* No callback can still access its ops or send through the old socket. */
	synchronize_srcu(&vendor_freezer_srcu);
	if (sock_ref)
		WRITE_ONCE(*sock_ref, NULL);
	if (old_31)
		netlink_kernel_release(old_31);
	if (old_29)
		netlink_kernel_release(old_29);
	if (!any && vendor_freezer_kobj) {
		sysfs_remove_file(vendor_freezer_kobj, &backend_attr.attr);
		kobject_put(vendor_freezer_kobj);
		vendor_freezer_kobj = NULL;
	}
 out:
	mutex_unlock(&vendor_freezer_lock);
}
EXPORT_SYMBOL_GPL(vendor_freezer_unregister_backend);

MODULE_DESCRIPTION("Android vendor freezer protocol 29/31 router");
MODULE_LICENSE("GPL v2");
