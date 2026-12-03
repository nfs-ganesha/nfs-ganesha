/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 *
 *
 * Copyright CEA/DAM/DIF  (2008)
 * contributeur : Philippe DENIEL   philippe.deniel@cea.fr
 *                Thomas LEIBOVICI  thomas.leibovici@cea.fr
 *
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA
 * 02110-1301 USA
 *
 * ---------------------------------------
 */

/**
 * @file nfs_exports.h
 * @brief Prototypes for what's related to export list management.
 * @note  not called by other header files.
 *
 * This file contains prototypes and data structures for related to
 * export list management and the NFSv4 compound.
 */

#ifndef NFS_EXPORTS_H
#define NFS_EXPORTS_H

#include <sys/types.h>
#include <sys/param.h>

#ifdef _HAVE_GSSAPI
#include <gssapi/gssapi.h>
#include <gssapi/gssapi_krb5.h>
#endif

#include "config_parsing.h"
#include "client_mgr.h"
#include "export_mgr.h"
#include "fsal_types.h"
#include "log.h"

/*
 * Export List structure
 */
#define EXPORT_KEY_SIZE 8
#define ANON_UID -2
#define ANON_GID -2

#define EXPORT_LINESIZE 1024
#define INPUT_SIZE 1024

struct global_export_perms {
	struct export_perms def;
	struct export_perms conf;
	struct glist_head clients;
};

extern pthread_rwlock_t export_opt_lock;
extern struct global_export_perms export_opt;

#define GSS_DEFINE_LEN_TEMP 255

enum client_ha_proxy_protocol_type {
	CLIENT_ENTRY_HA_PROXY_PROTOCOL_WITHOUT = 0,
	CLIENT_ENTRY_HA_PROXY_PROTOCOL_WITH = 1,
	CLIENT_ENTRY_HA_PROXY_PROTOCOL_ANY = 2
};

struct exportlist_client_entry {
	struct base_client_entry client_entry;
	struct export_perms client_perms; /*< Available mount options */
	enum client_ha_proxy_protocol_type ha_proxy_protocol_type;
};

/* Constants for export options masks */
#define EXPORT_OPTION_FSID_SET 0x00000001 /* Set if Filesystem_id is set */
#define EXPORT_OPTION_USE_COOKIE_VERIFIER 0x00000002 /* Use cookie verifier */
/** Controls whether dentry caching is allowed */
#define EXPORT_OPTION_NO_DIR_CACHING 0x00000004
/** Controls whether a directory's dirent cache is trusted for
    negative results. */
#define EXPORT_OPTION_TRUST_READIR_NEGATIVE_CACHE 0x00000008
#define EXPORT_OPTION_MAXREAD_SET 0x00000010 /* Set if MaxRead was specified */
#define EXPORT_OPTION_MAXWRITE_SET \
	0x00000020 /* Set if MaxWrite was
						 specified */
#define EXPORT_OPTION_PREFREAD_SET \
	0x00000040 /* Set if PrefRead was
						 specified */
#define EXPORT_OPTION_PREFWRITE_SET \
	0x00000080 /* Set if PrefWrite was
						  specified */
#define EXPORT_OPTION_SECLABEL_SET \
	0x00000100 /* Set if export supports v4.2
						 security labels */
#define EXPORT_OPTION_XATTR 0x00000200 /* xattr is enabled for the export */

/* Constants for export permissions masks */
#define EXPORT_OPTION_ROOT 0 /*< Allow root access as root uid */
#define EXPORT_OPTION_ROOT_ID_SQUASH \
	0x00000001 /*< Disallow root access as
						    root uid but preserve
						    alt_groups */
#define EXPORT_OPTION_ROOT_SQUASH \
	0x00000002 /*< Disallow root access as root
						    uid */
#define EXPORT_OPTION_ALL_ANONYMOUS \
	0x00000004 /*< all users are squashed to
						    anonymous */
#define EXPORT_OPTION_SQUASH_TYPES                                  \
	(EXPORT_OPTION_ROOT_SQUASH | EXPORT_OPTION_ROOT_ID_SQUASH | \
	 EXPORT_OPTION_ALL_ANONYMOUS) /*< All squash
								   types */
#define EXPORT_OPTION_ANON_UID_SET \
	0x00000008 /*< Indicates Anon_uid was set
						 */
#define EXPORT_OPTION_ANON_GID_SET \
	0x00000010 /*< Indicates Anon_gid was set
						 */
#define EXPORT_OPTION_READ_ACCESS \
	0x00000020 /*< R_Access= option specified
						 */
