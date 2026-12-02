// SPDX-License-Identifier: GPL-2.0-only
/*
 * Venus implementation of the Xiaomi minetd v1 wire interface.
 * ABI checked against the Android 17 6.18 minet.ko by Pengtao He (GPL v2)
 * and these public behavioral reconstructions:
 *   klarnet2009/dada-closed-modules, ported/minet (GPL v2), 3c6328d3485a.
 *   YorokobiMaster, Content-Creation-Club/android_kernel_device_modules_xiaomi_dash,
 *   drivers/misc/xiaomi/minet/minet.c (GPL-2.0-only), 54fc7718f6bd.
 */
#include <linux/hashtable.h>
#include <linux/ip.h>
#include <linux/ipv6.h>
#include <linux/jhash.h>
#include <linux/module.h>
#include <linux/suspend.h>
#include <net/ipv6.h>
#include <linux/netfilter.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <net/genetlink.h>
#include <net/ip.h>
#include <net/netfilter/nf_conntrack.h>
#include <net/sock.h>

enum { SET_APPS = 1, FLOW_EVENT, SET_TC, IDLE_EVENT, SET_TC_APP, DUMP_TC, TC_REPLY };
enum { ADD = 1, DELETE, CLEAR };
#define MAX_APPS 512
#define MAX_FLOWS 1024 /* A complete report must fit one 16-bit netlink attribute. */
#define IDLE_SECS 3

struct minet_tuple {
	u8 protocol, pad;
	u16 family, peer_port, host_port;
	struct in6_addr peer, host;
};

struct flow_data {
	struct minet_tuple tuple;
	u32 rx_pkts, rx_bytes, tx_pkts, tx_bytes;
};

struct flow_report {
	u16 version, reserved;
	u32 uid;
	u16 count, pad;
	struct flow_data flows[];
};

struct app_request {
	u16 version, operation;
	u32 count;
	u32 uids[];
};

struct flow {
	struct hlist_node hash;
	struct flow_data data;
};

struct app {
	struct hlist_node hash;
	struct list_head pending;
	u32 uid, count;
	DECLARE_HASHTABLE(flows, 5);
};

struct tc_app_request {
	u8 flags, operation;
	u16 reserved;
	u32 uid;
};

/* Stock v1 retains the mark values for DUMP_TC. Its WLAN hook re-arms the idle timer. */
struct tc_config {
	u32 enabled, mask, white_mark, black_mark, user_offset, app_start;
};

struct tc_dump {
	struct tc_config config;
	u32 max_version, timeout;
	char label[28], iface[IFNAMSIZ];
	u8 iface_mask[IFNAMSIZ];
};

struct idle_report {
	char label[28];
	u8 active, pad[3];
	u64 time_ns;
	u32 uid, reserved;
};

static_assert(sizeof(struct flow_data) == 56);
static_assert(sizeof(struct flow_report) == 12);
static_assert(sizeof(struct idle_report) == 48);
static_assert(sizeof(struct tc_dump) == 92);

static struct genl_family family;
static DEFINE_HASHTABLE(apps, 6);
static unsigned int app_count;
static DEFINE_SPINLOCK(data_lock);
static DEFINE_MUTEX(config_lock);
static struct tc_config tc = { .mask = 0x30000000, .white_mark = 0x10000000,
	.black_mark = 0x20000000, .user_offset = 100000, .app_start = 10000 };
static struct { u32 uid; u8 flags; } tc_apps[MAX_APPS];
static unsigned int tc_count;
static struct delayed_work flow_work, idle_work;
static bool idle_active;
static bool stopping;
static u64 idle_last;
static u32 idle_uid;

static int send_msg(struct genl_info *info, u8 cmd, u8 attr,
		    const void *data, size_t len, gfp_t gfp)
{
	struct sk_buff *skb;
	void *hdr;

	skb = genlmsg_new(nla_total_size(len), gfp);
	if (!skb)
		return -ENOMEM;
	if (info)
		hdr = genlmsg_put_reply(skb, info, &family, 0, cmd);
	else
		hdr = genlmsg_put(skb, 0, 0, &family, 0, cmd);
	if (!hdr || nla_put(skb, attr, len, data)) {
		nlmsg_free(skb);
		return -EMSGSIZE;
	}
	genlmsg_end(skb, hdr);
	return info ? genlmsg_reply(skb, info) :
		      genlmsg_multicast(&family, skb, 0, 0, gfp);
}

static struct app *lookup_app(u32 uid)
{
	struct app *app;

	hash_for_each_possible(apps, app, hash, uid)
		if (app->uid == uid)
			return app;
	return NULL;
}

