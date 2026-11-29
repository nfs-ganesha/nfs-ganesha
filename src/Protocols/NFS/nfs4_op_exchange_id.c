// SPDX-License-Identifier: LGPL-3.0-or-later
/*
 * vim:noexpandtab:shiftwidth=8:tabstop=8:
 *
 * Copyright CEA/DAM/DIF  (2008)
 * contributeur : Philippe DENIEL   philippe.deniel@cea.fr
 *                Thomas LEIBOVICI  thomas.leibovici@cea.fr
 *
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
 *
 * ---------------------------------------
 */

/**
 * @file nfs4_op_exchange_id.c
 * @brief The NFS4_OP_EXCHANGE_ID operation
 */

#include "config.h"
#include <pthread.h>
#include "log.h"
#include "fsal.h"
#include "nfs_core.h"
#include "nfs_proto_functions.h"
#include "nfs_proto_tools.h"
#include "sal_functions.h"
#include "nfs_creds.h"
#include "sal_metrics.h"

#include "gsh_lttng/gsh_lttng.h"
#if defined(USE_LTTNG) && !defined(LTTNG_PARSING)
#include "gsh_lttng/generated_traces/nfs4.h"
#endif

/* spi_ops (spo_must_enforce bitmap + spo_must_allow bitmap) + 4 spi_ fields +
 * len
 */
#define SSV_PROT_INFO4_BASE_SIZE (2 * sizeof(bitmap4) + 5 * BYTES_PER_XDR_UNIT)

/* spr_how + spr_mach_ops + spr_ssv_info */
#define STATE_PROTECT4_R_BASE_SIZE \
	(BYTES_PER_XDR_UNIT + sizeof(bitmap4) + SSV_PROT_INFO4_BASE_SIZE)

/* nfsstat4 + clientid + sequenceid + eir_flags + eir_state_protect +
 * so_minor_id + so_major_id_len + eir_server_scope_len + eir_server_impl_id_len
 */
#define EXCHANGE_ID_BASE_RESP_SIZE                                         \
	(BYTES_PER_XDR_UNIT + sizeof(clientid4) + 3 * BYTES_PER_XDR_UNIT + \
	 STATE_PROTECT4_R_BASE_SIZE + sizeof(uint64_t) +                   \
	 3 * BYTES_PER_XDR_UNIT)

#ifdef USE_MACOS_QUIRKS
/**
 * @brief Whether the client says it is macOS
 *
 * The macOS client gives apple.com as the domain of its implementation ID
 * (RFC 8881 18.35.3), and its kernel version as the name. Workarounds for
 * macOS client bugs can be limited to these clients.
 *
 * @todo Remove with the last macOS quirk.
 *
 * @param[in] args  Arguments to EXCHANGE_ID
 *
 * @return true if the client is macOS.
 */
static bool client_impl_is_macos(const EXCHANGE_ID4args *args)
{
	const nfs_impl_id4 *impl;
	static const char apple[] = "apple.com";

	if (args->eia_client_impl_id.eia_client_impl_id_len == 0)
		return false;

	impl = args->eia_client_impl_id.eia_client_impl_id_val;

	LogDebug(COMPONENT_CLIENTID,
		 "EXCHANGE_ID client implementation domain %.*s name %.*s",
		 (int)impl->nii_domain.utf8string_len,
		 impl->nii_domain.utf8string_val,
		 (int)impl->nii_name.utf8string_len,
		 impl->nii_name.utf8string_val);

	return impl->nii_domain.utf8string_len == sizeof(apple) - 1 &&
	       strncasecmp(impl->nii_domain.utf8string_val, apple,
			   sizeof(apple) - 1) == 0;
}
#endif /* USE_MACOS_QUIRKS */

/**
 * @brief The NFS4_OP_EXCHANGE_ID operation
 *
 * @param[in]     op    Arguments for nfs4_op
 * @param[in,out] data  Compound request's data
 * @param[out]    resp  Results for nfs4_op
 *
 * @return per RFC5661, p. 364
 *
 * @see nfs4_Compound
 *
 */

enum nfs_req_result nfs4_op_exchange_id(struct nfs_argop4 *op,
					compound_data_t *data,
					struct nfs_resop4 *resp)
{
	nfs_client_record_t *client_record;
	nfs_client_id_t *conf;
	nfs_client_id_t *unconf;
	int rc;
	char *temp;
	bool update;
	uint32_t server_pnfs_flags = 0;
	sockaddr_t *server_addr = NULL;
	sockaddr_t *client_addr = NULL;
	uint32_t server_exflags = 0;

