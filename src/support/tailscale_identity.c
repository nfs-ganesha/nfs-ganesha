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
 * @file tailscale_identity.c
 * @brief Tailnet identity in place of AUTH_SYS credentials
 *
 * Ganesha is reached only over the tailnet, through a kernel-mode tailscaled
 * on the same host (or in the same pod): Interface_Name binds its listeners to
 * the tailscale interface, so each connection's peer address is the tailnet
 * address of the node at the other end, since WireGuard only accepts a packet
 * from the node that owns its source address. When a connection is accepted,
 * tailscaled's LocalAPI is asked who that node is, and every call on it is
 * given the uid, gid and groups that the identity map assigns to the node's
 * owner (or to its tags), whatever credentials the client sent.
 *
 * The identity map is the users file of the tailscale-nfs-proxy, which takes
 * the layout of the sambacc users file:
 *
 *	{
 *	  "users": [
 *	    {"name": "alice", "uid": 1001, "gid": 1001,
 *	     "identities": ["alice@example.com"]},
 *	    {"name": "backup", "uid": 1100, "gid": 1100,
 *	     "identities": ["tag:backup"]}
 *	  ],
 *	  "groups": [
 *	    {"name": "backups", "gid": 2001, "members": ["alice", "backup"]}
 *	  ]
 *	}
 *
 * A node owned by a user is identified by the owner's login name; a tagged
 * node by its tags, tried in order. uid 0 and gid 0 are refused.
 */

#include "config.h"

#include <assert.h>
#include <errno.h>
#include <ifaddrs.h>
#include <inttypes.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <jansson.h>

#include "log.h"
#include "abstract_mem.h"
#include "abstract_atomic.h"
#include "common_utils.h"
#include "delayed_exec.h"
#include "fridgethr.h"
#include "gsh_config.h"
#include "gsh_list.h"
#include "xprt_handler.h"
#include "tailscale_identity.h"

/** Largest LocalAPI reply read; a whois reply is a few KiB. */
#define TS_MAX_REPLY (1024 * 1024)
/** Largest identity map read. */
#define TS_MAX_MAP (16 * 1024 * 1024)
/** Longest identity shown in the logs. */
#define TS_MAX_IDENT 512

struct tailscale_param tailscale_param;

static struct config_item tailscale_items[] = {
	CONF_ITEM_BOOL("Enable", false, tailscale_param, enable),
	CONF_ITEM_PATH("Socket", 1, MAXPATHLEN,
		       "/var/run/tailscale/tailscaled.sock", tailscale_param,
		       socket),
	CONF_ITEM_PATH("Identity_Map", 1, MAXPATHLEN,
		       "/etc/ganesha/tailscale-users.json", tailscale_param,
		       identity_map),
	CONF_ITEM_UI32("Reload_Interval", 0, 86400, 30, tailscale_param,
		       reload_interval),
	CONF_ITEM_UI32("Whois_Timeout", 1, 60, 5, tailscale_param,
		       whois_timeout),
	CONFIG_EOL
};

struct config_block tailscale_param_blk = {
	.dbus_interface_name = "org.ganesha.nfsd.config.tailscale",
	.blk_desc.name = "TAILSCALE",
	.blk_desc.type = CONFIG_BLOCK,
	.blk_desc.flags = CONFIG_UNIQUE,
	.blk_desc.u.blk.init = noop_conf_init,
	.blk_desc.u.blk.params = tailscale_items,
	.blk_desc.u.blk.commit = noop_conf_commit,
	.mem_comp = MEM_COMP_CONFIG
};

/*
 * The identity map
 */

struct ts_user {
	const char *name;
	uid_t uid;
	gid_t gid;
	unsigned int ngids;
	gid_t gids[NGRPS];
};

struct ts_identity {
	const char *id;
	struct ts_user *user;
};

/** A loaded map. It never changes; a reload builds a new one. Its strings
 *  belong to root. */
struct ts_map {
	json_t *root;
	struct ts_user *users;
	size_t nusers;
	struct ts_identity *ids;
	size_t nids;
};

static pthread_rwlock_t ts_map_lock;
static struct ts_map *ts_map;
/** Bumped on every map change, so connections know to look their user up
 *  again. 0 means no map has been loaded. */
static uint64_t ts_map_gen;

/** Serialises reloads, which come from SIGHUP and the reload timer. */
static pthread_mutex_t ts_reload_mtx = PTHREAD_MUTEX_INITIALIZER;
/** The contents of the map file at the last reload, loaded or not, so an
 *  unchanged file is not parsed again and a bad one is reported once. */
static char *ts_last_raw;
static size_t ts_last_len;

/** Identifies peers away from the worker threads. */
static struct fridgethr *ts_fridge;
/** Most peers being identified at once; the rest queue. */
#define TS_FRIDGE_THREADS 8

static void ts_free_map(struct ts_map *m)
{
	if (m == NULL)
		return;
	gsh_free(m->users, MEM_COMP_IDMAPPER);
	gsh_free(m->ids, MEM_COMP_IDMAPPER);
	json_decref(m->root);
	gsh_free(m, MEM_COMP_IDMAPPER);
}

/** Refuses keys other than the ones listed, as the proxy does, so a typo is
 *  not silently ignored. */
static bool ts_only_keys(json_t *obj, const char *const *keys, const char *what,
			 char *err, size_t errlen)
{
	const char *key;
	json_t *value;

	json_object_foreach(obj, key, value)
	{
		const char *const *k;

		for (k = keys; *k != NULL; k++)
			if (strcmp(key, *k) == 0)
				break;
		if (*k == NULL) {
			snprintf(err, errlen, "%s: unknown field \"%s\"", what,
				 key);
			return false;
		}
	}
	return true;
}

/** A uid or gid: not 0 (root is never handed out) and not -1 (which AUTH_SYS
 *  refuses). */
static bool ts_get_id(json_t *obj, const char *key, uint32_t *out,
		      const char *what, char *err, size_t errlen)
{
	json_t *v = json_object_get(obj, key);
	json_int_t i;

	if (!json_is_integer(v)) {
		snprintf(err, errlen, "%s: %s must be an integer", what, key);
		return false;
	}
	i = json_integer_value(v);
	if (i <= 0 || i >= (json_int_t)UINT32_MAX) {
		snprintf(err, errlen, "%s: %s %lld is not allowed", what, key,
			 (long long)i);
		return false;
	}
	*out = (uint32_t)i;
	return true;
}

static const char *ts_get_name(json_t *obj, const char *what, char *err,
			       size_t errlen)
{
	const char *s = json_string_value(json_object_get(obj, "name"));

	if (s == NULL || s[0] == '\0') {
		snprintf(err, errlen, "%s with no name", what);
		return NULL;
	}
	return s;
}

