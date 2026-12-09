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
 * @file    nfs4_op_open_downgrade.c
 * @brief   Routines used for managing the NFS4 COMPOUND functions.
 *
 * Routines used for managing the NFS4 COMPOUND functions.
 */
#include "config.h"
#include "log.h"
#include "nfs4.h"
#include "nfs_core.h"
#include "sal_functions.h"
#include "nfs_proto_functions.h"
#include "nfs_proto_tools.h"
#include "fsal.h"

/**
 * @brief NFS4_OP_OPEN_DOWNGRADE
 *
 * This function implements the NFS4_OP_OPEN_DOWNGRADE operation.
 *
 * @param[in]     op   Arguments for nfs4_op
 * @param[in,out] data Compound request's data
 * @param[out]    resp Results for nfs4_op
 *
 * @return per RFC5661, p. 370
 *
 */
static nfsstat4 nfs4_do_open_downgrade_locked(struct nfs_argop4 *op,
					      compound_data_t *data,
					      state_owner_t *owner,
					      state_t *state, char **cause);

enum nfs_req_result nfs4_op_open_downgrade(struct nfs_argop4 *op,
					   compound_data_t *data,
					   struct nfs_resop4 *resp)
{
	OPEN_DOWNGRADE4args *const arg_OPEN_DOWNGRADE4 =
		&op->nfs_argop4_u.opopen_downgrade;
	OPEN_DOWNGRADE4res *const res_OPEN_DOWNGRADE4 =
		&resp->nfs_resop4_u.opopen_downgrade;
	OPEN_DOWNGRADE4resok *resok =
		&res_OPEN_DOWNGRADE4->OPEN_DOWNGRADE4res_u.resok4;
	state_t *state_found = NULL;
	state_owner_t *open_owner = NULL;
	struct fsal_obj_handle *state_obj = NULL;
	bool state_handle_lock_held = false;
	int rc;
	const char *tag = "OPEN_DOWNGRADE";
	char *cause = "";

	resp->resop = NFS4_OP_OPEN_DOWNGRADE;
	res_OPEN_DOWNGRADE4->status = NFS4_OK;

	/* Do basic checks on a filehandle */
	res_OPEN_DOWNGRADE4->status =
		nfs4_sanity_check_FH(data, NO_FILE_TYPE, false);

	if (res_OPEN_DOWNGRADE4->status != NFS4_OK)
		return NFS_REQ_ERROR;

	/* Open downgrade is done only on a file */
	if (data->current_filetype != REGULAR_FILE) {
		res_OPEN_DOWNGRADE4->status = NFS4ERR_INVAL;
		return NFS_REQ_ERROR;
	}

	/* Check stateid correctness and lock state & seqid */
	rc = nfs4_check_stateid_acquire_state_lock(
		&arg_OPEN_DOWNGRADE4->open_stateid, data->current_obj, data,
		STATEID_SPECIAL_FOR_LOCK, arg_OPEN_DOWNGRADE4->seqid,
		data->minorversion == 0,
		/*should_lock=*/true, tag, &state_found, &state_obj,
		&open_owner, &state_handle_lock_held);

	if (rc != NFS4_OK && rc != NFS4ERR_REPLAY) {
		res_OPEN_DOWNGRADE4->status = rc;
		LogDebug(
			COMPONENT_STATE,
			"OPEN_DOWNGRADE failed nfs4_check_stateid_acquire_state_lock");
		return NFS_REQ_ERROR;
	}

	if (state_found == NULL || open_owner == NULL || state_obj == NULL) {
		/* Unexpected, but something just went stale. */
		res_OPEN_DOWNGRADE4->status = NFS4ERR_STALE;
		goto out;
	}

	/* RFC 8881 8.2.4: OPEN_DOWNGRADE requires an open stateid */
	if (state_found->state_type != STATE_TYPE_SHARE) {
		res_OPEN_DOWNGRADE4->status = NFS4ERR_BAD_STATEID;
		goto out;
	}