static void free_app(struct app *app)
{
	struct flow *flow;
	struct hlist_node *tmp;
	int bkt;

	hash_for_each_safe(app->flows, bkt, tmp, flow, hash) {
		hash_del(&flow->hash);
		kfree(flow);
	}
	kfree(app);
}

static bool valid_app_request(const struct nlattr *attr)
{
	const struct app_request *r;

	if (!attr || nla_len(attr) < sizeof(*r))
		return false;
	r = nla_data(attr);
	return r->version == 1 && r->count <= MAX_APPS &&
	       nla_len(attr) == struct_size(r, uids, r->count);
}

/* Allocate an entire add request before publishing it to packet hooks. */
static int set_apps(struct sk_buff *skb, struct genl_info *info)
{
	const struct nlattr *a = info->attrs[1];
	const struct app_request *r;
	struct app *app, *next;
	struct hlist_node *tmp;
	LIST_HEAD(pending);
	unsigned int i, added = 0;
	int bkt, err = 0;

	if (!valid_app_request(a))
		return -EINVAL;
	r = nla_data(a);

	mutex_lock(&config_lock);
	switch (r->operation) {
	case ADD:
		for (i = 0; i < r->count; i++) {
			unsigned int j;

			if (lookup_app(r->uids[i]))
				continue;
			for (j = 0; j < i && r->uids[j] != r->uids[i]; j++)
				;
			if (j < i)
				continue;
			if (app_count + ++added > MAX_APPS) {
				err = -ENOSPC;
				break;
			}
			app = kzalloc(sizeof(*app), GFP_KERNEL);
			if (!app) {
				err = -ENOMEM;
				break;
			}
			app->uid = r->uids[i];
			list_add_tail(&app->pending, &pending);
		}
		if (err)
			break;
		spin_lock_bh(&data_lock);
		list_for_each_entry_safe(app, next, &pending, pending) {
			list_del(&app->pending);
			hash_add(apps, &app->hash, app->uid);
			WRITE_ONCE(app_count, app_count + 1);
		}
		spin_unlock_bh(&data_lock);
		if (added)
			schedule_delayed_work(&flow_work, 5 * HZ);
		break;
	case DELETE:
	case CLEAR:
		spin_lock_bh(&data_lock);
		hash_for_each_safe(apps, bkt, tmp, app, hash) {
			if (r->operation == DELETE) {
				for (i = 0; i < r->count && r->uids[i] != app->uid; i++)
					;
				if (i == r->count)
					continue;
			}
			hash_del(&app->hash);
			WRITE_ONCE(app_count, app_count - 1);
			list_add_tail(&app->pending, &pending);
		}
		spin_unlock_bh(&data_lock);
		break;
	default:
		err = -EINVAL;
	}
	mutex_unlock(&config_lock);
	list_for_each_entry_safe(app, next, &pending, pending) {
		list_del(&app->pending);
		free_app(app);
	}
	return err;
}

static void report_flows(struct work_struct *work)
{
	struct flow_report *r;
	struct hlist_node *tmp;
	struct app *app;
	struct flow *flow;
	int bkt, slot;

	mutex_lock(&config_lock);
	hash_for_each(apps, bkt, app, hash) {
		unsigned int count;

		spin_lock_bh(&data_lock);
		count = app->count;
		spin_unlock_bh(&data_lock);
		if (!count)
			continue;
		r = kvzalloc(struct_size(r, flows, count), GFP_KERNEL);
		if (!r)
			break;
		r->version = 1;
		r->uid = app->uid;
		spin_lock_bh(&data_lock);
		hash_for_each_safe(app->flows, slot, tmp, flow, hash) {
			if (r->count >= count)
				continue;
			r->flows[r->count++] = flow->data;
			hash_del(&flow->hash);
			app->count--;
			kfree(flow);
		}
		spin_unlock_bh(&data_lock);
		send_msg(NULL, FLOW_EVENT, 1, r, struct_size(r, flows, r->count), GFP_KERNEL);
		kvfree(r);
	}
	if (app_count)
		schedule_delayed_work(&flow_work, 5 * HZ);
	mutex_unlock(&config_lock);
}

/* Both event producers hold data_lock, preserving idle/active order even
 * when a packet arrives after the deadline and before the timer callback.
 */
static void idle_event(bool active, u64 when)
{
	struct idle_report report = { .label = "tc_high", .active = active,
				      .time_ns = when, .uid = idle_uid };

	send_msg(NULL, IDLE_EVENT, 1, &report, sizeof(report), GFP_ATOMIC);
}