	/* Arguments and response */
	EXCHANGE_ID4args *const arg_EXCHANGE_ID4 =
		&op->nfs_argop4_u.opexchange_id;
	client_owner4 *const clientowner = &arg_EXCHANGE_ID4->eia_clientowner;
	EXCHANGE_ID4res *const res_EXCHANGE_ID4 =
		&resp->nfs_resop4_u.opexchange_id;
	EXCHANGE_ID4resok *const res_EXCHANGE_ID4_ok =
		&resp->nfs_resop4_u.opexchange_id.EXCHANGE_ID4res_u.eir_resok4;
	uint32_t resp_size = EXCHANGE_ID_BASE_RESP_SIZE;
	int owner_len, scope_len, major_id_len;
	char ipname[SOCK_NAME_MAX];

	GSH_AUTO_TRACEPOINT(
		nfs4, op_exchange_id_start, TRACE_INFO,
		"EXCHANGE_ID arg: verifier={} ownerid={} flags={} state_protect={}",
		TP_VERIFIER(arg_EXCHANGE_ID4->eia_clientowner.co_verifier),
		TP_BYTE_ARR(clientowner->co_ownerid.co_ownerid_val,
			    clientowner->co_ownerid.co_ownerid_len),
		arg_EXCHANGE_ID4->eia_flags,
		arg_EXCHANGE_ID4->eia_state_protect.spa_how);

	resp->resop = NFS4_OP_EXCHANGE_ID;

	if (data->minorversion == 0) {
		res_EXCHANGE_ID4->eir_status = NFS4ERR_INVAL;
		return NFS_REQ_ERROR;
	}

	if ((arg_EXCHANGE_ID4->eia_flags &
	     ~(EXCHGID4_FLAG_SUPP_MOVED_REFER | EXCHGID4_FLAG_SUPP_MOVED_MIGR |
	       EXCHGID4_FLAG_BIND_PRINC_STATEID | EXCHGID4_FLAG_USE_NON_PNFS |
	       EXCHGID4_FLAG_USE_PNFS_MDS | EXCHGID4_FLAG_USE_PNFS_DS |
	       EXCHGID4_FLAG_UPD_CONFIRMED_REC_A)) != 0) {
		res_EXCHANGE_ID4->eir_status = NFS4ERR_INVAL;
		return NFS_REQ_ERROR;
	}

	/* These are currently set during init and must be set in future
	 * once Ganesha support runtime enabling of protocols,
	 * else strictly assert off */
	assert(cid_server_owner[0] != '\0');
	assert(cid_server_scope != NULL);

	owner_len = strlen(cid_server_owner);
	scope_len = strlen(cid_server_scope);

	/* Now check that the response will fit. Use 0 for
	 * eir_server_impl_id_len
	 */
	resp_size += RNDUP(owner_len) + RNDUP(scope_len) + 0;

	res_EXCHANGE_ID4->eir_status = check_resp_room(data, resp_size);

	if (res_EXCHANGE_ID4->eir_status != NFS4_OK)
		return NFS_REQ_ERROR;

	/*
	 * https://tools.ietf.org/html/rfc5661#page-309
	 * +--------------------------------------------------------+
	 * | Acceptable Results from EXCHANGE_ID                    |
	 * +--------------------------------------------------------+
	 * | EXCHGID4_FLAG_USE_PNFS_MDS                             |
	 * | EXCHGID4_FLAG_USE_PNFS_MDS | EXCHGID4_FLAG_USE_PNFS_DS |
	 * | EXCHGID4_FLAG_USE_PNFS_DS                              |
	 * | EXCHGID4_FLAG_USE_NON_PNFS                             |
	 * | EXCHGID4_FLAG_USE_PNFS_DS | EXCHGID4_FLAG_USE_NON_PNFS |
	 * +--------------------------------------------------------+
	 */

