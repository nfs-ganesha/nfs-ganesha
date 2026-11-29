// SPDX-License-Identifier: LGPL-3.0-or-later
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
 * @file transport_identity.c
 * @brief Binding NFSv4 state to the machine a transport vouches for
 */

#include "config.h"
#include "transport_identity.h"

#ifdef USE_TRANSPORT_IDENTITY

#include "tailscale_identity.h"

bool transport_id_binding(void)
{
#ifdef USE_TAILSCALE_IDENTITY
	if (tailscale_param.enable)
		return true;
#endif
	return false;
}

void transport_id_get(SVCXPRT *xprt, struct transport_id *tid)
{
	memset(tid, 0, sizeof(*tid));
#ifdef USE_TAILSCALE_IDENTITY
	if (tailscale_param.enable)
		tailscale_transport_id(xprt, tid);
#endif
}

#endif /* USE_TRANSPORT_IDENTITY */