static struct ts_user *ts_find_user(struct ts_map *m, const char *name)
{
	size_t i;

	for (i = 0; i < m->nusers; i++)
		if (strcmp(m->users[i].name, name) == 0)
			return &m->users[i];
	return NULL;
}

static struct ts_map *ts_parse_map(const char *raw, size_t len, char *err,
				   size_t errlen)
{
	static const char *const top_keys[] = { "users", "groups", NULL };
	static const char *const user_keys[] = { "name", "uid", "gid",
						 "identities", NULL };
	static const char *const group_keys[] = { "name", "gid", "members",
						  NULL };
	json_error_t jerr;
	json_t *root, *users, *groups, *u, *g;
	struct ts_map *m;
	size_t i, j, k, nids = 0;
	char what[TS_MAX_IDENT];

	root = json_loadb(raw, len, JSON_REJECT_DUPLICATES, &jerr);
	if (root == NULL) {
		snprintf(err, errlen, "line %d column %d: %s", jerr.line,
			 jerr.column, jerr.text);
		return NULL;
	}

	m = gsh_calloc(1, sizeof(*m), MEM_COMP_IDMAPPER);
	m->root = root;

	if (!json_is_object(root)) {
		snprintf(err, errlen, "not a JSON object");
		goto fail;
	}
	if (!ts_only_keys(root, top_keys, "map", err, errlen))
		goto fail;

	users = json_object_get(root, "users");
	groups = json_object_get(root, "groups");
	if (!json_is_array(users)) {
		snprintf(err, errlen, "\"users\" must be a list");
		goto fail;
	}
	if (groups != NULL && !json_is_array(groups)) {
		snprintf(err, errlen, "\"groups\" must be a list");
		goto fail;
	}

	json_array_foreach(users, i, u)
	{
		json_t *ids = json_object_get(u, "identities");

		if (json_is_array(ids))
			nids += json_array_size(ids);
	}
	m->users = gsh_calloc(json_array_size(users) + 1,
			      sizeof(struct ts_user), MEM_COMP_IDMAPPER);
	m->ids = gsh_calloc(nids + 1, sizeof(struct ts_identity),
			    MEM_COMP_IDMAPPER);

	json_array_foreach(users, i, u)
	{
		struct ts_user *usr = &m->users[m->nusers];
		json_t *ids, *id;
		uint32_t uid, gid;

		if (!json_is_object(u)) {
			snprintf(err, errlen, "user %zu is not an object", i);
			goto fail;
		}
		usr->name = ts_get_name(u, "user", err, errlen);
		if (usr->name == NULL)
			goto fail;
		snprintf(what, sizeof(what), "user \"%s\"", usr->name);
		if (!ts_only_keys(u, user_keys, what, err, errlen))
			goto fail;
		if (ts_find_user(m, usr->name) != NULL) {
			snprintf(err, errlen, "%s listed twice", what);
			goto fail;
		}
		if (!ts_get_id(u, "uid", &uid, what, err, errlen) ||
		    !ts_get_id(u, "gid", &gid, what, err, errlen))
			goto fail;
		usr->uid = uid;
		usr->gid = gid;

		ids = json_object_get(u, "identities");
		if (!json_is_array(ids) || json_array_size(ids) == 0) {
			snprintf(err, errlen, "%s has no identities", what);
			goto fail;
		}
		json_array_foreach(ids, j, id)
		{
			const char *s = json_string_value(id);

			if (s == NULL || s[0] == '\0') {
				snprintf(err, errlen, "%s: empty identity",
					 what);
				goto fail;
			}
			for (k = 0; k < m->nids; k++) {
				if (strcmp(m->ids[k].id, s) == 0) {
					snprintf(
						err, errlen,
						"identity \"%s\" maps to both \"%s\" and \"%s\"",
						s, m->ids[k].user->name,
						usr->name);
					goto fail;
				}
			}
			m->ids[m->nids].id = s;
			m->ids[m->nids].user = usr;
			m->nids++;
		}
		m->nusers++;
	}

	json_array_foreach(groups, i, g)
	{
		const char *name;
		json_t *members, *member;
		uint32_t gid;

		if (!json_is_object(g)) {
			snprintf(err, errlen, "group %zu is not an object", i);
			goto fail;
		}
		name = ts_get_name(g, "group", err, errlen);
		if (name == NULL)
			goto fail;
		snprintf(what, sizeof(what), "group \"%s\"", name);
		if (!ts_only_keys(g, group_keys, what, err, errlen))
			goto fail;
		for (j = 0; j < i; j++) {
			const char *other = json_string_value(json_object_get(
				json_array_get(groups, j), "name"));

			if (other != NULL && strcmp(other, name) == 0) {
				snprintf(err, errlen, "%s listed twice", what);
				goto fail;
			}
		}
		if (!ts_get_id(g, "gid", &gid, what, err, errlen))
			goto fail;

		members = json_object_get(g, "members");
		if (members != NULL && !json_is_array(members)) {
			snprintf(err, errlen, "%s: \"members\" must be a list",
				 what);
			goto fail;
		}
		json_array_foreach(members, j, member)
		{
			const char *s = json_string_value(member);
			struct ts_user *usr = s ? ts_find_user(m, s) : NULL;

			if (usr == NULL) {
				snprintf(err, errlen,
					 "%s: member \"%s\" is not a user",
					 what, s ? s : "?");
				goto fail;
			}
			if (usr->ngids == NGRPS) {
				/* RFC 5531 appendix A */
				snprintf(
					err, errlen,
					"user \"%s\" is in more than %d groups, the most AUTH_SYS carries",
					usr->name, NGRPS);
				goto fail;
			}
			usr->gids[usr->ngids++] = gid;
		}
	}
	return m;

fail:
	ts_free_map(m);
	return NULL;
}

/** The user for a peer: its owner's login name, or else its tags in order. */
static const struct ts_user *ts_lookup(const struct ts_map *m,
				       const char *login, char *const *tags,
				       unsigned int ntags)
{
	size_t i;
	unsigned int t;

	if (m == NULL)
		return NULL;
	if (login != NULL)
		for (i = 0; i < m->nids; i++)
			if (strcmp(m->ids[i].id, login) == 0)
				return m->ids[i].user;
	for (t = 0; t < ntags; t++)
		for (i = 0; i < m->nids; i++)
			if (strcmp(m->ids[i].id, tags[t]) == 0)
				return m->ids[i].user;
	return NULL;
}