	/* Check seqid */
	if (data->minorversion == 0) {
		PTHREAD_MUTEX_lock(&open_owner->so_mutex);
		if (!Check_nfs4_seqid_locked(open_owner,
					     arg_OPEN_DOWNGRADE4->seqid, op,
					     state_obj, resp, tag)) {
			/* Response is all setup for us and LogDebug told what
			 * was wrong
			 */
			PTHREAD_MUTEX_unlock(&open_owner->so_mutex);
			goto out;
		}
		PTHREAD_MUTEX_unlock(&open_owner->so_mutex);
	}

	/* What kind of open is it ? */
	LogFullDebug(COMPONENT_STATE,
		     "OPEN_DOWNGRADE: Share Deny = %d Share Access = %d ",
		     arg_OPEN_DOWNGRADE4->share_deny,
		     arg_OPEN_DOWNGRADE4->share_access);

	res_OPEN_DOWNGRADE4->status =
		nfs4_do_open_downgrade_locked(op, data, open_owner, state_found,
					      &cause);

	if (res_OPEN_DOWNGRADE4->status != NFS4_OK) {
		LogEvent(COMPONENT_STATE, "Failed to open downgrade: %s",
			 cause);
		goto out;
	}

	/* Successful exit */
	res_OPEN_DOWNGRADE4->status = NFS4_OK;

	/* Handle stateid/seqid for success */
	update_stateid_locked(state_found, &resok->open_stateid, data, tag);

	/* Save the response in the open owner */
	if (data->minorversion == 0) {
		Copy_nfs4_state_req(open_owner, arg_OPEN_DOWNGRADE4->seqid, op,
				    state_obj, resp, tag);
	}

out:
	if (state_handle_lock_held) {
		STATELOCK_unlock(state_obj);
		state_handle_lock_held = false;
	}
	if (open_owner != NULL) {
		dec_state_owner_ref(open_owner);
	}
	if (state_obj != NULL) {
		state_obj->obj_ops->put_ref(state_obj);
	}
	if (state_found != NULL) {
		dec_state_t_ref(state_found);
	}

	return nfsstat4_to_nfs_req_result(res_OPEN_DOWNGRADE4->status);
} /* nfs4_op_opendowngrade */

/**
 * @brief Free memory allocated for OPEN_DOWNGRADE result
 *
 * This function frees any memory allocated for the result of the
 * NFS4_OP_OPEN_DOWNGRADE operation.
 *
 * @param[in,out] resp nfs4_op results
 */
void nfs4_op_open_downgrade_Free(nfs_resop4 *resp)
{
	/* Nothing to be done */
}

void nfs4_op_open_downgrade_CopyRes(OPEN_DOWNGRADE4res *res_dst,
				    OPEN_DOWNGRADE4res *res_src)
{
	/* Nothing to deep copy */
}

/*
 * RFC 7530 §16.19.4 / RFC 5661 §18.18.3: the downgrade target must be the
 * union of some subset of the exact share mode values used in prior OPEN calls
 * (each recorded as (1 << mode) in share_access_prev / share_deny_prev).
 *
 * Special case for target == BOTH (read_bit | write_bit): BOTH is also valid
 * when READ and WRITE were each opened individually rather than as a single
 * BOTH call, because their union equals BOTH and the client effectively holds
 * all the rights that BOTH represents.
 */
static bool share_downgrade_allowed(unsigned int prev, unsigned int target,
				    unsigned int read_bit,
				    unsigned int write_bit)
{
	unsigned int both_bit = read_bit | write_bit;

	if (target == both_bit)
		return (prev & (1u << both_bit)) != 0 ||
		       ((prev & (1u << read_bit)) != 0 &&
			(prev & (1u << write_bit)) != 0);
	return (prev & (1u << target)) != 0;
}

/**
 * @note This function expects the caller to hold the following locks:
 *       - STATELOCK_lock(data->current_obj)
 */