	/* If client did not ask for pNFS related server roles than just set
	   server roles */
	if ((arg_EXCHANGE_ID4->eia_flags & EXCHGID4_FLAG_MASK_PNFS) == 0) {
		if (nfs_param.nfsv4_param.pnfs_mds)
			server_pnfs_flags |= EXCHGID4_FLAG_USE_PNFS_MDS;
		else
			server_pnfs_flags |= EXCHGID4_FLAG_USE_NON_PNFS;
		if (nfs_param.nfsv4_param.pnfs_ds)
			server_pnfs_flags |= EXCHGID4_FLAG_USE_PNFS_DS;
	}
	/* If client did ask for pNFS related server roles than try to match the
	   server roles to the client request. */
	else {
		if ((arg_EXCHANGE_ID4->eia_flags &
		     EXCHGID4_FLAG_USE_PNFS_MDS) &&
		    (nfs_param.nfsv4_param.pnfs_mds))
			server_pnfs_flags |= EXCHGID4_FLAG_USE_PNFS_MDS;
		else
			server_pnfs_flags |= EXCHGID4_FLAG_USE_NON_PNFS;
		if ((arg_EXCHANGE_ID4->eia_flags & EXCHGID4_FLAG_USE_PNFS_DS) &&
		    (nfs_param.nfsv4_param.pnfs_ds))
			server_pnfs_flags |= EXCHGID4_FLAG_USE_PNFS_DS;
	}

	LogDebug(COMPONENT_CLIENTID,
		 "EXCHANGE_ID pnfs_flags 0x%08x eia_flags 0x%08x",
		 server_pnfs_flags, arg_EXCHANGE_ID4->eia_flags);

	update = (arg_EXCHANGE_ID4->eia_flags &
		  EXCHGID4_FLAG_UPD_CONFIRMED_REC_A) != 0;

	server_addr = svc_getrpclocal(data->req->rq_xprt);
	client_addr = svc_getrpccaller(data->req->rq_xprt);

#ifdef _USE_NFS_RDMA
	/* True if this xprt is RDMA enabled */
	if (data->req->rq_xprt->xp_rdma)
		server_exflags |= EXCHGID4_FLAG_RDMA_ESTABLISHED;
#endif

#ifdef USE_TLS
	if (data->req->rq_xprt->xp_tls.tls_established) {
		server_exflags |= EXCHGID4_FLAG_TLS_ESTABLISHED;
		if (data->req->rq_xprt->xp_tls.mtls)
			server_exflags |= EXCHGID4_FLAG_MTLS_ESTABLISHED;
	}
#endif
	/* Do we already have one or more records for client id (x)? */
	client_record = get_client_record(
		arg_EXCHANGE_ID4->eia_clientowner.co_ownerid.co_ownerid_val,
		arg_EXCHANGE_ID4->eia_clientowner.co_ownerid.co_ownerid_len,
		server_pnfs_flags, server_exflags, server_addr, client_addr);

	if (client_record == NULL) {
		/* Some major failure */
		LogCrit(COMPONENT_CLIENTID, "EXCHANGE_ID failed");
		res_EXCHANGE_ID4->eir_status = NFS4ERR_SERVERFAULT;
		return NFS_REQ_ERROR;
	}

	/*
	 * The following checks are based on RFC5661
	 *
	 * This attempts to implement the logic described in
	 * 18.35.4. IMPLEMENTATION
	 */

	PTHREAD_MUTEX_lock(&client_record->cr_mutex);

	conf = client_record->cr_confirmed_rec;

	if (conf != NULL) {
		/* Need a reference to the confirmed record for below */
		inc_client_id_ref(conf);
	}

