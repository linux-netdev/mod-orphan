// SPDX-License-Identifier: GPL-2.0-or-later
/*
 *
 * Copyright (C) Alan Cox GW4PTS (alan@lxorguk.ukuu.org.uk)
 * Copyright (C) Jonathan Naylor G4KLX (g4klx@g4klx.demon.co.uk)
 * Copyright (C) Tomi Manninen OH2BNS (oh2bns@sral.fi)
 * Copyright (C) Darryl Miles G7LED (dlm@g7led.demon.co.uk)
 * Copyright (C) Joerg Reuter DL1BKE (jreuter@yaina.de)
 * Copyright (C) Frederic Rible F1OAT (frible@teaser.fr)
 * Copyright (C) 2002 Ralf Baechle DO1GRB (ralf@gnu.org)
 */
#include <linux/errno.h>
#include <linux/types.h>
#include <linux/socket.h>
#include <linux/in.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/jiffies.h>
#include <linux/timer.h>
#include <linux/string.h>
#include <linux/sockios.h>
#include <linux/net.h>
#include <net/ax25.h>
#include <linux/inet.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <net/sock.h>
#include <linux/uaccess.h>
#include <linux/fcntl.h>
#include <linux/mm.h>
#include <linux/interrupt.h>

static void ax25_heartbeat_expiry(struct timer_list *);
static void ax25_t1timer_expiry(struct timer_list *);
static void ax25_t2timer_expiry(struct timer_list *);
static void ax25_t3timer_expiry(struct timer_list *);
static void ax25_idletimer_expiry(struct timer_list *);

void ax25_setup_timers(ax25_cb *ax25)
{
	timer_setup(&ax25->timer, ax25_heartbeat_expiry, 0);
	timer_setup(&ax25->t1timer, ax25_t1timer_expiry, 0);
	timer_setup(&ax25->t2timer, ax25_t2timer_expiry, 0);
	timer_setup(&ax25->t3timer, ax25_t3timer_expiry, 0);
	timer_setup(&ax25->idletimer, ax25_idletimer_expiry, 0);
}

/*
 *	A pending timer holds a reference on its connection, dropped when the
 *	timer is stopped or once its handler has run. The callers hold a
 *	reference of their own.
 */
static void ax25_arm_timer(ax25_cb *ax25, struct timer_list *timer,
			   unsigned long delay)
{
	/* The heartbeat still has to clean up a connection that is over */
	unsigned char last = timer == &ax25->timer ? AX25_OVER : AX25_LIVE;

	spin_lock_bh(&ax25->end_lock);
	if (ax25->end <= last && !mod_timer(timer, jiffies + delay))
		ax25_cb_hold(ax25);
	spin_unlock_bh(&ax25->end_lock);
}

static void ax25_stop_timer(ax25_cb *ax25, struct timer_list *timer)
{
	if (timer_delete(timer))
		ax25_cb_put(ax25);
}

static void ax25_stop_timer_sync(ax25_cb *ax25, struct timer_list *timer)
{
	if (timer_delete_sync(timer))
		ax25_cb_put(ax25);
}

/* Stop all the timers and wait for the handlers that are running */
void ax25_stop_timers_sync(ax25_cb *ax25)
{
	ax25_stop_timer_sync(ax25, &ax25->timer);
	ax25_stop_timer_sync(ax25, &ax25->t1timer);
	ax25_stop_timer_sync(ax25, &ax25->t2timer);
	ax25_stop_timer_sync(ax25, &ax25->t3timer);
	ax25_stop_timer_sync(ax25, &ax25->idletimer);
}

void ax25_start_heartbeat(ax25_cb *ax25)
{
	ax25_arm_timer(ax25, &ax25->timer, 5 * HZ);
}

void ax25_start_t1timer(ax25_cb *ax25)
{
	ax25_arm_timer(ax25, &ax25->t1timer, ax25->t1);
}

void ax25_start_t2timer(ax25_cb *ax25)
{
	ax25_arm_timer(ax25, &ax25->t2timer, ax25->t2);
}

void ax25_start_t3timer(ax25_cb *ax25)
{
	if (ax25->t3 > 0)
		ax25_arm_timer(ax25, &ax25->t3timer, ax25->t3);
	else
		ax25_stop_t3timer(ax25);
}

void ax25_start_idletimer(ax25_cb *ax25)
{
	if (ax25->idle > 0)
		ax25_arm_timer(ax25, &ax25->idletimer, ax25->idle);
	else
		ax25_stop_idletimer(ax25);
}

void ax25_stop_heartbeat(ax25_cb *ax25)
{
	ax25_stop_timer(ax25, &ax25->timer);
}

void ax25_stop_t1timer(ax25_cb *ax25)
{
	ax25_stop_timer(ax25, &ax25->t1timer);
}

void ax25_stop_t2timer(ax25_cb *ax25)
{
	ax25_stop_timer(ax25, &ax25->t2timer);
}

void ax25_stop_t3timer(ax25_cb *ax25)
{
	ax25_stop_timer(ax25, &ax25->t3timer);
}