static nfsstat4 nfs4_do_open_downgrade_locked(struct nfs_argop4 *op,
					      compound_data_t *data,
					      state_owner_t *owner,
					      state_t *state, char **cause)
{
	state_status_t state_status;
	OPEN_DOWNGRADE4args *args = &op->nfs_argop4_u.opopen_downgrade;
	fsal_status_t fsal_status;
	fsal_openflags_t openflags = 0;

	LogFullDebug(
		COMPONENT_STATE,
		"Open downgrade current access=%x deny=%x access_prev=%x deny_prev=%x",
		state->state_data.share.share_access,
		state->state_data.share.share_deny,
		state->state_data.share.share_access_prev,
		state->state_data.share.share_deny_prev);

	LogFullDebug(COMPONENT_STATE, "Open downgrade to access=%x deny=%x",
		     args->share_access, args->share_deny);

	/* Check if given share access is subset of current share access */
	if ((state->state_data.share.share_access & args->share_access) !=
	    (args->share_access)) {
		/* Open share access is not a superset of
		 * downgrade share access
		 */
		*cause = " (invalid share access for downgrade)";
		return NFS4ERR_INVAL;
	}

	/* Check if given share deny is subset of current share deny */
	if ((state->state_data.share.share_deny & args->share_deny) !=
	    (args->share_deny)) {
		/* Open share deny is not a superset of
		 * downgrade share deny
		 */
		*cause = " (invalid share deny for downgrade)";
		return NFS4ERR_INVAL;
	}

	if (!share_downgrade_allowed(state->state_data.share.share_access_prev,
				     args->share_access,
				     OPEN4_SHARE_ACCESS_READ,
				     OPEN4_SHARE_ACCESS_WRITE) ||
	    !share_downgrade_allowed(state->state_data.share.share_deny_prev,
				     args->share_deny, OPEN4_SHARE_DENY_READ,
				     OPEN4_SHARE_DENY_WRITE)) {
		*cause = " (share access or deny never seen before)";
		return NFS4ERR_INVAL;
	}

	if ((args->share_access & OPEN4_SHARE_ACCESS_READ) != 0)
		openflags |= FSAL_O_READ;

	if ((args->share_access & OPEN4_SHARE_ACCESS_WRITE) != 0)
		openflags |= FSAL_O_WRITE;

	if ((args->share_deny & OPEN4_SHARE_DENY_READ) != 0)
		openflags |= FSAL_O_DENY_READ;

	if ((args->share_deny & OPEN4_SHARE_DENY_WRITE) != 0)
		openflags |= FSAL_O_DENY_WRITE_MAND;

	/*
	 * Losing WRITE: revoke any write delegation tied to this open before
	 * reopen2 so FSAL_CEPH does not deadlock in break_deleg, and so NFS
	 * state does not keep a write deleg after write access is removed.
	 */
	if ((state->state_data.share.share_access & OPEN4_SHARE_ACCESS_WRITE) !=
		    0 &&
	    (args->share_access & OPEN4_SHARE_ACCESS_WRITE) == 0) {
		struct glist_head *glist, *glistn;
		struct fsal_obj_handle *obj = data->current_obj;

		glist_for_each_safe(glist, glistn,
				    &obj->state_hdl->file.list_of_states) {
			state_t *dstate =
				glist_entry(glist, state_t, state_list);

			if (dstate->state_type != STATE_TYPE_DELEG)
				continue;
			if (memcmp(dstate->state_data.deleg.openstate_key,
				   state->stateid_other, OTHERSIZE) != 0)
				continue;
			if (dstate->state_data.deleg.sd_type !=
				    OPEN_DELEGATE_WRITE &&
			    dstate->state_data.deleg.sd_type !=
				    OPEN_DELEGATE_WRITE_ATTRS_DELEG)
				continue;

			if (dstate->state_data.deleg.sd_state == DELEG_GRANTED)
				state_deleg_revoke(obj, dstate);
			else if (dstate->state_data.deleg.sd_state ==
				 DELEG_RECALL_WIP)
				(void)release_lease_lock(obj, dstate);
		}
	}

	fsal_status = fsal_reopen2(data->current_obj, state, openflags, true);

	state_status = state_error_convert(fsal_status);

	if (state_status != STATE_SUCCESS) {
		*cause = " (state_share_downgrade failed)";
		return NFS4ERR_SERVERFAULT;
	}
	return NFS4_OK;
}