	if (conf != NULL && !update) {
		/* EXCHGID4_FLAG_UPD_CONFIRMED_REC_A not set
		 *
		 * Compare the client credentials, but don't compare
		 * the client address.  Doing so interferes with
		 * trunking and the ability of a client to reconnect
		 * after being assigned a new address.
		 */
		if (!nfs_compare_clientcred(&conf->cid_credential,
					    &data->credential)) {
			PTHREAD_MUTEX_lock(&conf->cid_mutex);
			if (!valid_lease(conf, false) ||
			    (!client_id_has_state(conf)
#ifdef USE_TRANSPORT_IDENTITY
			     /* A client made from another machine is only
			      * replaced once its lease has ended, as
			      * client_id_has_state() does not see NFSv4.1
			      * opens and may say a live client has none.
			      */
			     && nfs_client_transport_ok(conf, &data->credential,
							"EXCHANGE_ID")
#endif
				     )) {
				PTHREAD_MUTEX_unlock(&conf->cid_mutex);

				/* CASE 3, client collisions, old
				 * clientid is expired
				 *
				 * Expire clientid and release our reference.
				 */
				nfs_client_id_expire(conf, false, true);
				dec_client_id_ref(conf);
				conf = NULL;
			} else {
				PTHREAD_MUTEX_unlock(&conf->cid_mutex);
				/* CASE 3, client collisions, old
				 * clientid is not expired
				 */

				res_EXCHANGE_ID4->eir_status =
					NFS4ERR_CLID_INUSE;

				/* Release our reference to the
				 * confirmed clientid.
				 */
				dec_client_id_ref(conf);
				goto out;
			}
		} else if (memcmp(arg_EXCHANGE_ID4->eia_clientowner.co_verifier,
				  conf->cid_incoming_verifier,
				  NFS4_VERIFIER_SIZE) == 0) {
			/* CASE 2, Non-Update on Existing Client ID
			 *
			 * Return what was last returned without
			 * changing any refcounts
			 */

			unconf = conf;
			res_EXCHANGE_ID4_ok->eir_flags |=
				EXCHGID4_FLAG_CONFIRMED_R;
			goto return_ok;
		} else {
			/* CASE 5, client restart */
			/** @todo FSF: expire old clientid? */
			dec_client_id_ref(conf);
		}
	} else if (conf != NULL) {
		/* EXCHGID4_FLAG_UPD_CONFIRMED_REC_A set */
		if (memcmp(arg_EXCHANGE_ID4->eia_clientowner.co_verifier,
			   conf->cid_incoming_verifier,
			   NFS4_VERIFIER_SIZE) == 0) {
			if (!nfs_compare_clientcred(&conf->cid_credential,
						    &data->credential) ||
			    op_ctx->client == NULL ||
			    conf->gsh_client == NULL ||
			    op_ctx->client != conf->gsh_client) {
				/* CASE 9, Update but wrong principal */
				res_EXCHANGE_ID4->eir_status = NFS4ERR_PERM;
			} else {
				/* CASE 6, Update */
				/** @todo: we don't track or handle the things
				 *         that are updated, but we can still
				 *         allow the update.
				 */
				LogDebug(COMPONENT_CLIENTID,
					 "EXCHANGE_ID Update ignored");
				unconf = conf;
				res_EXCHANGE_ID4_ok->eir_flags |=
					EXCHGID4_FLAG_CONFIRMED_R;
				goto return_ok;
			}
		} else {
			/* CASE 8, Update but wrong verifier */
			res_EXCHANGE_ID4->eir_status = NFS4ERR_NOT_SAME;
		}

		/* Release our reference to the confirmed clientid. */
		dec_client_id_ref(conf);

		goto out;
	} else if (conf == NULL && update) {
		/* CASE 7, Update but No Confirmed Record */
		res_EXCHANGE_ID4->eir_status = NFS4ERR_NOENT;
		goto out;
	}

	/* At this point, no matter what the case was above, we should
	 * remove any pre-existing unconfirmed record.
	 */

	unconf = client_record->cr_unconfirmed_rec;

	if (unconf != NULL) {
		/* CASE 4, replacement of unconfirmed record
		 *
		 * Delete the unconfirmed clientid record
		 * unhash the clientid record
		 */
		remove_unconfirmed_client_id(unconf);
	}

	/* Now we can proceed to build the new unconfirmed record. We
	 * have determined the clientid and setclientid_confirm values
	 * above.
	 */

	unconf = create_client_id(0, client_record, &data->credential,
				  data->minorversion);

	if (unconf == NULL) {
		/* Error already logged, return */
		res_EXCHANGE_ID4->eir_status = NFS4ERR_RESOURCE;
		goto out;
	}

	unconf->cid_create_session_sequence = 1;
	unconf->cid_create_session_slot.csr_status = NFS4ERR_SEQ_MISORDERED;

	glist_init(&unconf->cid_cb.v41.cb_session_list);

	memcpy(unconf->cid_incoming_verifier,
	       arg_EXCHANGE_ID4->eia_clientowner.co_verifier,
	       NFS4_VERIFIER_SIZE);

	/* Ganesha currently ignores client requested state-protection and
	 * always uses SP4_NONE
	 */
	unconf->cid_state_protect_how = SP4_NONE;

#ifdef USE_MACOS_QUIRKS
	/* @todo Remove with the last macOS quirk. */
	unconf->cid_macos = client_impl_is_macos(arg_EXCHANGE_ID4);
#endif

	rc = nfs_client_id_insert(unconf);

	if (rc != CLIENT_ID_SUCCESS) {
		/* Record is already freed, return. */
		res_EXCHANGE_ID4->eir_status =
			clientid_error_to_nfsstat_no_expire(rc);

		goto out;
	}