#define EXPORT_OPTION_WRITE_ACCESS \
	0x00000040 /*< RW_Access= option specified
						 */
#define EXPORT_OPTION_RW_ACCESS \
	(EXPORT_OPTION_READ_ACCESS | EXPORT_OPTION_WRITE_ACCESS)
#define EXPORT_OPTION_MD_READ_ACCESS \
	0x00000080 /*< MDONLY_RO_Access= option
						    specified */
#define EXPORT_OPTION_MD_WRITE_ACCESS \
	0x00000100 /*< MDONLY_Access= option
						     specified */
#define EXPORT_OPTION_MD_ACCESS \
	(EXPORT_OPTION_MD_WRITE_ACCESS | EXPORT_OPTION_MD_READ_ACCESS)
#define EXPORT_OPTION_MODIFY_ACCESS \
	(EXPORT_OPTION_WRITE_ACCESS | EXPORT_OPTION_MD_WRITE_ACCESS)
#define EXPORT_OPTION_ACCESS_MASK                                 \
	(EXPORT_OPTION_READ_ACCESS | EXPORT_OPTION_WRITE_ACCESS | \
	 EXPORT_OPTION_MD_WRITE_ACCESS | EXPORT_OPTION_MD_READ_ACCESS)

#define EXPORT_OPTION_NO_ACCESS 0 /*< Access_Type = None */

#define EXPORT_OPTION_PRIVILEGED_PORT \
	0x00000200 /*< Clients use only
							   privileged port */

#define EXPORT_OPTION_COMMIT 0x00000400 /*< NFS Commit writes */
#define EXPORT_OPTION_DISABLE_ACL 0x00000800 /*< ACL is disabled */

/* @todo BUGAZOMEU : Mettre au carre les flags des flavors */

#define EXPORT_OPTION_AUTH_NONE \
	0x00001000 /*< Auth None authentication supported  */

#define EXPORT_OPTION_AUTH_UNIX \
	0x00002000 /*< Auth Unix authentication supported  */

#define EXPORT_OPTION_RPCSEC_GSS_NONE \
	0x00004000 /*< RPCSEC_GSS_NONE supported */

#define EXPORT_OPTION_RPCSEC_GSS_INTG \
	0x00008000 /*< RPCSEC_GSS INTEGRITY supported */

#define EXPORT_OPTION_RPCSEC_GSS_PRIV \
	0x00010000 /*< RPCSEC_GSS PRIVACY supported */

/* Transport Security Options - Used with XprtSec parameter */
#define EXPORT_OPTION_TLS 0x00020000 /*< Transport TLS supported */

#define EXPORT_OPTION_MTLS 0x00040000 /*< Transport MTLS supported */

#define EXPORT_OPTION_AUTH_TYPES                                         \
	(EXPORT_OPTION_AUTH_NONE | EXPORT_OPTION_AUTH_UNIX |             \
	 EXPORT_OPTION_RPCSEC_GSS_NONE | EXPORT_OPTION_RPCSEC_GSS_INTG | \
	 EXPORT_OPTION_RPCSEC_GSS_PRIV)

#ifdef USE_TLS
#define EXPORT_OPTION_XPRT_TYPES (EXPORT_OPTION_TLS | EXPORT_OPTION_MTLS)
#else
#define EXPORT_OPTION_XPRT_TYPES 0
#endif

#define EXPORT_OPTION_XPRT_DEFAULTS 0 /*< No transport security by default */

#define EXPORT_OPTION_AUTH_DEFAULTS \
	(EXPORT_OPTION_AUTH_NONE | EXPORT_OPTION_AUTH_UNIX)

#define EXPORT_OPTION_EXPIRE_SET 0x00080000 /*< Inode expire was set */
#define EXPORT_DEFAULT_CACHE_EXPIRY 60 /*< Default cache expiry */

/* Protocol flags */
#define EXPORT_OPTION_NFSV3 0x00100000 /*< NFSv3 operations are supported */
#define EXPORT_OPTION_NFSV4 0x00200000 /*< NFSv4 operations are supported */
#define EXPORT_OPTION_UDP 0x01000000 /*< UDP protocol is supported */
#define EXPORT_OPTION_TCP 0x02000000 /*< TCP protocol is supported */
#define EXPORT_OPTION_RDMA 0x04000000 /*< RDMA protocol is supported */
#define EXPORT_OPTION_PROTOCOLS (EXPORT_OPTION_NFSV3 | EXPORT_OPTION_NFSV4)
#define EXPORT_OPTION_PROTO_DEFAULTS (EXPORT_OPTION_NFSV3 | EXPORT_OPTION_NFSV4)
#define EXPORT_OPTION_TRANSPORTS \
	(EXPORT_OPTION_UDP | EXPORT_OPTION_TCP | EXPORT_OPTION_RDMA)