static void idle_expire(u64 now)
{
	u64 end = idle_last + IDLE_SECS * NSEC_PER_SEC;

	if (idle_active && now >= end) {
		idle_active = false;
		idle_event(false, end);
	}
}

static void idle_timeout(struct work_struct *work)
{
	spin_lock_bh(&data_lock);
	idle_expire(ktime_get_boottime_ns());
	spin_unlock_bh(&data_lock);
}

static void idle_refresh(u32 uid)
{
	u64 now = ktime_get_boottime_ns();

	idle_expire(now);
	if (!idle_active) {
		idle_active = true;
		idle_uid = uid;
		idle_event(true, now);
	}
	idle_last = now;
	mod_delayed_work(system_wq, &idle_work, IDLE_SECS * HZ + 1);
}

static int set_tc(struct sk_buff *skb, struct genl_info *info)
{
	const struct nlattr *a = info->attrs[1];
	const struct tc_config *input;
	u32 reply[3] = {};

	spin_lock_bh(&data_lock);
	if (!a || nla_len(a) != sizeof(tc) || (input = nla_data(a))->enabled > 1)
		reply[1] = 3;
	else if (tc.enabled && input->enabled)
		reply[1] = 1;
	else if (input->enabled) {
		tc.mask = input->mask;
		tc.white_mark = input->white_mark;
		tc.black_mark = input->black_mark;
		tc.user_offset = input->user_offset;
		tc.app_start = input->app_start;
		WRITE_ONCE(tc.enabled, 1);
		idle_refresh(0);
	} else
		WRITE_ONCE(tc.enabled, 0);
	reply[0] = tc.enabled;
	spin_unlock_bh(&data_lock);
	return send_msg(info, TC_REPLY, 1, reply, sizeof(reply), GFP_KERNEL);
}

static int set_tc_app(struct sk_buff *skb, struct genl_info *info)
{
	const struct nlattr *a = info->attrs[1];
	const struct tc_app_request *r;
	unsigned int i;
	int ret = 0;

	if (!a || nla_len(a) != sizeof(*r))
		return -EINVAL;
	r = nla_data(a);
	if (r->flags > 15)
		return -EINVAL;
	spin_lock_bh(&data_lock);
	for (i = 0; i < tc_count && tc_apps[i].uid != r->uid; i++)
		;
	switch (r->operation) {
	case ADD:
		if (i == ARRAY_SIZE(tc_apps)) {
			ret = -ENOSPC;
			break;
		}
		if (i == tc_count) {
			tc_apps[i].uid = r->uid;
			tc_apps[i].flags = 0;
			tc_count++;
		}
		tc_apps[i].flags |= r->flags;
		break;
	case DELETE:
		if (i == tc_count)
			ret = -ENOENT;
		else if (!(tc_apps[i].flags &= ~r->flags)) {
			memmove(&tc_apps[i], &tc_apps[i + 1],
				(--tc_count - i) * sizeof(tc_apps[i]));
		}
		break;
	case CLEAR:
		tc_count = 0;
		break;
	default:
		ret = -EINVAL;
	}
	spin_unlock_bh(&data_lock);
	return ret;
}

static int dump_tc(struct sk_buff *skb, struct genl_info *info)
{
	struct tc_dump d = { .max_version = 1, .timeout = IDLE_SECS,
		.label = "tc_high", .iface = "wlan0", .iface_mask = { [0 ... 5] = 0xff } };
	struct { u32 version, count; u8 list[]; } *apps_dump;
	unsigned int count, i;
	u32 parts = 3;
	int ret;

	if (!info->attrs[1])
		return -EINVAL;
	apps_dump = kmalloc(sizeof(*apps_dump) + 5 * MAX_APPS, GFP_KERNEL);
	if (!apps_dump)
		return -ENOMEM;
	spin_lock_bh(&data_lock);
	d.config = tc;
	apps_dump->version = 1;
	count = apps_dump->count = tc_count;
	for (i = 0; i < count; i++) {
		memcpy(&apps_dump->list[i * 5], &tc_apps[i].uid, sizeof(u32));
		apps_dump->list[i * 5 + 4] = tc_apps[i].flags;
	}
	spin_unlock_bh(&data_lock);
	ret = send_msg(info, TC_REPLY, 3, &d, sizeof(d), GFP_KERNEL);
	if (!ret)
		ret = send_msg(info, TC_REPLY, 4, apps_dump, sizeof(*apps_dump) + count * 5, GFP_KERNEL);
	if (!ret)
		ret = send_msg(info, TC_REPLY, 2, &parts, sizeof(parts), GFP_KERNEL);
	kfree(apps_dump);
	return ret;
}