	sal_metrics__client_state_protection(
		arg_EXCHANGE_ID4->eia_state_protect.spa_how);

return_ok:

	/* Build the reply */
	res_EXCHANGE_ID4_ok->eir_clientid = unconf->cid_clientid;
	res_EXCHANGE_ID4_ok->eir_sequenceid =
		unconf->cid_create_session_sequence;

	res_EXCHANGE_ID4_ok->eir_flags |= client_record->cr_pnfs_flags;
	res_EXCHANGE_ID4_ok->eir_flags |= EXCHGID4_FLAG_SUPP_MOVED_REFER;

	res_EXCHANGE_ID4_ok->eir_state_protect.spr_how =
		unconf->cid_state_protect_how;

	if (nfs_param.nfsv4_param.virtual_server) {
		if (!sprint_sockip(server_addr, ipname, sizeof(ipname)))
			(void)strlcpy(ipname, "<unknown>", sizeof(ipname));

		major_id_len = owner_len + strlen(ipname);
	} else {
		major_id_len = owner_len;
	}

	temp = gsh_malloc(major_id_len + 1, MEM_COMP_PROTOCOL);

	/* Copy cid_server_owner plus terminating NUL */
	memcpy(temp, cid_server_owner, owner_len + 1);

	LogDebug(COMPONENT_CLIENTID, "EXCHANGE_ID major_id %s", temp);

	if (nfs_param.nfsv4_param.virtual_server) {
		/* Copy ipname + terminating NUL */
		memcpy(temp + owner_len, ipname, major_id_len - owner_len + 1);
	}

	res_EXCHANGE_ID4_ok->eir_server_owner.so_major_id.so_major_id_len =
		major_id_len;
	res_EXCHANGE_ID4_ok->eir_server_owner.so_major_id.so_major_id_val =
		temp;

	res_EXCHANGE_ID4_ok->eir_server_owner.so_minor_id = 0;

	temp = gsh_malloc(scope_len + 1, MEM_COMP_PROTOCOL);
	memcpy(temp, cid_server_scope, scope_len + 1);

	res_EXCHANGE_ID4_ok->eir_server_scope.eir_server_scope_len =
		scope_len + 1;
	res_EXCHANGE_ID4_ok->eir_server_scope.eir_server_scope_val = temp;

	res_EXCHANGE_ID4_ok->eir_server_impl_id.eir_server_impl_id_len = 0;
	res_EXCHANGE_ID4_ok->eir_server_impl_id.eir_server_impl_id_val = NULL;

	res_EXCHANGE_ID4->eir_status = NFS4_OK;

	if (unconf == conf) {
		/* We just updated a confirmed clientid, release the refcount
		 * now.
		 */
		dec_client_id_ref(conf);
	}

out:

	PTHREAD_MUTEX_unlock(&client_record->cr_mutex);

	/* Release our reference to the client record */
	dec_client_record_ref(client_record);

	GSH_AUTO_TRACEPOINT(
		nfs4, op_exchange_id_end, TRACE_INFO,
		"EXCHANGE_ID res: status={} clientid={} flags={} sequenceid={} state_protect={} minor_id={}",
		res_EXCHANGE_ID4->eir_status, res_EXCHANGE_ID4_ok->eir_clientid,
		res_EXCHANGE_ID4_ok->eir_flags,
		res_EXCHANGE_ID4_ok->eir_sequenceid,
		res_EXCHANGE_ID4_ok->eir_state_protect.spr_how,
		res_EXCHANGE_ID4_ok->eir_server_owner.so_minor_id);
	return nfsstat4_to_nfs_req_result(res_EXCHANGE_ID4->eir_status);
}

/**
 * @brief free memory allocated for nfs4_op_exchange_id result
 *
 * @param[in,out] resp Pointer to nfs4_op results
 */
void nfs4_op_exchange_id_Free(nfs_resop4 *res)
{
	EXCHANGE_ID4res *resp = &res->nfs_resop4_u.opexchange_id;
	EXCHANGE_ID4resok *resok = &resp->EXCHANGE_ID4res_u.eir_resok4;

	if (resp->eir_status == NFS4_OK) {
		gsh_free(resok->eir_server_scope.eir_server_scope_val,
			 MEM_COMP_PROTOCOL);
		gsh_free(resok->eir_server_owner.so_major_id.so_major_id_val,
			 MEM_COMP_PROTOCOL);
		gsh_free(resok->eir_server_impl_id.eir_server_impl_id_val,
			 MEM_COMP_PROTOCOL);
	}
}