#define EXPORT_OPTION_XPORT_DEFAULTS \
	(EXPORT_OPTION_UDP | EXPORT_OPTION_TCP | EXPORT_OPTION_RDMA)

#define EXPORT_OPTION_READ_DELEG 0x10000000 /*< Enable read delegations */
#define EXPORT_OPTION_WRITE_DELEG 0x20000000 /*< Using write delegations */
#define EXPORT_OPTION_DELEGATIONS \
	(EXPORT_OPTION_READ_DELEG | EXPORT_OPTION_WRITE_DELEG)
#define EXPORT_OPTION_NO_DELEGATIONS 0

#define EXPORT_OPTION_MANAGE_GIDS \
	0x40000000 /*< Do not trust
						    altgrp in AUTH_SYS creds */
#define EXPORT_OPTION_NO_READDIR_PLUS 0x80000000 /*< Disallow readdir plus */

#define EXPORT_OPTION_PERM_UNUSED 0x08800000

#define ACCESS_CHECK_POLICY_PRE (1 << 0)
#define ACCESS_CHECK_POLICY_POST (1 << 1)
#define ACCESS_CHECK_POLICY_ALL_MASK 0x3

#define READ_ACCESS_CHECK_POLICY_SHIFT 0
#define LOOKUP_ACCESS_CHECK_POLICY_SHIFT 2
#define READDIR_ACCESS_CHECK_POLICY_SHIFT 4

/* Export list related functions */
uid_t get_anonymous_uid(void);
gid_t get_anonymous_gid(void);
void export_check_access_locked(void);

/**
 * @brief Checks if a machine is authorized to access an export entry
 *
 * Permissions in the op context get updated based on export and client.
 *
 * Takes the export->exp_lock in read mode to protect the client list and
 * export permissions while performing this work.
 */

static inline void export_check_access(void)
{
	if (op_ctx->ctx_export != NULL) {
		/* Take lock */
		PTHREAD_RWLOCK_rdlock(&op_ctx->ctx_export->exp_lock);
	}

	export_check_access_locked();

	if (op_ctx->ctx_export != NULL) {
		/* Release lock */
		PTHREAD_RWLOCK_unlock(&op_ctx->ctx_export->exp_lock);
	}
}

bool export_check_security(struct svc_req *req);

int init_export_root(struct gsh_export *exp, void *node,
		     struct config_error_type *err_type);

fsal_status_t nfs_export_get_root_entry(struct gsh_export *exp,
					struct fsal_obj_handle **obj);

void release_export(struct gsh_export *exp, bool config);

#ifdef __cplusplus
extern "C" {
#endif
int StrExportOptions(struct display_buffer *dspbuf,
		     struct export_perms *p_perms);
#ifdef __cplusplus
}
#endif

/* XXX */
/*void kill_export_root_entry(cache_entry_t *entry);*/
/*void kill_export_junction_entry(cache_entry_t *entry);*/

int ReadExports(config_file_t in_config, struct config_error_type *err_type);
int reread_exports(config_file_t in_config, struct config_error_type *err_type);
void free_export_resources(struct gsh_export *exp, bool config);

void exports_pkginit(void);

struct log_exports_parms {
	log_levels_t level;
	const char *file;
	int line;
	const char *func;
	const char *tag;
	bool clients;
};

bool log_an_export(struct gsh_export *exp, void *state);

uint32_t export_check_options(struct gsh_export *exp);

extern uint32_t export_check_client_options(struct gsh_export *exp);

static inline bool export_can_be_mounted(struct gsh_export *exp)
{
	uint32_t options = export_check_options(exp);

	return (options & EXPORT_OPTION_NFSV4) != 0 &&
	       exp->cfg_pseudopath != NULL && exp->export_id != 0 &&
	       exp->cfg_pseudopath[1] != '\0';
}

#define LOG_EXPORT(level, tag, exp, clients)                                  \
	do {                                                                  \
		if (isLevel(COMPONENT_EXPORT, level)) {                       \
			struct log_exports_parms lep = { level,	   __FILE__,  \
							 __LINE__, __func__,  \
							 tag,	   clients }; \
			(void)log_an_export(exp, &lep);                       \
		}                                                             \
	} while (0)

#endif /* !NFS_EXPORTS_H */