static int before_command(const struct genl_split_ops *ops, struct sk_buff *skb,
			  struct genl_info *info)
{
	return stopping ? -ESHUTDOWN : 0;
}

static const struct nla_policy policy[5] = {
	[1] = { .type = NLA_BINARY },
};

static const struct genl_ops ops[] = {
	{ .cmd = SET_APPS, .flags = GENL_ADMIN_PERM, .doit = set_apps },
	{ .cmd = SET_TC, .flags = GENL_ADMIN_PERM, .doit = set_tc },
	{ .cmd = SET_TC_APP, .flags = GENL_ADMIN_PERM, .doit = set_tc_app },
	{ .cmd = DUMP_TC, .flags = GENL_ADMIN_PERM, .doit = dump_tc },
};

static const struct genl_multicast_group groups[] = {
	{ .name = "minet_event", .flags = GENL_MCAST_CAP_NET_ADMIN },
};

static struct genl_family family = {
	.name = "minet_genl", .version = 1, .maxattr = ARRAY_SIZE(policy) - 1,
	.policy = policy, .ops = ops, .n_ops = ARRAY_SIZE(ops),
	.mcgrps = groups, .n_mcgrps = ARRAY_SIZE(groups), .module = THIS_MODULE,
	.resv_start_op = TC_REPLY + 1, .pre_doit = before_command,
};

static bool excluded_peer(__be32 a)
{
	return ipv4_is_private_10(a) || ipv4_is_private_172(a) ||
	       ipv4_is_private_192(a) || ipv4_is_loopback(a) ||
	       ipv4_is_linklocal_169(a) || ipv4_is_multicast(a) ||
	       ipv4_is_lbcast(a);
}

static bool get_tuple(struct sk_buff *skb, const struct nf_hook_state *s,
		      struct minet_tuple *t)
{
	int offset = skb_network_offset(skb);
	bool in = s->hook == NF_INET_LOCAL_IN;
	__be16 pair[2];
	const __be16 *ports;

	t->family = s->pf;
	if (s->pf == NFPROTO_IPV4) {
		struct iphdr buf;
		const struct iphdr *h = skb_header_pointer(skb, offset, sizeof(buf), &buf);

		if (!h || h->ihl < 5 || (h->frag_off & htons(IP_OFFSET)))
			return false;
		t->protocol = h->protocol;
		t->peer.s6_addr32[0] = in ? h->saddr : h->daddr;
		t->host.s6_addr32[0] = in ? h->daddr : h->saddr;
		if (excluded_peer(t->peer.s6_addr32[0]))
			return false;
		offset += h->ihl * 4;
	} else {
		struct ipv6hdr buf;
		const struct ipv6hdr *h = skb_header_pointer(skb, offset, sizeof(buf), &buf);

		if (!h)
			return false;
		t->protocol = h->nexthdr;
		t->peer = in ? h->saddr : h->daddr;
		t->host = in ? h->daddr : h->saddr;
		offset += sizeof(buf);
	}
	if (t->protocol != IPPROTO_TCP && t->protocol != IPPROTO_UDP)
		return false;
	ports = skb_header_pointer(skb, offset, sizeof(pair), pair);
	if (!ports)
		return false;
	t->peer_port = ntohs(ports[in ? 0 : 1]);
	t->host_port = ntohs(ports[in ? 1 : 0]);
	return true;
}

static bool packet_uid(struct sk_buff *skb, bool in, u32 *uid)
{
	struct sock *sk = skb_to_full_sk(skb);
	enum ip_conntrack_info ctinfo;
	struct nf_conn *ct = nf_ct_get(skb, &ctinfo);
	u64 saved;

	if (sk && sk_fullsock(sk) &&
	    (sk->sk_type == SOCK_STREAM || sk->sk_type == SOCK_DGRAM)) {
		*uid = __kuid_val(sk->sk_uid);
		if (!in && ct && ctinfo == IP_CT_NEW)
			WRITE_ONCE(ct->android_oem_data1, (u64)*uid + 1);
		return true;
	}
	if (!ct || (ctinfo != IP_CT_ESTABLISHED && ctinfo != IP_CT_ESTABLISHED_REPLY))
		return false;
	saved = READ_ONCE(ct->android_oem_data1);
	if (!saved || saved > U32_MAX)
		return false;
	*uid = saved - 1;
	return true;
}

