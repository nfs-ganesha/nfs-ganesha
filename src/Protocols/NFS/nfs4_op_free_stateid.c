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
 * @file    nfs4_op_free_stateid.c
 * @brief   Routines used for managing the NFS4 COMPOUND functions.
 *
 * Routines used for managing the NFS4 COMPOUND functions.
 *
 *
 */
#include "config.h"
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include "hashtable.h"
#include "log.h"
#include "nfs4.h"
#include "nfs_core.h"
#include "sal_functions.h"
#include "nfs_proto_functions.h"
#include "nfs_proto_tools.h"
#include "gsh_list.h"

#include "gsh_lttng/gsh_lttng.h"
#if defined(USE_LTTNG) && !defined(LTTNG_PARSING)
#include "gsh_lttng/generated_traces/nfs4.h"
#endif

/**
 *
 * @brief The NFS4_OP_FREE_STATEID operation.
 *
 * This function implements the NFS4_OP_FREE_STATEID operation in
 * nfs4_Compound.
 *
 * @param[in]     op    Arguments for nfs4_op
 * @param[in,out] data  Compound request's data
 * @param[out]    resp  Results for nfs4_op
 *
 * @return per RFC5661 pp. 364-5
 *
 * @see nfs4_Compound
 */

#ifdef USE_MACOS_QUIRKS
/**
 * @brief Whether to accept FREE_STATEID of the anonymous stateid
 *
 * A macOS lock owner gets no stateid from the server if its first LOCK
 * failed (NFS4ERR_OPENMODE for an flock() or O_EXLOCK exclusive lock on a
 * file opened read-only, say). macOS frees the owner's stateid anyway when the
 * file is closed, and that stateid is still all zeros. RFC 8881 8.2.3 only
 * allows the anonymous stateid on READ, WRITE and SETATTR, so the server
 * rightly answers NFS4ERR_BAD_STATEID, which sends macOS into state
 * recovery, and recovery then waits on the close that is still in progress,
 * so every later operation on the mount hangs. Freeing the anonymous stateid
 * frees nothing, so with macOS_quirk_free_anonymous_stateid we answer
 * NFS4_OK. The server never hands out an all-zero "other", so no real
 * stateid matches.
 *
 * @todo Remove once macOS is fixed.
 *
 * @param[in] stateid  The stateid to free
 *
 * @return true to answer NFS4_OK without looking further.
 */
static bool free_anonymous_stateid_quirk(const stateid4 *stateid)
{
	static const char zeros[OTHERSIZE];

	if (stateid->seqid != 0 ||
	    memcmp(stateid->other, zeros, OTHERSIZE) != 0)
		return false;

	if (!macos_quirk_applies(
		    nfs_param.nfsv4_param.macos_quirk_free_anonymous_stateid))
		return false;

	LogDebug(
		COMPONENT_STATE,
		"FREE_STATEID of the anonymous stateid (macOS_quirk_free_anonymous_stateid)");
	return true;
}
#endif

enum nfs_req_result nfs4_op_free_stateid(struct nfs_argop4 *op,
					 compound_data_t *data,
					 struct nfs_resop4 *resp)
{
	FREE_STATEID4args *const arg_FREE_STATEID4
		__attribute__((unused)) = &op->nfs_argop4_u.opfree_stateid;
	FREE_STATEID4res *const res_FREE_STATEID4 =
		&resp->nfs_resop4_u.opfree_stateid;
	state_t *state;
	struct saved_export_context saved;
	struct gsh_export *export;
	struct fsal_obj_handle *obj;

	GSH_AUTO_TRACEPOINT(
		nfs4, op_free_stateid_start, TRACE_INFO,
		"FREE_STATEID arg: seqid={} other={}",
		arg_FREE_STATEID4->fsa_stateid.seqid,
		TP_BYTE_ARR(arg_FREE_STATEID4->fsa_stateid.other,
			    sizeof(arg_FREE_STATEID4->fsa_stateid.other) /
				    sizeof(arg_FREE_STATEID4->fsa_stateid
						   .other[0])));

	resp->resop = NFS4_OP_FREE_STATEID;

	if (data->minorversion == 0) {
		res_FREE_STATEID4->fsr_status = NFS4ERR_INVAL;
		return NFS_REQ_ERROR;
	}

