// SPDX-License-Identifier: GPL-2.0
/*
 * Oplus virtual network device (ovnet) for Communication Sharing data plane.
 * Clean Linux 6.6 implementation matching Android/ColorOS netd & iproute2
 * (ovnet_link_util: bind/unbind, peerv4, peerv6) and /proc/sys/net/ovnet_dev.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/skbuff.h>
#include <linux/ip.h>
#include <linux/ipv6.h>
#include <linux/if_arp.h>
#include <linux/netfilter.h>
#include <linux/netfilter_netdev.h>
#include <linux/rtnetlink.h>
#include <linux/sysctl.h>
#include <linux/spinlock.h>
#include <linux/rcupdate.h>
#include <net/neighbour.h>
#include <net/rtnetlink.h>
#include <net/net_namespace.h>
#include <net/ipv6.h>

#define OVNET_MAX_IF_MAP 16
#define OVNET_PREFIX_MASK_V4 htonl(0xffffff00U)

enum {
	IFLA_OVNET_UNSPEC = 0,
	IFLA_OVNET_BIND_IF = 1,
	IFLA_OVNET_PEER_V4 = 2,
	IFLA_OVNET_PEER_V6 = 3,
	__IFLA_OVNET_MAX,
};

#define IFLA_OVNET_MAX (__IFLA_OVNET_MAX - 1)

struct ovnet_priv {
	u32 bind_ifindex;
	__be32 peer_v4;
	struct in6_addr peer_v6;
	struct net_device __rcu *bind_dev;
	struct nf_hook_ops nf_ops;
	bool hook_registered;
};

struct ovnet_if_pair {
	u32 ovnet_ifindex;
	u32 orig_ifindex;
};

static int numvnets = 3;
module_param(numvnets, int, 0);
MODULE_PARM_DESC(numvnets, "Number of ovnet devices");

static int s_enable = 1;
static int s_debug;
static struct ctl_table_header *s_ovnet_table_header;

static DEFINE_SPINLOCK(s_if_lock);
static struct ovnet_if_pair s_if_map[OVNET_MAX_IF_MAP];
static int s_used_count;

static struct rtnl_link_ops ovnet_link_ops;

static int update_ovnet_org_if(u32 orig_if, u32 ovnet_if)
{
	int i, empty_slot = -1;

	if (!orig_if || !ovnet_if)
		return -EINVAL;

	spin_lock_bh(&s_if_lock);
	for (i = 0; i < OVNET_MAX_IF_MAP; i++) {
		if (s_if_map[i].ovnet_ifindex == ovnet_if) {
			s_if_map[i].orig_ifindex = orig_if;
			spin_unlock_bh(&s_if_lock);
			if (s_debug)
				pr_info("OVNET: ifmap update ovnet=%u -> orig=%u\n",
					ovnet_if, orig_if);
			return 0;
		}
		if (s_if_map[i].orig_ifindex == orig_if) {
			s_if_map[i].ovnet_ifindex = ovnet_if;
			spin_unlock_bh(&s_if_lock);
			if (s_debug)
				pr_info("OVNET: ifmap2 update orig=%u -> ovnet=%u\n",
					orig_if, ovnet_if);
			return 0;
		}
		if (empty_slot < 0 && s_if_map[i].ovnet_ifindex == 0)
			empty_slot = i;
	}

	if (empty_slot >= 0) {
		s_if_map[empty_slot].ovnet_ifindex = ovnet_if;
		s_if_map[empty_slot].orig_ifindex = orig_if;
		s_used_count++;
		spin_unlock_bh(&s_if_lock);
		if (s_debug)
			pr_info("OVNET: ifmap insert slot=%d ovnet=%u orig=%u\n",
				empty_slot, ovnet_if, orig_if);
		return 0;
	}

	spin_unlock_bh(&s_if_lock);
	pr_warn("OVNET: unavailable position for new key-value\n");
	return -ENOSPC;
}

static void del_if_map_by_ovnet(u32 ovnet_if)
{
	int i;

	if (!ovnet_if)
		return;

	spin_lock_bh(&s_if_lock);
	for (i = 0; i < OVNET_MAX_IF_MAP; i++) {
		if (s_if_map[i].ovnet_ifindex == ovnet_if) {
			s_if_map[i].ovnet_ifindex = 0;
			s_if_map[i].orig_ifindex = 0;
			if (s_used_count > 0)
				s_used_count--;
			break;
		}
	}
	spin_unlock_bh(&s_if_lock);
}

static u32 lookup_ovnet_by_orig(u32 orig_if)
{
	u32 ovnet_if = 0;
	int i;

	spin_lock(&s_if_lock);
	for (i = 0; i < OVNET_MAX_IF_MAP; i++) {
		if (s_if_map[i].orig_ifindex == orig_if) {
			ovnet_if = s_if_map[i].ovnet_ifindex;
			break;
		}
	}
	spin_unlock(&s_if_lock);
	return ovnet_if;
}

static unsigned int ovnet_dev_ingress_hook(void *priv_arg,
					   struct sk_buff *skb,
					   const struct nf_hook_state *state)
{
	u32 ovnet_ifindex;
	struct net_device *ovnet_dev;
	struct ovnet_priv *priv;
	int ret;

	if (unlikely(s_debug))
		pr_info("OVNET: ingress hook enter skb_iif=%d proto=0x%04x\n",
			skb ? skb->skb_iif : -1,
			skb ? ntohs(skb->protocol) : 0);

	if (!s_enable || !skb || !skb->dev || !skb->skb_iif)
		return NF_ACCEPT;

	ovnet_ifindex = lookup_ovnet_by_orig(skb->skb_iif);
	if (!ovnet_ifindex)
		return NF_ACCEPT;

	rcu_read_lock();
	ovnet_dev = dev_get_by_index_rcu(dev_net(skb->dev), ovnet_ifindex);
	if (!ovnet_dev) {
		rcu_read_unlock();
		if (unlikely(s_debug))
			pr_info("OVNET: cannot find redirect device for %u\n",
				ovnet_ifindex);
		return NF_ACCEPT;
	}

	priv = netdev_priv(ovnet_dev);

	if (skb->protocol == htons(ETH_P_IP)) {
		const struct iphdr *iph;

		if (!pskb_may_pull(skb, sizeof(struct iphdr))) {
			rcu_read_unlock();
			return NF_ACCEPT;
		}
		iph = ip_hdr(skb);
		if (!iph || iph->saddr == 0 ||
		    iph->daddr == htonl(INADDR_BROADCAST) ||
		    (priv->peer_v4 &&
		     ((iph->saddr ^ priv->peer_v4) & OVNET_PREFIX_MASK_V4) == 0)) {
			if (unlikely(s_debug))
				pr_info("OVNET: recv v4 skb is local (%pI4 -> %pI4)\n",
					&iph->saddr, &iph->daddr);
			rcu_read_unlock();
			return NF_ACCEPT;
		}
	} else if (skb->protocol == htons(ETH_P_IPV6)) {
		const struct ipv6hdr *ip6h;

		if (ipv6_addr_any(&priv->peer_v6) ||
		    !pskb_may_pull(skb, sizeof(struct ipv6hdr))) {
			rcu_read_unlock();
			return NF_ACCEPT;
		}
		ip6h = ipv6_hdr(skb);
		if (!ip6h || ipv6_addr_any(&ip6h->saddr) ||
		    ipv6_addr_is_multicast(&ip6h->daddr) ||
		    (ipv6_addr_type(&ip6h->saddr) & IPV6_ADDR_LINKLOCAL) ||
		    memcmp(&ip6h->saddr, &priv->peer_v6, 8) == 0) {
			if (unlikely(s_debug))
				pr_info("OVNET: recv v6 skb is local\n");
			rcu_read_unlock();
			return NF_ACCEPT;
		}
	} else {
		rcu_read_unlock();
		return NF_ACCEPT;
	}

	skb->dev = ovnet_dev;
	skb->skb_iif = ovnet_dev->ifindex;
	ovnet_dev->stats.rx_packets++;
	ovnet_dev->stats.rx_bytes += skb->len;
	rcu_read_unlock();

	ret = netif_receive_skb_core(skb);
	if (unlikely(s_debug))
		pr_info("OVNET: netif_receive_skb_core return %d\n", ret);

	return NF_STOLEN;
}

static void ovnet_unregister_dev(struct net_device *dev)
{
	struct ovnet_priv *priv = netdev_priv(dev);
	struct net_device *bind_dev;

	ASSERT_RTNL();

	pr_info("OVNET: ovnet_unregister_dev %s, bind if %u\n",
		dev->name, priv->bind_ifindex);

	bind_dev = rcu_dereference_protected(priv->bind_dev,
					     lockdep_rtnl_is_held());
	if (!bind_dev) {
		pr_info("OVNET: bind_dev is null!\n");
		return;
	}

	RCU_INIT_POINTER(priv->bind_dev, NULL);

	if (priv->hook_registered) {
		pr_info("OVNET: unregister net hook! %s\n", bind_dev->name);
		nf_unregister_net_hook(dev_net(dev), &priv->nf_ops);
		priv->hook_registered = false;
	}
	memset(&priv->nf_ops, 0, sizeof(priv->nf_ops));

	synchronize_rcu();
	dev_put(bind_dev);
}

static int ovnet_register_dev(struct net_device *dev, u32 bind_if)
{
	struct ovnet_priv *priv = netdev_priv(dev);
	struct net_device *bind_dev;
	int ret;

	ASSERT_RTNL();

	pr_info("OVNET: register_dev %s -> ifindex %u\n", dev->name, bind_if);
	if (!bind_if)
		return -EINVAL;

	bind_dev = dev_get_by_index(dev_net(dev), bind_if);
	if (!bind_dev) {
		pr_err("OVNET: get dev failed for ifindex %u!\n", bind_if);
		return -ENODEV;
	}

	if (bind_dev == dev) {
		dev_put(bind_dev);
		return -ELOOP;
	}

	pr_info("OVNET: register_dev_ingress enter %s -> %s\n",
		dev->name, bind_dev->name);

	memset(&priv->nf_ops, 0, sizeof(priv->nf_ops));
	priv->nf_ops.hook = ovnet_dev_ingress_hook;
	priv->nf_ops.dev = bind_dev;
	priv->nf_ops.pf = NFPROTO_NETDEV;
	priv->nf_ops.hooknum = NF_NETDEV_INGRESS;
	priv->nf_ops.priority = 1;

	ret = nf_register_net_hook(dev_net(dev), &priv->nf_ops);
	if (ret) {
		pr_err("OVNET: nf_register_net_hook failed! %d\n", ret);
		memset(&priv->nf_ops, 0, sizeof(priv->nf_ops));
		dev_put(bind_dev);
		return ret;
	}

	priv->hook_registered = true;
	rcu_assign_pointer(priv->bind_dev, bind_dev);
	pr_info("OVNET: nf_register_net_hook succ (%s -> %s)\n",
		dev->name, bind_dev->name);
	return 0;
}

static int ovnet_init_dev(struct net_device *dev)
{
	pr_info("OVNET: ovnet_init_dev %s\n", dev->name);
	return 0;
}

static int ovnet_open(struct net_device *dev)
{
	pr_info("OVNET: device open %s\n", dev->name);
	netif_tx_start_all_queues(dev);
	return 0;
}

static int ovnet_close(struct net_device *dev)
{
	pr_info("OVNET: device close %s\n", dev->name);
	netif_tx_stop_all_queues(dev);
	return 0;
}

static int ovnet_validate_addr(struct net_device *dev)
{
	if (s_debug)
		pr_info("OVNET: ovnet_validate_addr %s\n", dev->name);
	return 0;
}

static netdev_tx_t ovnet_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct ovnet_priv *priv = netdev_priv(dev);
	struct net_device *bind_dev;
	int ret;

	if (unlikely(s_debug))
		pr_info("OVNET: ovnet_xmit start! if=%d proto=0x%04x len=%u netoff=%d\n",
			dev->ifindex, ntohs(skb->protocol), skb->len,
			skb_network_offset(skb));

	rcu_read_lock();
	bind_dev = rcu_dereference(priv->bind_dev);
	if (unlikely(!bind_dev)) {
		rcu_read_unlock();
		consume_skb(skb);
		dev->stats.tx_dropped++;
		if (unlikely(s_debug))
			pr_info("OVNET: cannot find out device! %d\n",
				dev->ifindex);
		return NETDEV_TX_OK;
	}

	if (skb->protocol == htons(ETH_P_IP)) {
		const struct iphdr *iph;
		__be32 dst;
		int net_off = skb_network_offset(skb);

		if (unlikely(net_off < 0 ||
			     net_off + (int)sizeof(struct iphdr) > (int)skb_headlen(skb))) {
			rcu_read_unlock();
			consume_skb(skb);
			dev->stats.tx_dropped++;
			return NETDEV_TX_OK;
		}

		iph = ip_hdr(skb);
		if (iph->daddr == htonl(INADDR_BROADCAST) ||
		    !priv->peer_v4 ||
		    ((iph->daddr ^ priv->peer_v4) & OVNET_PREFIX_MASK_V4) == 0) {
			if (unlikely(s_debug))
				pr_info("OVNET: warn: local v4 packet send to this device (%pI4)\n",
					&iph->daddr);
			dst = iph->daddr;
		} else {
			dev->stats.tx_packets++;
			dev->stats.tx_bytes += skb->len;
			dst = priv->peer_v4;
		}

		if (!bind_dev->header_ops && net_off > 0) {
			skb_pull_inline(skb, net_off);
			skb_reset_mac_header(skb);
		}

		skb->dev = bind_dev;
		ret = neigh_xmit(NEIGH_ARP_TABLE, bind_dev, &dst, skb);
		if (unlikely(s_debug))
			pr_info("OVNET: ovnet_xmit v4 skb %s return %d\n",
				bind_dev->name, ret);
	} else if (skb->protocol == htons(ETH_P_IPV6)) {
		const struct ipv6hdr *ip6h;
		struct in6_addr dst6;
		int net_off = skb_network_offset(skb);

		if (unlikely(ipv6_addr_any(&priv->peer_v6) || net_off < 0 ||
			     net_off + (int)sizeof(struct ipv6hdr) > (int)skb_headlen(skb))) {
			rcu_read_unlock();
			consume_skb(skb);
			dev->stats.tx_dropped++;
			return NETDEV_TX_OK;
		}

		ip6h = ipv6_hdr(skb);
		if (ipv6_addr_is_multicast(&ip6h->daddr) ||
		    (ipv6_addr_type(&ip6h->daddr) & IPV6_ADDR_LINKLOCAL) ||
		    memcmp(&ip6h->daddr, &priv->peer_v6, 8) == 0) {
			dst6 = ip6h->daddr;
		} else {
			dev->stats.tx_packets++;
			dev->stats.tx_bytes += skb->len;
			dst6 = priv->peer_v6;
		}

		if (!bind_dev->header_ops && net_off > 0) {
			skb_pull_inline(skb, net_off);
			skb_reset_mac_header(skb);
		}

		skb->dev = bind_dev;
		ret = neigh_xmit(NEIGH_ND_TABLE, bind_dev, &dst6, skb);
		if (unlikely(s_debug))
			pr_info("OVNET: ovnet_xmit v6 skb %s return %d\n",
				bind_dev->name, ret);
	} else {
		if (unlikely(s_debug))
			pr_info("OVNET: ovnet_xmit protocol not support 0x%04x\n",
				ntohs(skb->protocol));
		consume_skb(skb);
	}

	rcu_read_unlock();
	return NETDEV_TX_OK;
}

static const struct net_device_ops ovnet_netdev_ops = {
	.ndo_init = ovnet_init_dev,
	.ndo_open = ovnet_open,
	.ndo_stop = ovnet_close,
	.ndo_start_xmit = ovnet_xmit,
	.ndo_validate_addr = ovnet_validate_addr,
};

static void ovnet_dev_free(struct net_device *dev)
{
	pr_info("OVNET: ovnet_dev_free %s\n", dev->name);
}

static void ovnet_setup(struct net_device *dev)
{
	netdev_features_t feat = NETIF_F_SG | NETIF_F_FRAGLIST |
				 NETIF_F_GSO_SOFTWARE | NETIF_F_HW_CSUM |
				 NETIF_F_HIGHDMA;

	pr_info("OVNET: ovnet_setup %s\n", dev->name);

	dev->netdev_ops = &ovnet_netdev_ops;
	ether_setup(dev);

	dev->tx_queue_len = 500;
	dev->flags |= IFF_POINTOPOINT | IFF_NOARP;
	dev->priv_flags &= ~(IFF_XMIT_DST_RELEASE | IFF_TX_SKB_SHARING |
			     IFF_XMIT_DST_RELEASE_PERM);

	dev->features |= feat | NETIF_F_LLTX;
	dev->hw_features |= feat;
	dev->vlan_features |= feat;
	dev->hw_enc_features |= feat;

	eth_hw_addr_random(dev);

	dev->needs_free_netdev = true;
	dev->priv_destructor = ovnet_dev_free;
}

static const struct nla_policy ovnet_nl_policy[IFLA_OVNET_MAX + 1] = {
	[IFLA_OVNET_BIND_IF] = { .type = NLA_U32 },
	[IFLA_OVNET_PEER_V4] = { .type = NLA_U32 },
	[IFLA_OVNET_PEER_V6] = { .len = sizeof(struct in6_addr) },
};

static int ovnet_validate(struct nlattr *tb[], struct nlattr *data[],
			  struct netlink_ext_ack *extack)
{
	if (s_debug)
		pr_info("OVNET: ovnet_validate %p %p %p\n", tb, data, extack);
	return 0;
}

static int ovnet_newlink(struct net *src_net, struct net_device *dev,
			 struct nlattr *tb[], struct nlattr *data[],
			 struct netlink_ext_ack *extack)
{
	struct ovnet_priv *priv = netdev_priv(dev);
	int ret;

	pr_info("OVNET: ovnet_newlink %s %p %p %p\n", dev->name, tb, data, extack);

	ret = register_netdevice(dev);
	if (ret) {
		pr_err("OVNET: register_netdevice failed! %d\n", ret);
		return ret;
	}
	pr_info("OVNET: register_netdevice succ! ifindex=%d\n", dev->ifindex);

	if (!data)
		return 0;

	if (data[IFLA_OVNET_BIND_IF]) {
		u32 bind_if = nla_get_u32(data[IFLA_OVNET_BIND_IF]);

		pr_info("OVNET: recv bind param %u\n", bind_if);
		priv->bind_ifindex = bind_if;
		if (bind_if) {
			ret = ovnet_register_dev(dev, bind_if);
			if (ret) {
				pr_err("OVNET: ovnet_register_dev failed! %d\n", ret);
				priv->bind_ifindex = 0;
				return ret;
			}
			update_ovnet_org_if(bind_if, dev->ifindex);
		}
	}

	if (data[IFLA_OVNET_PEER_V4]) {
		priv->peer_v4 = nla_get_in_addr(data[IFLA_OVNET_PEER_V4]);
		pr_info("OVNET: recv peer v4 addr %pI4\n", &priv->peer_v4);
	}

	if (data[IFLA_OVNET_PEER_V6]) {
		memcpy(&priv->peer_v6, nla_data(data[IFLA_OVNET_PEER_V6]),
		       sizeof(priv->peer_v6));
		pr_info("OVNET: recv peer v6 addr %pI6c\n", &priv->peer_v6);
	}

	return 0;
}

static int ovnet_changelink(struct net_device *dev, struct nlattr *tb[],
			    struct nlattr *data[],
			    struct netlink_ext_ack *extack)
{
	struct ovnet_priv *priv = netdev_priv(dev);

	pr_info("OVNET: ovnet_changelink %s %p %p %p\n", dev->name, tb, data, extack);
	if (!data)
		return 0;

	if (data[IFLA_OVNET_BIND_IF]) {
		u32 new_if = nla_get_u32(data[IFLA_OVNET_BIND_IF]);

		if (new_if != priv->bind_ifindex) {
			pr_info("OVNET: change bind if %u -> %u\n",
				priv->bind_ifindex, new_if);
			del_if_map_by_ovnet(dev->ifindex);
			ovnet_unregister_dev(dev);
			priv->bind_ifindex = new_if;
			if (new_if) {
				if (ovnet_register_dev(dev, new_if) == 0)
					update_ovnet_org_if(new_if, dev->ifindex);
				else
					priv->bind_ifindex = 0;
			}
		}
	}

	if (data[IFLA_OVNET_PEER_V4]) {
		priv->peer_v4 = nla_get_in_addr(data[IFLA_OVNET_PEER_V4]);
		pr_info("OVNET: recv peer v4 addr %pI4\n", &priv->peer_v4);
	}

	if (data[IFLA_OVNET_PEER_V6]) {
		memcpy(&priv->peer_v6, nla_data(data[IFLA_OVNET_PEER_V6]),
		       sizeof(priv->peer_v6));
		pr_info("OVNET: recv peer v6 addr %pI6c\n", &priv->peer_v6);
	}

	return 0;
}

static void ovnet_dellink(struct net_device *dev, struct list_head *head)
{
	struct ovnet_priv *priv = netdev_priv(dev);

	pr_info("OVNET: ovnet_dellink %s\n", dev->name);
	del_if_map_by_ovnet(dev->ifindex);
	ovnet_unregister_dev(dev);
	priv->bind_ifindex = 0;
	unregister_netdevice_queue(dev, head);
}

static size_t ovnet_get_size(const struct net_device *dev)
{
	return nla_total_size(sizeof(u32)) +
	       nla_total_size(sizeof(u32)) +
	       nla_total_size(sizeof(struct in6_addr));
}

static int ovnet_fillinfo(struct sk_buff *skb, const struct net_device *dev)
{
	const struct ovnet_priv *priv = netdev_priv(dev);

	if (nla_put_u32(skb, IFLA_OVNET_BIND_IF, priv->bind_ifindex))
		return -EMSGSIZE;
	if (nla_put_in_addr(skb, IFLA_OVNET_PEER_V4, priv->peer_v4))
		return -EMSGSIZE;
	if (!ipv6_addr_any(&priv->peer_v6)) {
		if (nla_put_in6_addr(skb, IFLA_OVNET_PEER_V6, &priv->peer_v6))
			return -EMSGSIZE;
	}
	return 0;
}

static struct rtnl_link_ops ovnet_link_ops __read_mostly = {
	.kind = "ovnet",
	.priv_size = sizeof(struct ovnet_priv),
	.setup = ovnet_setup,
	.maxtype = IFLA_OVNET_MAX,
	.policy = ovnet_nl_policy,
	.validate = ovnet_validate,
	.newlink = ovnet_newlink,
	.changelink = ovnet_changelink,
	.dellink = ovnet_dellink,
	.get_size = ovnet_get_size,
	.fill_info = ovnet_fillinfo,
};

static int ovnet_netdev_event(struct notifier_block *nb, unsigned long event,
			      void *ptr)
{
	struct net_device *event_dev = netdev_notifier_info_to_dev(ptr);
	struct net_device *dev;

	if (event != NETDEV_UNREGISTER)
		return NOTIFY_DONE;

	for_each_netdev(dev_net(event_dev), dev) {
		if (dev->rtnl_link_ops == &ovnet_link_ops) {
			struct ovnet_priv *priv = netdev_priv(dev);
			struct net_device *bdev;

			bdev = rcu_dereference_protected(priv->bind_dev,
							 lockdep_rtnl_is_held());
			if (bdev == event_dev) {
				pr_info("OVNET: bound dev %s unregistering, detaching %s\n",
					event_dev->name, dev->name);
				del_if_map_by_ovnet(dev->ifindex);
				ovnet_unregister_dev(dev);
				priv->bind_ifindex = 0;
			}
		}
	}

	return NOTIFY_DONE;
}

static struct notifier_block ovnet_netdev_notifier = {
	.notifier_call = ovnet_netdev_event,
};

static struct ctl_table s_ovnet_dev_sysctl_table[] = {
	{
		.procname = "debug",
		.data = &s_debug,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{
		.procname = "enable",
		.data = &s_enable,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{ }
};

static int __init ovnet_init_one(void)
{
	struct net_device *dev;
	int err;

	dev = alloc_netdev(sizeof(struct ovnet_priv), "ovnet%d",
			   NET_NAME_UNKNOWN, ovnet_setup);
	if (!dev)
		return -ENOMEM;

	dev->rtnl_link_ops = &ovnet_link_ops;
	err = register_netdevice(dev);
	if (err < 0)
		free_netdev(dev);
	return err;
}

static int __init ovnet_dev_init(void)
{
	int i, err;

	pr_info("OVNET: ovnet_dev_init...\n");

	err = register_netdevice_notifier(&ovnet_netdev_notifier);
	if (err)
		return err;

	rtnl_lock();
	err = __rtnl_link_register(&ovnet_link_ops);
	if (err < 0) {
		pr_err("OVNET: rtnl_link_register failed! %d\n", err);
		rtnl_unlock();
		unregister_netdevice_notifier(&ovnet_netdev_notifier);
		return err;
	}

	for (i = 0; i < numvnets && !err; i++) {
		err = ovnet_init_one();
		if (err < 0)
			pr_err("OVNET: init default ovnet device failed! %d\n", err);
	}

	if (err < 0)
		__rtnl_link_unregister(&ovnet_link_ops);
	rtnl_unlock();

	if (err < 0) {
		unregister_netdevice_notifier(&ovnet_netdev_notifier);
		return err;
	}

	s_ovnet_table_header = register_net_sysctl(&init_net, "net/ovnet_dev",
						   s_ovnet_dev_sysctl_table);
	if (!s_ovnet_table_header)
		pr_warn("OVNET: register_net_sysctl failed\n");

	return 0;
}

static void __exit ovnet_dev_fini(void)
{
	pr_info("OVNET: ovnet_dev_fini...\n");
	if (s_ovnet_table_header) {
		unregister_net_sysctl_table(s_ovnet_table_header);
		s_ovnet_table_header = NULL;
	}
	rtnl_link_unregister(&ovnet_link_ops);
	unregister_netdevice_notifier(&ovnet_netdev_notifier);
}

module_init(ovnet_dev_init);
module_exit(ovnet_dev_fini);

MODULE_LICENSE("GPL");
MODULE_ALIAS_RTNL_LINK("ovnet");
MODULE_DESCRIPTION("Oplus virtual network device (ovnet) for Linux 6.6");