static void account(struct app *app, const struct minet_tuple *t, u32 len, bool in)
{
	struct flow *flow;
	u32 key = jhash(&t->peer, sizeof(t->peer), t->peer_port);

	hash_for_each_possible(app->flows, flow, hash, key) {
		const struct minet_tuple *p = &flow->data.tuple;

		if (p->family == t->family && p->protocol == t->protocol &&
		    p->peer_port == t->peer_port && ipv6_addr_equal(&p->peer, &t->peer))
			goto update;
	}
	if (app->count >= MAX_FLOWS)
		return;
	flow = kzalloc(sizeof(*flow), GFP_ATOMIC);
	if (!flow)
		return;
	flow->data.tuple = *t;
	hash_add(app->flows, &flow->hash, key);
	app->count++;
update:
	if (in) {
		flow->data.rx_pkts++;
		flow->data.rx_bytes += len;
	} else {
		flow->data.tx_pkts++;
		flow->data.tx_bytes += len;
	}
}

static unsigned int hook(void *priv, struct sk_buff *skb, const struct nf_hook_state *s)
{
	bool in = s->hook == NF_INET_LOCAL_IN;
	struct minet_tuple tuple = {};
	struct app *app;
	unsigned int i;
	u32 uid;

	if (!READ_ONCE(app_count) && !READ_ONCE(tc.enabled))
		return NF_ACCEPT;
	if (!packet_uid(skb, in, &uid) || !get_tuple(skb, s, &tuple))
		return NF_ACCEPT;
	spin_lock_bh(&data_lock);
	if (tc.enabled && in && s->in && !strcmp(s->in->name, "wlan0")) {
		for (i = 0; i < tc_count; i++)
			if (tc_apps[i].uid == uid && (tc_apps[i].flags & 1)) {
				idle_refresh(uid);
				break;
			}
	}
	app = lookup_app(uid);
	if (app)
		account(app, &tuple, skb->len, in);
	spin_unlock_bh(&data_lock);
	return NF_ACCEPT;
}

static const struct nf_hook_ops hooks[] = {
	{ .hook = hook, .pf = NFPROTO_IPV4, .hooknum = NF_INET_LOCAL_IN, .priority = 1 },
	{ .hook = hook, .pf = NFPROTO_IPV4, .hooknum = NF_INET_LOCAL_OUT, .priority = -1 },
	{ .hook = hook, .pf = NFPROTO_IPV6, .hooknum = NF_INET_LOCAL_IN, .priority = 1 },
	{ .hook = hook, .pf = NFPROTO_IPV6, .hooknum = NF_INET_LOCAL_OUT, .priority = -1 },
};

static int pm_event(struct notifier_block *nb, unsigned long event, void *arg)
{
	if (event == PM_POST_SUSPEND) {
		u64 now, left;

		spin_lock_bh(&data_lock);
		now = ktime_get_boottime_ns();
		idle_expire(now);
		if (idle_active) {
			left = idle_last + IDLE_SECS * NSEC_PER_SEC - now;
			mod_delayed_work(system_wq, &idle_work, nsecs_to_jiffies(left) + 1);
		}
		spin_unlock_bh(&data_lock);
	}
	return NOTIFY_DONE;
}
static struct notifier_block pm_nb = { .notifier_call = pm_event };

static int __init minet_init(void)
{
	int ret;

	INIT_DELAYED_WORK(&flow_work, report_flows);
	INIT_DELAYED_WORK(&idle_work, idle_timeout);
	ret = register_pm_notifier(&pm_nb);
	if (ret)
		return ret;
	ret = nf_register_net_hooks(&init_net, hooks, ARRAY_SIZE(hooks));
	if (ret)
		goto pm;
	ret = genl_register_family(&family);
	if (!ret)
		return 0;
	nf_unregister_net_hooks(&init_net, hooks, ARRAY_SIZE(hooks));
pm:
	unregister_pm_notifier(&pm_nb);
	return ret;
}

static void __exit minet_exit(void)
{
	struct app *app;
	struct hlist_node *tmp;
	int bkt;

	/* Drain an in-flight command before cancelling work it may have queued.
	 * Keep the family alive for the final in-flight multicast producer.
	 */
	genl_lock();
	stopping = true;
	genl_unlock();
	nf_unregister_net_hooks(&init_net, hooks, ARRAY_SIZE(hooks));
	synchronize_net();
	unregister_pm_notifier(&pm_nb);
	cancel_delayed_work_sync(&flow_work);
	cancel_delayed_work_sync(&idle_work);
	genl_unregister_family(&family);
	hash_for_each_safe(apps, bkt, tmp, app, hash) {
		hash_del(&app->hash);
		free_app(app);
	}
}
module_init(minet_init);
module_exit(minet_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Xiaomi MiNet generic netlink network statistics");