	/* Per RFC 5661 requires FREE_STATEID to return NFS4_OK when the
	 * target is a revoked delegation stateid. This block removes
	 * the stateid from the revoked list and updates the client’s
	 * session flags if no other revoked delegations remain.
	 */
	if (is_stateid_revoked(&arg_FREE_STATEID4->fsa_stateid)) {
		nfs_client_id_t *clientid =
			(data->session != NULL) ? data->session->clientid_record
						: NULL;
		clientid4 sid_clientid;

		/* RFC 8881 section 8.2.4: a stateid that belongs to another
		 * client ID is a bad stateid. The client ID is the first
		 * part of the stateid's other field.
		 */
		memcpy(&sid_clientid, arg_FREE_STATEID4->fsa_stateid.other,
		       sizeof(sid_clientid));
		if (clientid == NULL ||
		    sid_clientid != clientid->cid_clientid) {
			res_FREE_STATEID4->fsr_status = NFS4ERR_BAD_STATEID;
			return NFS_REQ_ERROR;
		}

		/* Atomically remove stateid and clear session flags if no
		 * more remain.
		 */
		if (atomic_remove_revoked_and_clear_flags(
			    &arg_FREE_STATEID4->fsa_stateid, clientid)) {
			LogDebug(COMPONENT_STATE,
				 "Cleared session flags for client 0x%llx",
				 (unsigned long long)clientid->cid_clientid);
		} else if (clientid != NULL) {
			LogDebug(COMPONENT_STATE,
				 "Keep session flags for client 0x%llx",
				 (unsigned long long)clientid->cid_clientid);
		}

		res_FREE_STATEID4->fsr_status = NFS4_OK;
		return NFS_REQ_OK;
	}

#ifdef USE_MACOS_QUIRKS
	/* @todo Remove once macOS is fixed. */
	if (free_anonymous_stateid_quirk(&arg_FREE_STATEID4->fsa_stateid)) {
		res_FREE_STATEID4->fsr_status = NFS4_OK;
		return NFS_REQ_OK;
	}
#endif

	res_FREE_STATEID4->fsr_status =
		nfs4_Check_Stateid(&arg_FREE_STATEID4->fsa_stateid, NULL,
				   &state, data, STATEID_SPECIAL_CURRENT, 0,
				   false, "FREE_STATEID");

	if (res_FREE_STATEID4->fsr_status != NFS4_OK)
		return NFS_REQ_ERROR;

	if (!get_state_obj_export_owner_refs(state, &obj, &export, NULL)) {
		/* If this happens, something is going stale, just return
		 * NFS4ERR_BAD_STATEID, whatever is going stale will become
		 * more apparent to the client soon...
		 */
		res_FREE_STATEID4->fsr_status = NFS4ERR_BAD_STATEID;
		dec_state_t_ref(state);
		return NFS_REQ_ERROR;
	}

	save_op_context_export_and_set_export(&saved, export);

	STATELOCK_lock(obj);
	if (state->state_type == STATE_TYPE_LOCK &&
	    glist_empty(&state->state_data.lock.state_locklist)) {
		/* At the moment, only return success for a lock stateid with
		 * no locks.
		 */
		/** @todo: Do we also have to handle other kinds of stateids?
		 */
		res_FREE_STATEID4->fsr_status = NFS4_OK;
		state_del_locked(state);
	} else {
		res_FREE_STATEID4->fsr_status = NFS4ERR_LOCKS_HELD;
	}
	STATELOCK_unlock(obj);

	dec_state_t_ref(state);
	obj->obj_ops->put_ref(obj);
	restore_op_context_export(&saved);

	GSH_AUTO_TRACEPOINT(nfs4, op_free_stateid_end, TRACE_INFO,
			    "FREE_STATEID res: status={}",
			    res_FREE_STATEID4->fsr_status);
	return nfsstat4_to_nfs_req_result(res_FREE_STATEID4->fsr_status);

} /* nfs41_op_free_stateid */

/**
 * @brief free memory allocated for FREE_STATEID result
 *
 * This function frees memory allocated for the NFS4_OP_FREE_STATEID
 * result.
 *
 * @param[in,out] resp nfs4_op results
 *
 */
void nfs4_op_free_stateid_Free(nfs_resop4 *resp)
{
	/* Nothing to be done */
}
