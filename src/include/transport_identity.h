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
 * @file transport_identity.h
 * @brief Who is at the far end of a connection, as its transport vouches
 *
 * Some transports authenticate the machine at the other end, not just the
 * user a call is made for: Tailscale knows the tailnet node a connection
 * comes from (and RPC-over-TLS with client certificates could know the
 * certificate). When one does, NFSv4 state is bound to that machine: a client
 * ID, its sessions and its stateids can only be used from the machine that
 * created them. This is what SP4_MACH_CRED does, but enforced by the server
 * without the client asking for it, and over AUTH_SYS.
 *
 * Only Tailscale identity provides a transport identity for now; a new
 * source adds a kind, fills it in transport_id_get() and turns
 * transport_id_binding() on.
 */

#ifndef TRANSPORT_IDENTITY_H
#define TRANSPORT_IDENTITY_H

#include "config.h"

#ifdef USE_TAILSCALE_IDENTITY
#define USE_TRANSPORT_IDENTITY 1
#endif

#ifdef USE_TRANSPORT_IDENTITY

#include <stdbool.h>
#include <string.h>
#include "gsh_rpc.h"

enum transport_id_kind {
	TRANSPORT_ID_NONE = 0, /**< the transport vouches for no one */
	TRANSPORT_ID_TAILSCALE, /**< a tailnet node, by its stable ID */
};

/** Longest transport identity */
#define TRANSPORT_ID_MAX 64

struct transport_id {
	enum transport_id_kind kind;
	char id[TRANSPORT_ID_MAX];
};

/**
 * @brief Whether NFSv4 state is bound to the transport identity.
 *
 * When it is, every NFSv4 call comes over a transport that vouches for its
 * machine. The source must refuse to start with NFSv3 or NFSv4.0 on: their
 * state (NLM locks, NFSv4.0 lock and open owners) is not tied to a session.
 */
bool transport_id_binding(void);

/** @brief Fill tid with the identity of the machine at the far end of xprt */
void transport_id_get(SVCXPRT *xprt, struct transport_id *tid);

static inline bool transport_id_equal(const struct transport_id *a,
				      const struct transport_id *b)
{
	return a->kind == b->kind && strcmp(a->id, b->id) == 0;
}

#endif /* USE_TRANSPORT_IDENTITY */
#endif /* TRANSPORT_IDENTITY_H */