static int ts_read_file(const char *path, char **out, size_t *outlen)
{
	struct stat st;
	char *buf;
	size_t len = 0;
	ssize_t n;
	int fd, err;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	if (fstat(fd, &st) != 0) {
		err = errno;
		close(fd);
		return err;
	}
	if (st.st_size > TS_MAX_MAP) {
		close(fd);
		return EFBIG;
	}
	buf = gsh_malloc(st.st_size + 1, MEM_COMP_IDMAPPER);
	while (len < (size_t)st.st_size) {
		n = read(fd, buf + len, st.st_size - len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			err = errno;
			gsh_free(buf, MEM_COMP_IDMAPPER);
			close(fd);
			return err;
		}
		if (n == 0)
			break;
		len += n;
	}
	close(fd);
	buf[len] = '\0';
	*out = buf;
	*outlen = len;
	return 0;
}

/**
 * @brief Load the identity map if its file has changed.
 *
 * @return 0 if the map in use is the file's, an errno otherwise. The map in
 *         use is kept when the file cannot be loaded.
 */
static int ts_load_map(void)
{
	char err[1024];
	char *raw;
	size_t len;
	struct ts_map *m, *old;
	int rc;

	PTHREAD_MUTEX_lock(&ts_reload_mtx);

	rc = ts_read_file(tailscale_param.identity_map, &raw, &len);
	if (rc != 0) {
		LogCrit(COMPONENT_IDMAPPER,
			"Could not read the Tailscale identity map %s: %s%s",
			tailscale_param.identity_map, strerror(rc),
			ts_map != NULL ? ", keeping the previous one" : "");
		goto out;
	}
	if (ts_last_raw != NULL && len == ts_last_len &&
	    memcmp(raw, ts_last_raw, len) == 0) {
		/* Unchanged: its errors, if any, were reported last time. */
		gsh_free(raw, MEM_COMP_IDMAPPER);
		rc = ts_map != NULL ? 0 : EINVAL;
		goto out;
	}
	gsh_free(ts_last_raw, MEM_COMP_IDMAPPER);
	ts_last_raw = raw;
	ts_last_len = len;

	m = ts_parse_map(raw, len, err, sizeof(err));
	if (m == NULL) {
		LogCrit(COMPONENT_IDMAPPER,
			"Could not load the Tailscale identity map %s: %s%s",
			tailscale_param.identity_map, err,
			ts_map != NULL ? ", keeping the previous one" : "");
		rc = EINVAL;
		goto out;
	}

	PTHREAD_RWLOCK_wrlock(&ts_map_lock);
	old = ts_map;
	ts_map = m;
	atomic_inc_uint64_t(&ts_map_gen);
	PTHREAD_RWLOCK_unlock(&ts_map_lock);
	ts_free_map(old);

	LogEvent(
		COMPONENT_IDMAPPER,
		"Loaded the Tailscale identity map %s: %zu users, %zu identities",
		tailscale_param.identity_map, m->nusers, m->nids);
	rc = 0;
out:
	PTHREAD_MUTEX_unlock(&ts_reload_mtx);
	return rc;
}

void tailscale_reload_map(void)
{
	if (tailscale_param.enable)
		(void)ts_load_map();
}

static void ts_reload_cb(void *arg)
{
	tailscale_reload_map();
	(void)delayed_submit(ts_reload_cb, NULL,
			     tailscale_param.reload_interval * NS_PER_SEC);
}

/** Starts the reload timer; called once the delayed executor runs. */
void tailscale_start(void)
{
	if (tailscale_param.enable && tailscale_param.reload_interval != 0)
		(void)delayed_submit(ts_reload_cb, NULL,
				     tailscale_param.reload_interval *
					     NS_PER_SEC);
}

int tailscale_init(void)
{
	struct sockaddr_un sun;
	struct fridgethr_params frp;
	int rc;

	if (!tailscale_param.enable)
		return 0;

	/* Only connections that come in on the tailscale interface can be
	 * trusted to be from the node whose address they have.
	 */
	if (nfs_param.core_param.interface_name == NULL) {
		LogCrit(COMPONENT_INIT,
			"TAILSCALE needs NFS_CORE_PARAM Interface_Name set to the tailscale interface (usually tailscale0), so that Ganesha is reached only over the tailnet");
		return -1;
	}

	/* NFSv4 state is bound to the node that made it, through the session
	 * it is used in; NFSv3's locks and NFSv4.0's state have no session.
	 */
	if ((nfs_param.core_param.core_options & CORE_OPTION_NFSV3) != 0 ||
	    (nfs_param.nfsv4_param.minor_versions & 1) != 0) {
		LogCrit(COMPONENT_INIT,
			"TAILSCALE serves only NFSv4.1 and later: set NFS_CORE_PARAM Protocols = 4 and NFSv4 Minor_Versions = 1, 2");
		return -1;
	}

	if (strlen(tailscale_param.socket) >= sizeof(sun.sun_path)) {
		LogCrit(COMPONENT_INIT, "TAILSCALE Socket %s is too long",
			tailscale_param.socket);
		return -1;
	}

	PTHREAD_RWLOCK_init(&ts_map_lock, NULL);
	if (ts_load_map() != 0)
		return -1;

	memset(&frp, 0, sizeof(frp));
	frp.thr_max = TS_FRIDGE_THREADS;
	frp.thr_min = 0;
	frp.flavor = fridgethr_flavor_worker;
	frp.deferment = fridgethr_defer_queue;
	rc = fridgethr_init(&ts_fridge, "Tailscale", &frp);
	if (rc != 0) {
		LogCrit(COMPONENT_INIT,
			"Could not start the Tailscale identity threads: %d",
			rc);
		return -1;
	}

	LogEvent(
		COMPONENT_INIT,
		"Tailscale identity on: only tailnet peers on %s are served, identified by tailscaled at %s",
		nfs_param.core_param.interface_name, tailscale_param.socket);
	return 0;
}

/*
 * Peers
 */

enum ts_peer_state {
	TS_PEER_NEW = 0, /**< not being identified: not an accepted TCP
			      connection, so its calls are refused */
	TS_PEER_PENDING, /**< tailscaled is being asked who it is */
	TS_PEER_TAILNET, /**< a tailnet peer tailscaled vouches for */
	TS_PEER_REFUSED, /**< not one, or not one whose identity can be
			      trusted */
	TS_PEER_ERROR, /**< tailscaled could not be asked */
};

/** A call waiting for its peer to be identified */
struct ts_waiter {
	struct glist_head link;
	struct svc_req *req;
};

/** Most calls a connection can have waiting; a client sends a few. */
#define TS_MAX_WAITERS 256

