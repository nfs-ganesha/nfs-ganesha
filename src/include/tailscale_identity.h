/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * vim:noexpandtab:shiftwidth=8:tabstop=8:
 *
 * Copyright 2026 Evan Champion <evan.champion31@gmail.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * as published by the Free Software Foundation; either version 3 of
 * the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA
 * 02110-1301 USA
 */

/**
 * @file tailscale_identity.h
 * @brief Tailnet identity in place of AUTH_SYS credentials
 *
 * With Tailscale identity on, the uid, gid and groups of every call from a
 * tailnet peer come from an identity map keyed by who owns the peer's node
 * (or by its tags), as tailscaled reports it, whatever the client sent.
 */

#ifndef TAILSCALE_IDENTITY_H
#define TAILSCALE_IDENTITY_H

#include "config.h"

#ifdef USE_TAILSCALE_IDENTITY

#include <stdbool.h>
#include <stdint.h>
#include "gsh_rpc.h"
#include "config_parsing.h"
#include "transport_identity.h"

struct tailscale_param {
	/** Map tailnet peers' identities to credentials */
	bool enable;
	/** tailscaled's LocalAPI socket */
	char *socket;
	/** The identity map, a JSON file */
	char *identity_map;
	/** Seconds between checks of the identity map, 0 for none */
	uint32_t reload_interval;
	/** Seconds to wait for tailscaled to identify a peer */
	uint32_t whois_timeout;
};

/** What to do with a call, from tailscale_authenticate() */
enum tailscale_verdict {
	TAILSCALE_OK, /**< go on with the call */
	TAILSCALE_REFUSE, /**< refuse it with the auth_stat given */
	TAILSCALE_DROP, /**< close the connection, so the client retries */
	TAILSCALE_WAIT, /**< the peer is still being identified: the call is
			     suspended, and resumed with the callback given */
};

extern struct tailscale_param tailscale_param;
extern struct config_block tailscale_param_blk;

struct tailscale_peer;

int tailscale_init(void);
void tailscale_start(void);
void tailscale_reload_map(void);
struct tailscale_peer *tailscale_peer_alloc(void);
void tailscale_peer_free(struct tailscale_peer *peer);
void tailscale_peer_start(SVCXPRT *xprt);

/** AUTH_NONE and AUTH_SYS, whose credentials are replaced, are the only
 *  flavors served with Tailscale identity on. */
static inline bool tailscale_flavor_ok(uint32_t flavor)
{
	return flavor == AUTH_NONE || flavor == AUTH_SYS;
}

bool tailscale_remote_addr_ok(SVCXPRT *xprt);
enum tailscale_verdict tailscale_authenticate(struct svc_req *req,
					      svc_req_fun_t resume,
					      enum auth_stat *why);
/** The tailnet node at the far end of xprt, by its stable ID */
void tailscale_transport_id(SVCXPRT *xprt, struct transport_id *tid);

#endif /* USE_TAILSCALE_IDENTITY */
#endif /* TAILSCALE_IDENTITY_H */