void ax25_stop_idletimer(ax25_cb *ax25)
{
	ax25_stop_timer(ax25, &ax25->idletimer);
}

int ax25_t1timer_running(ax25_cb *ax25)
{
	return timer_pending(&ax25->t1timer);
}

unsigned long ax25_display_timer(struct timer_list *timer)
{
	long delta = timer->expires - jiffies;

	if (!timer_pending(timer))
		return 0;

	return max(0L, delta);
}

EXPORT_SYMBOL(ax25_display_timer);

static void ax25_heartbeat_expiry(struct timer_list *t)
{
	int proto = AX25_PROTO_STD_SIMPLEX;
	ax25_cb *ax25 = timer_container_of(ax25, t, timer);
	struct sock *sk;

	if (!ax25_enter(ax25, &sk))
		goto out;

	if (ax25->ax25_dev)
		proto = ax25->ax25_dev->values[AX25_VALUES_PROTOCOL];

	switch (proto) {
	case AX25_PROTO_STD_SIMPLEX:
	case AX25_PROTO_STD_DUPLEX:
		ax25_std_heartbeat_expiry(ax25);
		break;

#ifdef CONFIG_AX25_DAMA_SLAVE
	case AX25_PROTO_DAMA_SLAVE:
		if (ax25->ax25_dev->dama.slave)
			ax25_ds_heartbeat_expiry(ax25);
		else
			ax25_std_heartbeat_expiry(ax25);
		break;
#endif
	}

	ax25_leave(sk);
out:
	ax25_cb_put(ax25);
}

static void ax25_t1timer_expiry(struct timer_list *t)
{
	ax25_cb *ax25 = timer_container_of(ax25, t, t1timer);
	struct sock *sk;

	if (!ax25_enter(ax25, &sk))
		goto out;

	switch (ax25->ax25_dev->values[AX25_VALUES_PROTOCOL]) {
	case AX25_PROTO_STD_SIMPLEX:
	case AX25_PROTO_STD_DUPLEX:
		ax25_std_t1timer_expiry(ax25);
		break;

#ifdef CONFIG_AX25_DAMA_SLAVE
	case AX25_PROTO_DAMA_SLAVE:
		if (!ax25->ax25_dev->dama.slave)
			ax25_std_t1timer_expiry(ax25);
		break;
#endif
	}

	ax25_leave(sk);
out:
	ax25_cb_put(ax25);
}

static void ax25_t2timer_expiry(struct timer_list *t)
{
	ax25_cb *ax25 = timer_container_of(ax25, t, t2timer);
	struct sock *sk;

	if (!ax25_enter(ax25, &sk))
		goto out;

	switch (ax25->ax25_dev->values[AX25_VALUES_PROTOCOL]) {
	case AX25_PROTO_STD_SIMPLEX:
	case AX25_PROTO_STD_DUPLEX:
		ax25_std_t2timer_expiry(ax25);
		break;

#ifdef CONFIG_AX25_DAMA_SLAVE
	case AX25_PROTO_DAMA_SLAVE:
		if (!ax25->ax25_dev->dama.slave)
			ax25_std_t2timer_expiry(ax25);
		break;
#endif
	}

	ax25_leave(sk);
out:
	ax25_cb_put(ax25);
}

static void ax25_t3timer_expiry(struct timer_list *t)
{
	ax25_cb *ax25 = timer_container_of(ax25, t, t3timer);
	struct sock *sk;

	if (!ax25_enter(ax25, &sk))
		goto out;

	switch (ax25->ax25_dev->values[AX25_VALUES_PROTOCOL]) {
	case AX25_PROTO_STD_SIMPLEX:
	case AX25_PROTO_STD_DUPLEX:
		ax25_std_t3timer_expiry(ax25);
		break;

#ifdef CONFIG_AX25_DAMA_SLAVE
	case AX25_PROTO_DAMA_SLAVE:
		if (ax25->ax25_dev->dama.slave)
			ax25_ds_t3timer_expiry(ax25);
		else
			ax25_std_t3timer_expiry(ax25);
		break;
#endif
	}

	ax25_leave(sk);
out:
	ax25_cb_put(ax25);
}

static void ax25_idletimer_expiry(struct timer_list *t)
{
	ax25_cb *ax25 = timer_container_of(ax25, t, idletimer);
	struct sock *sk;

	if (!ax25_enter(ax25, &sk))
		goto out;

	switch (ax25->ax25_dev->values[AX25_VALUES_PROTOCOL]) {
	case AX25_PROTO_STD_SIMPLEX:
	case AX25_PROTO_STD_DUPLEX:
		ax25_std_idletimer_expiry(ax25);
		break;

#ifdef CONFIG_AX25_DAMA_SLAVE
	case AX25_PROTO_DAMA_SLAVE:
		if (ax25->ax25_dev->dama.slave)
			ax25_ds_idletimer_expiry(ax25);
		else
			ax25_std_idletimer_expiry(ax25);
		break;
#endif
	}

	ax25_leave(sk);
out:
	ax25_cb_put(ax25);
}