/** What is known of the peer at the far end of a connection. */
struct tailscale_peer {
	pthread_mutex_t lock;
	enum ts_peer_state state;
	/** The peer's address when the connection was accepted */
	struct sockaddr_storage sa;
	/** Calls waiting while the peer is TS_PEER_PENDING */
	struct glist_head waiters;
	unsigned int nwaiters;
	/** The peer's address as tailscaled is asked for it, for the logs */
	char addr[INET6_ADDRSTRLEN + 8];
	/** The owner's login name, or NULL for a tagged node */
	char *login;
	char **tags;
	unsigned int ntags;
	/** The owner or the tags, for the logs */
	char ident[TS_MAX_IDENT];
	/** The node's short name, sent as the AUTH_SYS machine name */
	char node[MAX_MACHINE_NAME + 1];
	/** The node's stable ID, which its NFSv4 state is bound to */
	char stable_id[TRANSPORT_ID_MAX];
	/** The map generation the credentials below are for, 0 for none */
	uint64_t gen;
	bool mapped;
	char user[TS_MAX_IDENT];
	uid_t uid;
	gid_t gid;
	unsigned int ngids;
	gid_t gids[NGRPS];
	/** A refusal has been logged since the last change */
	bool refusal_logged;
};

struct tailscale_peer *tailscale_peer_alloc(void)
{
	struct tailscale_peer *peer;

	peer = gsh_calloc(1, sizeof(*peer), MEM_COMP_CLIENTID);
	PTHREAD_MUTEX_init(&peer->lock, NULL);
	glist_init(&peer->waiters);
	return peer;
}

void tailscale_peer_free(struct tailscale_peer *peer)
{
	unsigned int t;

	if (peer == NULL)
		return;
	/* Waiting calls hold the connection, so there are none */
	assert(glist_empty(&peer->waiters));
	gsh_free(peer->login, MEM_COMP_CLIENTID);
	for (t = 0; t < peer->ntags; t++)
		gsh_free(peer->tags[t], MEM_COMP_CLIENTID);
	gsh_free(peer->tags, MEM_COMP_CLIENTID);
	PTHREAD_MUTEX_destroy(&peer->lock);
	gsh_free(peer, MEM_COMP_CLIENTID);
}

/** Tailscale's ranges: 100.64.0.0/10 and fd7a:115c:a1e0::/48. */
static bool ts_is_tailnet_addr(const struct sockaddr *sa)
{
	static const uint8_t ula[6] = { 0xfd, 0x7a, 0x11, 0x5c, 0xa1, 0xe0 };
	const uint8_t *b;

	if (sa->sa_family == AF_INET) {
		const struct sockaddr_in *sin = (const struct sockaddr_in *)sa;

		b = (const uint8_t *)&sin->sin_addr;
	} else if (sa->sa_family == AF_INET6) {
		const struct in6_addr *a6 =
			&((const struct sockaddr_in6 *)sa)->sin6_addr;

		if (!IN6_IS_ADDR_V4MAPPED(a6))
			return memcmp(a6->s6_addr, ula, sizeof(ula)) == 0;
		b = &a6->s6_addr[12];
	} else {
		return false;
	}
	return b[0] == 100 && (b[1] & 0xc0) == 64;
}

/**
 * @brief The address tailscaled is asked about: ip:port, or [ip6]:port.
 *
 * An IPv4 peer on a dual-stack listener shows up as ::ffff:a.b.c.d, which
 * tailscaled would not recognise, so it is unmapped.
 *
 * @return false for a peer that has no IP address.
 */
static bool ts_format_addr(const struct sockaddr *sa, char *buf, size_t len)
{
	char ip[INET6_ADDRSTRLEN];

	if (sa->sa_family == AF_INET) {
		const struct sockaddr_in *sin = (const struct sockaddr_in *)sa;

		if (inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip)) == NULL)
			return false;
		snprintf(buf, len, "%s:%u", ip, ntohs(sin->sin_port));
		return true;
	}
	if (sa->sa_family == AF_INET6) {
		const struct sockaddr_in6 *sin6 =
			(const struct sockaddr_in6 *)sa;

		if (IN6_IS_ADDR_V4MAPPED(&sin6->sin6_addr)) {
			if (inet_ntop(AF_INET, &sin6->sin6_addr.s6_addr[12], ip,
				      sizeof(ip)) == NULL)
				return false;
			snprintf(buf, len, "%s:%u", ip, ntohs(sin6->sin6_port));
		} else {
			if (inet_ntop(AF_INET6, &sin6->sin6_addr, ip,
				      sizeof(ip)) == NULL)
				return false;
			snprintf(buf, len, "[%s]:%u", ip,
				 ntohs(sin6->sin6_port));
		}
		return true;
	}
	return false;
}

/** Percent-encodes s for a URL query. */
static void ts_query_escape(const char *s, char *buf, size_t len)
{
	static const char hex[] = "0123456789ABCDEF";
	size_t o = 0;

	for (; *s != '\0' && o + 4 < len; s++) {
		unsigned char c = *s;

		if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
		    (c >= 'A' && c <= 'Z') || c == '.' || c == '-' ||
		    c == '_') {
			buf[o++] = c;
		} else {
			buf[o++] = '%';
			buf[o++] = hex[c >> 4];
			buf[o++] = hex[c & 0xf];
		}
	}
	buf[o] = '\0';
}

static bool ts_write_all(int fd, const char *buf, size_t len)
{
#ifdef MSG_NOSIGNAL
	const int flags = MSG_NOSIGNAL;
#else
	const int flags = 0;
#endif
	ssize_t n;

	while (len > 0) {
		n = send(fd, buf, len, flags);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		buf += n;
		len -= n;
	}
	return true;
}

/**
 * @brief GET a LocalAPI path from tailscaled.
 *
 * The request is HTTP/1.0, so the reply is not chunked and ends when
 * tailscaled closes the connection.
 *
 * @param[out] reply  The whole reply, to be freed by the caller
 * @param[out] body   Where the body starts in reply
 * @param[out] status The HTTP status
 *
 * @return 0, or an errno.
 */
static int ts_localapi_get(const char *path, char **reply, const char **body,
			   int *status)
{
	struct sockaddr_un sun;
	struct timeval tv = { .tv_sec = tailscale_param.whois_timeout };
	char req[1024];
	char *buf = NULL, *hdr_end, *p;
	size_t len = 0, cap = 0;
	ssize_t n;
	int fd, rc, req_len;

	memset(&sun, 0, sizeof(sun));
	sun.sun_family = AF_UNIX;
	strlcpy(sun.sun_path, tailscale_param.socket, sizeof(sun.sun_path));

	req_len = snprintf(req, sizeof(req),
			   "GET %s HTTP/1.0\r\n"
			   "Host: local-tailscaled.sock\r\n"
			   "Connection: close\r\n\r\n",
			   path);
	if (req_len < 0 || req_len >= (int)sizeof(req))
		return ENAMETOOLONG;

	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return errno;
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
	(void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	(void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

	if (connect(fd, (struct sockaddr *)&sun, sizeof(sun)) != 0 ||
	    !ts_write_all(fd, req, req_len)) {
		rc = errno ? errno : EIO;
		goto fail;
	}

	for (;;) {
		if (len + 1 >= cap) {
			if (cap >= TS_MAX_REPLY) {
				rc = EFBIG;
				goto fail;
			}
			cap = cap ? cap * 2 : 8192;
			buf = gsh_realloc(buf, cap, MEM_COMP_TRANSIENT);
		}
		n = recv(fd, buf + len, cap - len - 1, 0);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			/* EAGAIN here is the timeout */
			rc = errno == EAGAIN || errno == EWOULDBLOCK ? ETIMEDOUT
								     : errno;
			goto fail;
		}
		if (n == 0)
			break;
		len += n;
	}
	close(fd);
	fd = -1;
	buf[len] = '\0';

	if (len < 12 || strncmp(buf, "HTTP/1.", 7) != 0 || buf[8] != ' ' ||
	    sscanf(buf + 9, "%3d", status) != 1) {
		rc = EPROTO;
		goto fail;
	}
	hdr_end = strstr(buf, "\r\n\r\n");
	if (hdr_end == NULL) {
		rc = EPROTO;
		goto fail;
	}
	*hdr_end = '\0';
	for (p = buf; (p = strchr(p, '\n')) != NULL;) {
		p++;
		if (strncasecmp(p, "Transfer-Encoding:", 18) == 0) {
			/* Not expected for HTTP/1.0 */
			rc = EPROTO;
			goto fail;
		}
	}
	*reply = buf;
	*body = hdr_end + 4;
	return 0;

fail:
	if (fd >= 0)
		close(fd);
	gsh_free(buf, MEM_COMP_TRANSIENT);
	return rc;
}

/**
 * @brief The IP address of sa as 16 bytes, an IPv4 address (mapped or not) as
 *        ::ffff:a.b.c.d.
 */
static bool ts_sa_ip(const struct sockaddr *sa, struct in6_addr *ip)
{
	if (sa->sa_family == AF_INET) {
		const struct sockaddr_in *sin = (const struct sockaddr_in *)sa;

		memset(ip, 0, sizeof(*ip));
		ip->s6_addr[10] = 0xff;
		ip->s6_addr[11] = 0xff;
		memcpy(&ip->s6_addr[12], &sin->sin_addr, 4);
		return true;
	}
	if (sa->sa_family == AF_INET6) {
		*ip = ((const struct sockaddr_in6 *)sa)->sin6_addr;
		return true;
	}
	return false;
}

/**
 * @brief Parse an address, or a prefix covering a single address, as
 *        tailscaled writes them ("100.64.0.1", "fd7a:115c:a1e0::1/128").
 */
static bool ts_parse_ip(const char *s, struct in6_addr *ip)
{
	char buf[INET6_ADDRSTRLEN + 8];
	char *slash;
	struct in_addr v4;

	if (s == NULL || strlcpy(buf, s, sizeof(buf)) >= sizeof(buf))
		return false;
	slash = strchr(buf, '/');
	if (slash != NULL)
		*slash++ = '\0';
	if (inet_pton(AF_INET, buf, &v4) == 1) {
		if (slash != NULL && strcmp(slash, "32") != 0)
			return false;
		memset(ip, 0, sizeof(*ip));
		ip->s6_addr[10] = 0xff;
		ip->s6_addr[11] = 0xff;
		memcpy(&ip->s6_addr[12], &v4, 4);
		return true;
	}
	if (inet_pton(AF_INET6, buf, ip) == 1)
		return slash == NULL || strcmp(slash, "128") == 0;
	return false;
}

/** Whether a JSON list of addresses or single-address prefixes holds ip. */
static bool ts_list_has_ip(json_t *list, const struct in6_addr *ip)
{
	struct in6_addr a;
	json_t *v;
	size_t i;

	json_array_foreach(list, i, v)
	{
		if (ts_parse_ip(json_string_value(v), &a) &&
		    memcmp(&a, ip, sizeof(a)) == 0)
			return true;
	}
	return false;
}

/** Set once Interface_Name has been seen to carry this node's tailnet
 *  address. */
static bool ts_iface_ok;
static pthread_mutex_t ts_iface_mtx = PTHREAD_MUTEX_INITIALIZER;

enum ts_check {
	TS_CHECK_OK,
	TS_CHECK_REFUSE,
	TS_CHECK_ERROR,
};

/**
 * @brief Check that the interface Ganesha's listeners are bound to is
 *        tailscaled's.
 *
 * Interface_Name binds the TCP listeners to one interface, so a connection
 * can only come in on it; this makes sure that interface is the tailscale
 * one, by finding one of the addresses tailscaled says are this node's on it.
 * Otherwise any host on the network the listeners are bound to could connect
 * from an address in the tailnet's ranges and be taken for the node that has
 * it. Once seen to be right, it is not checked again.
 */
static enum ts_check ts_check_interface(void)
{
	const char *ifname = nfs_param.core_param.interface_name;
	struct ifaddrs *ifas, *ifa;
	char *reply = NULL;
	const char *body;
	json_error_t jerr;
	json_t *root, *ips;
	enum ts_check rc = TS_CHECK_REFUSE;
	int status, err;

	PTHREAD_MUTEX_lock(&ts_iface_mtx);
	if (ts_iface_ok) {
		PTHREAD_MUTEX_unlock(&ts_iface_mtx);
		return TS_CHECK_OK;
	}

	err = ts_localapi_get("/localapi/v0/status?peers=false", &reply, &body,
			      &status);
	if (err != 0 || status != 200) {
		LogWarn(COMPONENT_DISPATCH,
			"Could not ask tailscaled at %s for this node's addresses: %s",
			tailscale_param.socket,
			err != 0 ? strerror(err) : "HTTP error");
		gsh_free(reply, MEM_COMP_TRANSIENT);
		PTHREAD_MUTEX_unlock(&ts_iface_mtx);
		return TS_CHECK_ERROR;
	}
	root = json_loads(body, 0, &jerr);
	gsh_free(reply, MEM_COMP_TRANSIENT);
	ips = json_object_get(root, "TailscaleIPs");
	if (!json_is_array(ips) || json_array_size(ips) == 0) {
		/* Not logged in yet, say */
		LogWarn(COMPONENT_DISPATCH,
			"tailscaled at %s reports no addresses for this node",
			tailscale_param.socket);
		json_decref(root);
		PTHREAD_MUTEX_unlock(&ts_iface_mtx);
		return TS_CHECK_ERROR;
	}

	if (getifaddrs(&ifas) != 0) {
		err = errno;
		LogWarn(COMPONENT_DISPATCH, "getifaddrs failed: %s",
			strerror(err));
		json_decref(root);
		PTHREAD_MUTEX_unlock(&ts_iface_mtx);
		return TS_CHECK_ERROR;
	}
	for (ifa = ifas; ifa != NULL; ifa = ifa->ifa_next) {
		struct in6_addr ip;

		if (ifa->ifa_addr == NULL ||
		    strcmp(ifa->ifa_name, ifname) != 0 ||
		    !ts_sa_ip(ifa->ifa_addr, &ip))
			continue;
		if (ts_list_has_ip(ips, &ip)) {
			rc = TS_CHECK_OK;
			break;
		}
	}
	freeifaddrs(ifas);
	json_decref(root);

	if (rc == TS_CHECK_OK) {
		ts_iface_ok = true;
		LogEvent(COMPONENT_DISPATCH,
			 "Interface_Name %s carries this node's tailnet address",
			 ifname);
	} else {
		LogCrit(COMPONENT_DISPATCH,
			"Interface_Name %s does not carry any of this node's tailnet addresses: refusing every call until it does",
			ifname);
	}
	PTHREAD_MUTEX_unlock(&ts_iface_mtx);
	return rc;
}

enum ts_whois_result {
	TS_WHOIS_TAILNET, /**< a tailnet peer, whose identity is filled in */
	TS_WHOIS_OTHER, /**< not a tailnet peer, or one that is not trusted */
	TS_WHOIS_ERROR, /**< tailscaled could not be asked */
};

/**
 * @brief Ask tailscaled who the peer at sa is.
 *
 * Any failure to ask, even ENOENT for a missing socket, is TS_WHOIS_ERROR, so
 * the connection is closed and the client retries.
 *
 * Only a node of this tailnet whose own address the peer has is trusted.
 * tailscaled also answers for nodes shared in from other tailnets, whose tags
 * are that tailnet's and would be confused with this one's, so those are
 * refused. And it answers for addresses that are not a node's own, such as
 * the local end of a connection it proxied for a userspace-networking node,
 * which do not prove that the peer is that node, so those are refused too.
 */
static enum ts_whois_result ts_whois(struct tailscale_peer *peer,
				     const struct sockaddr *sa)
{
	char query[3 * sizeof(peer->addr)];
	char path[sizeof(query) + 64];
	char *reply = NULL;
	const char *body, *name, *login, *sid;
	json_error_t jerr;
	json_t *root, *node, *tags, *tag;
	struct in6_addr ip;
	size_t i, o;
	int status, rc;

	if (!ts_format_addr(sa, peer->addr, sizeof(peer->addr))) {
		strlcpy(peer->addr, "(no IP address)", sizeof(peer->addr));
		return TS_WHOIS_OTHER;
	}
	ts_query_escape(peer->addr, query, sizeof(query));
	snprintf(path, sizeof(path), "/localapi/v0/whois?proto=tcp&addr=%s",
		 query);

	rc = ts_localapi_get(path, &reply, &body, &status);
	if (rc != 0) {
		LogWarn(COMPONENT_DISPATCH,
			"%s: could not ask tailscaled at %s who the peer is: %s",
			peer->addr, tailscale_param.socket, strerror(rc));
		return TS_WHOIS_ERROR;
	}
	if (status == 404) {
		gsh_free(reply, MEM_COMP_TRANSIENT);
		LogEvent(COMPONENT_DISPATCH,
			 "%s: not a tailnet peer: refusing its calls",
			 peer->addr);
		return TS_WHOIS_OTHER;
	}
	if (status != 200) {
		LogWarn(COMPONENT_DISPATCH,
			"%s: tailscaled answered whois with HTTP %d: %.200s",
			peer->addr, status, body);
		gsh_free(reply, MEM_COMP_TRANSIENT);
		return TS_WHOIS_ERROR;
	}

	root = json_loads(body, 0, &jerr);
	gsh_free(reply, MEM_COMP_TRANSIENT);
	node = json_object_get(root, "Node");
	if (!json_is_object(node)) {
		LogWarn(COMPONENT_DISPATCH,
			"%s: could not read tailscaled's whois reply: %s",
			peer->addr, root ? "no Node" : jerr.text);
		json_decref(root);
		return TS_WHOIS_ERROR;
	}

	if (!ts_sa_ip(sa, &ip) ||
	    !ts_list_has_ip(json_object_get(node, "Addresses"), &ip)) {
		LogEvent(
			COMPONENT_DISPATCH,
			"%s: tailscaled knows the peer, but the address is not its node's own: refusing its calls",
			peer->addr);
		json_decref(root);
		return TS_WHOIS_OTHER;
	}
	if (json_integer_value(json_object_get(node, "Sharer")) != 0) {
		LogEvent(
			COMPONENT_DISPATCH,
			"%s: %s is shared in from another tailnet: refusing its calls",
			peer->addr,
			json_string_value(json_object_get(node, "Name"))
				?: "the node");
		json_decref(root);
		return TS_WHOIS_OTHER;
	}

	/* The node's NFSv4 state is bound to its stable ID, which stays the
	 * same when its addresses or keys change.
	 */
	sid = json_string_value(json_object_get(node, "StableID"));
	if (sid == NULL || sid[0] == '\0' ||
	    strlen(sid) >= sizeof(peer->stable_id)) {
		LogWarn(COMPONENT_DISPATCH,
			"%s: tailscaled's whois reply has no usable StableID",
			peer->addr);
		json_decref(root);
		return TS_WHOIS_ERROR;
	}
	strlcpy(peer->stable_id, sid, sizeof(peer->stable_id));

	/* The short name: the first label of the node's MagicDNS name */
	name = json_string_value(json_object_get(node, "Name"));
	if (name == NULL)
		name = "";
	for (o = 0; name[o] != '\0' && name[o] != '.' && o < MAX_MACHINE_NAME;
	     o++)
		peer->node[o] = name[o];
	peer->node[o] = '\0';

	/* A tagged node's owner is the placeholder tagged-devices user, so it
	 * is known by its tags alone.
	 */
	tags = json_object_get(node, "Tags");
	if (json_is_array(tags) && json_array_size(tags) > 0) {
		peer->tags = gsh_calloc(json_array_size(tags), sizeof(char *),
					MEM_COMP_CLIENTID);
		json_array_foreach(tags, i, tag)
		{
			const char *s = json_string_value(tag);

			if (s == NULL)
				continue;
			peer->tags[peer->ntags++] =
				gsh_strdup(s, MEM_COMP_CLIENTID);
			o = strlen(peer->ident);
			snprintf(peer->ident + o, sizeof(peer->ident) - o,
				 "%s%s", o ? "," : "", s);
		}
	} else {
		login = json_string_value(json_object_get(
			json_object_get(root, "UserProfile"), "LoginName"));
		if (login != NULL && login[0] != '\0') {
			peer->login = gsh_strdup(login, MEM_COMP_CLIENTID);
			strlcpy(peer->ident, login, sizeof(peer->ident));
		}
	}
	if (peer->ident[0] == '\0')
		strlcpy(peer->ident, "(no owner or tags)", sizeof(peer->ident));

	json_decref(root);
	return TS_WHOIS_TAILNET;
}

/**
 * @brief Identify a newly accepted connection's peer, on ts_fridge.
 *
 * Holds a reference to the connection, which its waiting calls also hold.
 */
static void ts_identify_job(struct fridgethr_context *ctx)
{
	SVCXPRT *xprt = ctx->arg;
	xprt_custom_data_t *xd = (xprt_custom_data_t *)xprt->xp_u1;
	struct tailscale_peer *peer = xd->tailscale_peer;
	const struct sockaddr *sa = (const struct sockaddr *)&peer->sa;
	enum ts_peer_state state;
	struct glist_head waiters;
	struct glist_head *g, *n;

	/* Only this job writes the peer while it is TS_PEER_PENDING; calls
	 * look at it only once it is not.
	 */
	if (!ts_format_addr(sa, peer->addr, sizeof(peer->addr)))
		strlcpy(peer->addr, "(no IP address)", sizeof(peer->addr));

	if (!ts_is_tailnet_addr(sa)) {
		/* tailscaled would not know it: no need to ask */
		LogEvent(COMPONENT_DISPATCH,
			 "%s: not a tailnet address: refusing its calls",
			 peer->addr);
		state = TS_PEER_REFUSED;
	} else {
		switch (ts_check_interface()) {
		case TS_CHECK_REFUSE:
			state = TS_PEER_REFUSED;
			break;
		case TS_CHECK_ERROR:
			state = TS_PEER_ERROR;
			break;
		case TS_CHECK_OK:
		default:
			switch (ts_whois(peer, sa)) {
			case TS_WHOIS_TAILNET:
				state = TS_PEER_TAILNET;
				break;
			case TS_WHOIS_OTHER:
				state = TS_PEER_REFUSED;
				break;
			case TS_WHOIS_ERROR:
			default:
				state = TS_PEER_ERROR;
				break;
			}
			break;
		}
	}
	if (state == TS_PEER_ERROR)
		LogWarn(COMPONENT_DISPATCH,
			"%s: closing the connection, the client will retry",
			peer->addr);

	PTHREAD_MUTEX_lock(&peer->lock);
	peer->state = state;
	/* Refusals were logged above */
	peer->refusal_logged = state == TS_PEER_REFUSED;
	glist_init(&waiters);
	glist_splice_tail(&waiters, &peer->waiters);
	peer->nwaiters = 0;
	PTHREAD_MUTEX_unlock(&peer->lock);

	glist_for_each_safe(g, n, &waiters) {
		struct ts_waiter *w = glist_entry(g, struct ts_waiter, link);

		glist_del(&w->link);
		svc_resume(w->req);
		gsh_free(w, MEM_COMP_TRANSIENT);
	}

	SVC_RELEASE(xprt, SVC_RELEASE_FLAG_NONE);
}

/**
 * @brief Start identifying the peer of a newly accepted TCP connection.
 *
 * Called when the connection is accepted, before any call on it is read, so
 * tailscaled is asked while the client sends its first call, and away from
 * the worker threads.
 */
void tailscale_peer_start(SVCXPRT *xprt)
{
	xprt_custom_data_t *xd = (xprt_custom_data_t *)xprt->xp_u1;
	struct tailscale_peer *peer = xd != NULL ? xd->tailscale_peer : NULL;
	const struct sockaddr *sa =
		(const struct sockaddr *)svc_getrpccaller(xprt);
	size_t len;

	if (peer == NULL)
		return;

	switch (sa->sa_family) {
	case AF_INET:
		len = sizeof(struct sockaddr_in);
		break;
	case AF_INET6:
		len = sizeof(struct sockaddr_in6);
		break;
	default:
		len = sizeof(sa->sa_family);
		break;
	}
	memcpy(&peer->sa, sa, len);

	/* No call can be read before this returns, so no lock is needed */
	peer->state = TS_PEER_PENDING;
	SVC_REF(xprt, SVC_REF_FLAG_NONE);
	if (fridgethr_submit(ts_fridge, ts_identify_job, xprt) != 0) {
		LogWarn(COMPONENT_DISPATCH,
			"Could not queue the identification of a peer: closing its connection");
		peer->state = TS_PEER_ERROR;
		SVC_RELEASE(xprt, SVC_RELEASE_FLAG_NONE);
	}
}

/**
 * @brief Refuse connections whose address came from a HAProxy header.
 *
 * Called once a connection's remote address is known. tailscaled vouches for
 * the address a connection came from, not for one a proxy claims for it.
 *
 * @return false to close the connection.
 */
bool tailscale_remote_addr_ok(SVCXPRT *xprt)
{
	if (!tailscale_param.enable)
		return true;
	if (xprt->xp_proxy.ss.ss_family == AF_INET ||
	    xprt->xp_proxy.ss.ss_family == AF_INET6) {
		LogWarn(COMPONENT_DISPATCH,
			"%s: refusing a connection through HAProxy: Tailscale identity needs the peer's own address",
			xprt->xp_clnt_addr);
		return false;
	}
	return true;
}

/** Looks the peer's user up in the current map. Called with peer->lock. */
static void ts_peer_update(struct tailscale_peer *peer, uint64_t gen)
{
	const struct ts_user *u;
	bool was_mapped = peer->mapped;
	char was_user[sizeof(peer->user)];

	strlcpy(was_user, peer->user, sizeof(was_user));

	PTHREAD_RWLOCK_rdlock(&ts_map_lock);
	u = ts_lookup(ts_map, peer->login, peer->tags, peer->ntags);
	peer->mapped = u != NULL;
	if (u != NULL) {
		strlcpy(peer->user, u->name, sizeof(peer->user));
		peer->uid = u->uid;
		peer->gid = u->gid;
		peer->ngids = u->ngids;
		memcpy(peer->gids, u->gids, u->ngids * sizeof(gid_t));
	} else {
		peer->user[0] = '\0';
	}
	PTHREAD_RWLOCK_unlock(&ts_map_lock);

	peer->gen = gen;
	if (peer->mapped != was_mapped || strcmp(peer->user, was_user) != 0) {
		peer->refusal_logged = false;
		if (peer->mapped)
			LogInfo(COMPONENT_DISPATCH,
				"%s: %s (%s) is %s (uid %u, gid %u, %u groups)",
				peer->addr, peer->ident, peer->node, peer->user,
				(unsigned int)peer->uid,
				(unsigned int)peer->gid, peer->ngids);
	}
}

/** The AUTH_SYS credential put in place of the client's. It lives in the
 *  request's rq_cred_body, as ntirpc's own decoded credential does, with the
 *  authunix_parms first, where nfs_creds.c looks for it.
 */
struct ts_cred_area {
	struct authunix_parms aup;
	char machname[MAX_MACHINE_NAME + 1];
	gid_t gids[NGRPS];
};

_Static_assert(sizeof(struct ts_cred_area) <=
		       sizeof(((struct rpc_msg *)0)->rq_cred_body),
	       "struct ts_cred_area does not fit in rq_cred_body");

/**
 * @brief Give a call the credentials of its peer's tailnet identity.
 *
 * Called for every call once it has been authenticated. The peer was
 * identified when the connection was accepted (calls that come before
 * tailscaled has answered wait for it), and the answer is kept for the life
 * of the connection, as the proxy does. The identity map is consulted again
 * whenever it changes.
 *
 * Every call that is not from a tailnet peer is refused, and so is every call
 * with a flavor other than AUTH_NONE and AUTH_SYS: with Tailscale identity on,
 * Ganesha serves only the tailnet, and only as the identity map says.
 *
 * @param[in]  req     The call, whose AUTH_NONE or AUTH_SYS credential is
 *                     replaced
 * @param[in]  resume  What to resume the call with, if it has to wait
 * @param[out] why     The auth_stat to refuse it with, for TAILSCALE_REFUSE
 */
enum tailscale_verdict tailscale_authenticate(struct svc_req *req,
					      svc_req_fun_t resume,
					      enum auth_stat *why)
{
	SVCXPRT *xprt = req->rq_xprt;
	xprt_custom_data_t *xd = (xprt_custom_data_t *)xprt->xp_u1;
	struct tailscale_peer *peer = xd != NULL ? xd->tailscale_peer : NULL;
	struct ts_cred_area *area;
	struct ts_waiter *w;
	uint64_t gen;

	*why = AUTH_TOOWEAK;

	/* Refused before authentication already; checked again here so that
	 * nothing but AUTH_NONE and AUTH_SYS is ever let through.
	 */
	if (!tailscale_flavor_ok(req->rq_msg.cb_cred.oa_flavor))
		return TAILSCALE_REFUSE;

	/* NULL carries nothing and needs no credentials; clients send it
	 * before they mount.
	 */
	if (req->rq_msg.cb_proc == 0)
		return TAILSCALE_OK;

	/* No identity to go by: UDP (whose source address can be forged),
	 * RDMA, or a program other than NFS. And a connection through HAProxy
	 * is closed once its address is known, but its calls are never let
	 * through in case one is not.
	 */
	if (peer == NULL || xprt->xp_proxy.ss.ss_family == AF_INET ||
	    xprt->xp_proxy.ss.ss_family == AF_INET6)
		return TAILSCALE_REFUSE;

	PTHREAD_MUTEX_lock(&peer->lock);

	switch (peer->state) {
	case TS_PEER_NEW:
	case TS_PEER_REFUSED:
		PTHREAD_MUTEX_unlock(&peer->lock);
		return TAILSCALE_REFUSE;
	case TS_PEER_ERROR:
		PTHREAD_MUTEX_unlock(&peer->lock);
		return TAILSCALE_DROP;
	case TS_PEER_PENDING:
		if (peer->nwaiters >= TS_MAX_WAITERS) {
			PTHREAD_MUTEX_unlock(&peer->lock);
			LogWarn(COMPONENT_DISPATCH,
				"%s: too many calls waiting for tailscaled: closing the connection",
				xprt->xp_clnt_addr);
			return TAILSCALE_DROP;
		}
		/* Resumed by ts_identify_job() once tailscaled answers */
		w = gsh_malloc(sizeof(*w), MEM_COMP_TRANSIENT);
		w->req = req;
		req->rq_resume_cb = resume;
		glist_add_tail(&peer->waiters, &w->link);
		peer->nwaiters++;
		PTHREAD_MUTEX_unlock(&peer->lock);
		return TAILSCALE_WAIT;
	case TS_PEER_TAILNET:
		break;
	}

	gen = atomic_fetch_uint64_t(&ts_map_gen);
	if (peer->gen != gen)
		ts_peer_update(peer, gen);

	if (!peer->mapped) {
		if (!peer->refusal_logged) {
			LogEvent(
				COMPONENT_DISPATCH,
				"%s: %s (%s) is not in the identity map: refusing its calls",
				peer->addr, peer->ident, peer->node);
			peer->refusal_logged = true;
		}
		PTHREAD_MUTEX_unlock(&peer->lock);
		return TAILSCALE_REFUSE;
	}

	area = (struct ts_cred_area *)req->rq_msg.rq_cred_body;
	memset(area, 0, sizeof(*area));
	strlcpy(area->machname, peer->node, sizeof(area->machname));
	memcpy(area->gids, peer->gids, peer->ngids * sizeof(gid_t));
	area->aup.aup_machname = area->machname;
	area->aup.aup_gids = area->gids;
	area->aup.aup_len = peer->ngids;
	area->aup.aup_uid = peer->uid;
	area->aup.aup_gid = peer->gid;
	req->rq_msg.cb_cred.oa_flavor = AUTH_SYS;

	LogFullDebug(COMPONENT_DISPATCH,
		     "%s: xid=%" PRIu32 " runs as %s (uid %u, gid %u)",
		     peer->addr, req->rq_msg.rm_xid, peer->user,
		     (unsigned int)area->aup.aup_uid,
		     (unsigned int)area->aup.aup_gid);

	PTHREAD_MUTEX_unlock(&peer->lock);
	return TAILSCALE_OK;
}

void tailscale_transport_id(SVCXPRT *xprt, struct transport_id *tid)
{
	xprt_custom_data_t *xd =
		xprt != NULL ? (xprt_custom_data_t *)xprt->xp_u1 : NULL;
	struct tailscale_peer *peer = xd != NULL ? xd->tailscale_peer : NULL;

	if (peer == NULL)
		return;
	PTHREAD_MUTEX_lock(&peer->lock);
	if (peer->state == TS_PEER_TAILNET) {
		tid->kind = TRANSPORT_ID_TAILSCALE;
		strlcpy(tid->id, peer->stable_id, sizeof(tid->id));
	}
	PTHREAD_MUTEX_unlock(&peer->lock);
}
