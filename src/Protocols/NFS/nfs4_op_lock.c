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
 * @file    nfs4_op_lock.c
 * @brief   Implementation of NFS4_OP_LOCK
 */
#include "config.h"
#include "log.h"
#include "fsal.h"
#include "nfs_core.h"
#include "sal_functions.h"
#include "nfs_proto_functions.h"
#include "nfs_proto_tools.h"
#include "gsh_list.h"
#include "export_mgr.h"
#include "nfs_exports.h"
#include "nfs_rpc_callback.h"

#include "gsh_lttng/gsh_lttng.h"
#if defined(USE_LTTNG) && !defined(LTTNG_PARSING)
#include "gsh_lttng/generated_traces/nfs4.h"
#endif

static const char *lock_tag = "LOCK";

/**
 * @brief The NFS4_OP_LOCK operation.
 *
 * This function implements the NFS4_OP_LOCK operation.
 *
 * @param[in]     op   Arguments for nfs4_op
 * @param[in,out] data Compound request's data
 * @param[out]    resp Results for nfs4_op
 *
 * @return per RFC 5661, pp. 367-8
 *
 * @see nfs4_Compound
 *
 */

#define SUCCESS_RESP_SIZE (sizeof(nfsstat4) + sizeof(stateid4))

static void notify_granted_completion(rpc_call_t *call)
{
	if (call->chan->type == RPC_CHAN_V41)
		nfs41_release_single(call);
}

static state_status_t nfsv4_granted_callback(struct fsal_obj_handle *obj,
					     state_lock_entry_t *lock_entry)
{
	LogFullDebug(COMPONENT_NFS_V4_LOCK, "Sending granted callback");

	int ret;
	nfs_cb_argop4 argop;
	CB_NOTIFY_LOCK4args *argslock = &argop.nfs_cb_argop4_u.opcbnotify_lock;
	state_nfsv4_block_data_t *bdata =
		&lock_entry->sle_block_data->sbd_prot.sbd_v4;
	nfs_client_id_t *clientrec =
		lock_entry->sle_owner->so_owner.so_nfs4_owner.so_clientrec;

	argop.argop = NFS4_OP_CB_NOTIFY_LOCK;
	if (!nfs4_FSALToFhandle(true, &argslock->cnla_fh, obj,
				lock_entry->sle_export)) {
		LogCrit(COMPONENT_NFS_V4_LOCK, "Failed allocating handle");
		return STATE_LOCK_BLOCKED;
	}
	argslock->cnla_lock_owner.owner.owner_val =
		gsh_calloc(1, lock_entry->sle_owner->so_owner_len,
			   MEM_COMP_STATE);
	argslock->cnla_lock_owner.owner.owner_len =
		lock_entry->sle_owner->so_owner_len;
	memcpy(argslock->cnla_lock_owner.owner.owner_val,
	       lock_entry->sle_owner->so_owner_val,
	       lock_entry->sle_owner->so_owner_len);

	argslock->cnla_lock_owner.clientid =
		lock_entry->sle_owner->so_owner.so_nfs4_owner.so_clientid;

	ret = nfs_rpc_cb_single(clientrec, &argop, NULL,
				notify_granted_completion, NULL);
	LogDebug(COMPONENT_FSAL_UP, "nfs_rpc_cb_single returned %d", ret);

	bdata->snbd_notified_eligible_time = time(NULL);

	gsh_free(argslock->cnla_lock_owner.owner.owner_val, MEM_COMP_STATE);
	nfs4_freeFH(&argslock->cnla_fh);

	if (ret != 0) {
		/*
		 * The RPC send failed (e.g. transport destroyed mid-flight).
		 * Return a non-blocked, non-success status so try_to_grant_lock
		 * removes this entry and allows the next blocked client to be
		 * considered.
		 */
		LogWarn(COMPONENT_NFS_V4_LOCK,
			"Granted callback RPC failed (%d) for client %p;"
			" removing blocked lock entry",
			ret, clientrec);
		return STATE_ESTALE;
	}

	return STATE_SUCCESS;
}

/**
 * @brief Whether to grant a WRITE lock on a read-only open
 *
 * A WRITE lock is an exclusive lock. It stops other owners from locking the
 * range, but does not let the client write. Writes through a read-only open
 * are still refused. NFS clients send an exclusive flock() or O_EXLOCK as a
 * WRITE lock on the whole file, on whatever open the program has, and macOS
 * allows those on a file opened read-only. RFC 8881 18.10.4 leaves it to the
 * server whether to grant them.
 *
 * POSIX only lets a process take an exclusive fcntl() lock on a file it has
 * opened for writing. To hold the lock, FSAL_VFS opens the file again for
 * each lock state, read/write, separately from the client's read-only open
 * (fsal_start_io() with open_for_locks). That open only succeeds if the user
 * has permission to write the file, so with Allow_Write_Lock_On_Read_Open,
 * grant the lock only if the user has that permission and the export lets
 * the client write. CEPH, GPFS, SaunaFS and LizardFS open the file the same
 * way. FSAL_GLUSTER uses the client's read-only open, so Gluster may still
 * refuse the lock. MEM, RGW and PROXY_V4 don't support locks.
 *
 * @param[in] obj  The file to be locked
 *
 * @return true to grant the WRITE lock.
 */
static bool write_lock_on_read_open_allowed(struct fsal_obj_handle *obj)
{
	if (!nfs_param.nfsv4_param.allow_write_lock_on_read_open)
		return false;

	/* A client that may not write here couldn't have opened the file for
	 * writing, so it doesn't get a WRITE lock either. fsal_access() only
	 * checks the file's mode and ACL.
	 */
	if (!(op_ctx->export_perms.options & EXPORT_OPTION_WRITE_ACCESS))
		return false;

	return FSAL_IS_SUCCESS(fsal_access(obj, FSAL_WRITE_ACCESS));
}

/**
 * @brief Whether a LOCK is in the right order with RECLAIM_COMPLETE
 *
 * RFC 8881 18.51.3: once an NFSv4.1 client has sent RECLAIM_COMPLETE,
 * the client's reclaims get NFS4ERR_NO_GRACE. Before RECLAIM_COMPLETE,
 * the client's non-reclaim locking operations get NFS4ERR_GRACE. OPEN
 * makes the same checks for CLAIM_NULL, CLAIM_FH and CLAIM_PREVIOUS.
 *
 * @param[in] data      Compound request's data
 * @param[in] clientid  The client locking
 * @param[in] reclaim   Whether this LOCK is a reclaim
 *
 * @return true if the LOCK may go on to the grace checks.
 */
static bool lock_reclaim_order_ok(compound_data_t *data,
				  nfs_client_id_t *clientid, bool reclaim)
{
	if (data->minorversion == 0)
		return true;

#ifdef USE_MACOS_QUIRKS
	/* macOS_quirk_late_reclaim: reclaims are still accepted after the
	 * client's first, uncounted RECLAIM_COMPLETE
	 */
	if (reclaim && clientid->cid_reclaim_complete_uncounted)
		return true;
#endif

	return reclaim != clientid->cid_cb.v41.cid_reclaim_complete;
}

/**
 * @brief NFSv4 byte-range locks live on the lock state's own fd
 *
 * Stacked FSALs forward fs_supports to the FSAL that locks.
 * When false, the lock is on the related open's fd and must
 * stay with that open.
 */
static bool lock_stateid_has_own_fd(void)
{
	struct fsal_export *exp = op_ctx->fsal_export;

	if (exp == NULL)
		return false;

	return exp->exp_ops.fs_supports(exp, fso_lock_stateid_has_own_fd);
}

/**
 * @brief Point a lock owner at the open used by this LOCK
 *
 * Caller holds STATELOCK. so_mutex is taken after it.
 */
static void reassociate_lock_open(state_owner_t *lock_owner,
				  state_owner_t *open_owner)
{
	state_owner_t *old;
	char str1[LOG_BUFF_LEN / 2] = "\0";
	char str2[LOG_BUFF_LEN / 2] = "\0";
	struct display_buffer dspbuf1 = { sizeof(str1), str1, str1 };
	struct display_buffer dspbuf2 = { sizeof(str2), str2, str2 };

	PTHREAD_MUTEX_lock(&lock_owner->so_mutex);
	old = lock_owner->so_owner.so_nfs4_owner.so_related_owner;
	if (old != open_owner) {
		display_owner(&dspbuf1, open_owner);
		display_owner(&dspbuf2, lock_owner);
		LogInfo(COMPONENT_NFS_V4_LOCK,
			"Lock owner {%s} holds locks and is being associated with open {%s}",
			str2, str1);
		if (old != NULL)
			dec_state_owner_ref(old);
		inc_state_owner_ref(open_owner);
		lock_owner->so_owner.so_nfs4_owner.so_related_owner =
			open_owner;
	}
	PTHREAD_MUTEX_unlock(&lock_owner->so_mutex);
}

enum nfs_req_result nfs4_op_lock(struct nfs_argop4 *op, compound_data_t *data,
				 struct nfs_resop4 *resp)
{
	/* Shorter alias for arguments */
	LOCK4args *const arg_LOCK4 = &op->nfs_argop4_u.oplock;
	open_to_lock_owner4 *arg_open_owner =
		&arg_LOCK4->locker.locker4_u.open_owner;
	/* Shorter alias for response */
	LOCK4res *const res_LOCK4 = &resp->nfs_resop4_u.oplock;
	/* Status code from state calls */
	state_status_t state_status = STATE_SUCCESS;
	/* Data for lock state to be created */
	union state_data candidate_data;
	/* Status code for protocol functions */
	nfsstat4 nfs_status = 0;
	/* Created or found lock state */
	state_t *lock_state = NULL;
	/* Associated open state */
	state_t *state_open = NULL;
	/* The lock owner */
	state_owner_t *lock_owner = NULL;
	/* The open owner */
	state_owner_t *open_owner = NULL;
	/* The owner of a conflicting lock */
	state_owner_t *conflict_owner = NULL;
	/* The owner in which to store the response for NFSv4.0 */
	state_owner_t *resp_owner = NULL;
	/* Sequence ID, for NFSv4.0 */
	seqid4 seqid = 0;
	/* The client performing these operations */
	nfs_client_id_t *clientid = NULL;
	/* Name for the lock owner */
	state_nfs4_owner_name_t owner_name = {};
	/* Description of requested lock */
	fsal_lock_param_t lock_desc;
	/* Description of conflicting lock */
	fsal_lock_param_t conflict_desc;
	/* Whether to block */
	state_blocking_t blocking = STATE_NON_BLOCKING;
	/* Tracking data for the lock state */
	struct state_refer refer;
	/* Indicate if we let FSAL to handle requests during grace. */
	bool_t fsal_grace = false;
	bool_t have_grace_ref = false;
	int rc;
	struct fsal_obj_handle *obj = data->current_obj;
	bool st_lock_held = false;
	struct fsal_obj_handle *state_obj_from_stateid = NULL;
	uint64_t maxfilesize = op_ctx->fsal_export->exp_ops.fs_maxfilesize(
		op_ctx->fsal_export);
	bool new_lock_state = false;
	bool relink_lock_open = false;
	bool reassociate_related = false;
	enum nfs4_owner_note owner_note = NFS4_OWNER_NOTE_NONE;
	state_block_data_t *pblock_data = NULL;

	LogDebug(COMPONENT_NFS_V4_LOCK,
		 "Entering NFS v4 LOCK handler ----------------------");

	if (arg_LOCK4->locker.new_lock_owner) {
		GSH_AUTO_TRACEPOINT(
			nfs4, op_lock_start_new, TRACE_INFO,
			"LOCK arg: type={} reclaim={} offset={} length={} open_seqid={} stateid={} lock_seqid={}",
			arg_LOCK4->locktype, arg_LOCK4->reclaim,
			arg_LOCK4->offset, arg_LOCK4->length,
			arg_open_owner->open_seqid,
			arg_open_owner->open_stateid.seqid,
			arg_open_owner->lock_seqid);
		GSH_AUTO_TRACEPOINT(
			nfs4, op_lock_start_owner, TRACE_INFO,
			"LOCK arg: owner[{}]={}",
			arg_open_owner->lock_owner.owner.owner_len,
			TP_BYTE_ARR_TRUNCATED(
				arg_open_owner->lock_owner.owner.owner_val,
				arg_open_owner->lock_owner.owner.owner_len));
	} else
		GSH_AUTO_TRACEPOINT(
			nfs4, op_lock_start_existing, TRACE_INFO,
			"LOCK arg: type={} reclaim={} offset={} length={} stateid={} seqid={}",
			arg_LOCK4->locktype, arg_LOCK4->reclaim,
			arg_LOCK4->offset, arg_LOCK4->length,
			arg_LOCK4->locker.locker4_u.lock_owner.lock_stateid
				.seqid,
			arg_LOCK4->locker.locker4_u.lock_owner.lock_seqid);

	/* Initialize to sane starting values */
	resp->resop = NFS4_OP_LOCK;

	/* Before starting, make sure we have room for succeseful response so
	 * we don't have to undo a successful lock operation (that may not be
	 * reversible if it overlaps an existing lock).
	 */
	res_LOCK4->status = check_resp_room(data, SUCCESS_RESP_SIZE);

	if (res_LOCK4->status != NFS4_OK)
		return NFS_REQ_ERROR;

	/* Record the sequence info */
	if (data->minorversion > 0) {
		memcpy(refer.session, data->session->session_id,
		       sizeof(sessionid4));
		refer.sequence = data->sequence;
		refer.slotid = data->slotid;
	}

	res_LOCK4->status = nfs4_sanity_check_FH(data, REGULAR_FILE, false);

	if (res_LOCK4->status != NFS4_OK)
		return NFS_REQ_ERROR;

	/* Convert lock parameters to internal types */
	switch (arg_LOCK4->locktype) {
	case READW_LT:
		blocking = STATE_BLOCKING;
		/* Fall through */

	case READ_LT:
		lock_desc.lock_type = FSAL_LOCK_R;
		break;

	case WRITEW_LT:
		blocking = STATE_BLOCKING;
		/* Fall through */

	case WRITE_LT:
		lock_desc.lock_type = FSAL_LOCK_W;
		break;

	default:
		LogDebug(COMPONENT_NFS_V4_LOCK, "Invalid lock type");
		res_LOCK4->status = NFS4ERR_INVAL;
		return NFS_REQ_ERROR;
	}

	/* If blocking locks are disabled, treat blocking locks
	 * as non-blocking. */
	if (blocking == STATE_BLOCKING &&
	    !nfs_param.nfsv4_param.allow_blocking_locks) {
		LogDebug(
			COMPONENT_NFS_V4_LOCK,
			"Blocking locks are disabled, treating as non-blocking lock");
		blocking = STATE_NON_BLOCKING;
	}

	lock_desc.lock_start = arg_LOCK4->offset;
	lock_desc.lock_sle_type = FSAL_POSIX_LOCK;
	lock_desc.lock_reclaim = arg_LOCK4->reclaim;

	if (arg_LOCK4->length != STATE_LOCK_OFFSET_EOF)
		lock_desc.lock_length = arg_LOCK4->length;
	else
		lock_desc.lock_length = 0;

	if (arg_LOCK4->locker.new_lock_owner) {
		/* Check stateid correctness and get pointer to state */
		nfs_status = nfs4_Check_Stateid(
			&arg_open_owner->open_stateid, obj, &state_open, data,
			STATEID_SPECIAL_FOR_LOCK, arg_open_owner->open_seqid,
			data->minorversion == 0, lock_tag);

		if (nfs_status != NFS4_OK) {
			if (nfs_status == NFS4ERR_REPLAY) {
				open_owner = get_state_owner_ref(state_open);

				LogStateOwner("Open: ", open_owner);

				if (open_owner != NULL) {
					resp_owner = open_owner;
					seqid = arg_LOCK4->locker.locker4_u
							.open_owner.open_seqid;
					goto check_seqid;
				}
			}

			res_LOCK4->status = nfs_status;
			LogDebug(
				COMPONENT_NFS_V4_LOCK,
				"LOCK failed nfs4_Check_Stateid for open owner");
			goto out2;
		}

		open_owner = get_state_owner_ref(state_open);

		LogStateOwner("Open: ", open_owner);

		if (open_owner == NULL) {
			/* State is going stale. */
			res_LOCK4->status = NFS4ERR_STALE;
			LogDebug(
				COMPONENT_NFS_V4_LOCK,
				"LOCK failed nfs4_Check_Stateid, stale open owner");
			goto out2;
		}

		lock_state = NULL;
		lock_owner = NULL;
		resp_owner = open_owner;
		seqid = arg_open_owner->open_seqid;

		LogLock(COMPONENT_NFS_V4_LOCK, NIV_FULL_DEBUG,
			"LOCK New lock owner from open owner", obj, open_owner,
			&lock_desc);

		/* Check is the clientid is known or not */
		rc = nfs_client_id_get_confirmed(
			data->minorversion == 0
				? arg_open_owner->lock_owner.clientid
				: data->session->clientid,
			&clientid);

		if (rc != CLIENT_ID_SUCCESS) {
			res_LOCK4->status = clientid_error_to_nfsstat(rc);
			LogDebug(COMPONENT_NFS_V4_LOCK,
				 "LOCK failed nfs_client_id_get");
			goto out2;
		}

		if (isDebug(COMPONENT_CLIENTID) &&
		    (clientid !=
		     open_owner->so_owner.so_nfs4_owner.so_clientrec)) {
			char str_open[LOG_BUFF_LEN / 2] = "\0";
			struct display_buffer dspbuf_open = { sizeof(str_open),
							      str_open,
							      str_open };
			char str_lock[LOG_BUFF_LEN / 2] = "\0";
			struct display_buffer dspbuf_lock = { sizeof(str_lock),
							      str_lock,
							      str_lock };

			display_client_id_rec(
				&dspbuf_open,
				open_owner->so_owner.so_nfs4_owner.so_clientrec);
			display_client_id_rec(&dspbuf_lock, clientid);

			LogDebug(
				COMPONENT_CLIENTID,
				"Unexpected, new lock owner clientid {%s} doesn't match open owner clientid {%s}",
				str_lock, str_open);
		}

		/* The related stateid is already stored in state_open */

		/* An open state has been found. Check its type */
		if (state_open->state_type != STATE_TYPE_SHARE) {
			res_LOCK4->status = NFS4ERR_BAD_STATEID;
			LogDebug(COMPONENT_NFS_V4_LOCK,
				 "LOCK failed open stateid is not a SHARE");
			goto out2;
		}

		/* Is this lock_owner known ? */
		convert_nfs4_lock_owner(&arg_open_owner->lock_owner,
					&owner_name);
	} else {
		/* Existing lock owner Find the lock stateid From
		 * that, get the open_owner
		 *
		 * There was code here before to handle all-0 stateid,
		 * but that really doesn't apply - when we handle
		 * temporary locks for I/O operations (which is where
		 * we will see all-0 or all-1 stateid, those will not
		 * come in through nfs4_op_lock.
		 *
		 * Check stateid correctness and get pointer to state
		 */
		nfs_status = nfs4_check_stateid_acquire_state_lock(
			&arg_LOCK4->locker.locker4_u.lock_owner.lock_stateid,
			obj, data, STATEID_SPECIAL_FOR_LOCK,
			arg_LOCK4->locker.locker4_u.lock_owner.lock_seqid,
			data->minorversion == 0, /*should_lock=*/true, lock_tag,
			&lock_state, &state_obj_from_stateid, &lock_owner,
			&st_lock_held);

		if (nfs_status != NFS4_OK) {
			if (nfs_status == NFS4ERR_REPLAY) {
				LogStateOwner("Lock: ", lock_owner);

				if (lock_owner != NULL) {
					open_owner = lock_owner->so_owner
							     .so_nfs4_owner
							     .so_related_owner;
					inc_state_owner_ref(open_owner);
					resp_owner = lock_owner;
					seqid = arg_LOCK4->locker.locker4_u
							.lock_owner.lock_seqid;
					goto check_seqid;
				}
			}

			res_LOCK4->status = nfs_status;
			LogDebug(COMPONENT_NFS_V4_LOCK,
				 "LOCK failed nfs4_check_stateid_acquire_state_lock for existing lock"
				 " owner");
			goto out2;
		}

		if (state_obj_from_stateid != NULL) {
			if (state_obj_from_stateid != obj) {
				res_LOCK4->status = NFS4ERR_BAD_STATEID;
				LogDebug(
					COMPONENT_NFS_V4_LOCK,
					"LOCK failed: stateid object does not match current FH");
				goto out2;
			}
			/* Reference on state_obj_from_stateid is duplicate of
			 * obj, put it now and only keep a single
			 * reference/pointer.
			 */
			state_obj_from_stateid->obj_ops->put_ref(
				state_obj_from_stateid);
			state_obj_from_stateid = NULL;
		}

		/* Check if lock state belongs to same export */
		if (!state_same_export(lock_state, op_ctx->ctx_export)) {
			LogEvent(
				COMPONENT_NFS_V4_LOCK,
				"Lock Owner Export Conflict, Lock held for export %" PRIu16
				" request for export %" PRIu16,
				state_export_id(lock_state),
				op_ctx->ctx_export->export_id);
			res_LOCK4->status = NFS4ERR_INVAL;
			goto out2;
		}

		/* A lock state has been found. Check its type */
		if (lock_state->state_type != STATE_TYPE_LOCK) {
			res_LOCK4->status = NFS4ERR_BAD_STATEID;
			LogDebug(
				COMPONENT_NFS_V4_LOCK,
				"LOCK failed existing lock owner,  state type is not LOCK");
			goto out2;
		}

		LogStateOwner("Lock: ", lock_owner);

		if (lock_owner == NULL) {
			/* State is going stale. */
			res_LOCK4->status = NFS4ERR_STALE;
			LogDebug(
				COMPONENT_NFS_V4_LOCK,
				"LOCK failed nfs4_check_stateid_acquire_state_lock, stale open owner");
			goto out2;
		}

		open_owner =
			lock_owner->so_owner.so_nfs4_owner.so_related_owner;
		LogStateOwner("Open: ", open_owner);
		inc_state_owner_ref(open_owner);
		state_open = nfs4_State_Get_Pointer(
			lock_state->state_data.lock.openstate_key);

		if (state_open == NULL) {
			res_LOCK4->status = NFS4ERR_BAD_STATEID;
			goto out2;
		}

		resp_owner = lock_owner;
		seqid = arg_LOCK4->locker.locker4_u.lock_owner.lock_seqid;

		LogLock(COMPONENT_NFS_V4_LOCK, NIV_FULL_DEBUG,
			"LOCK Existing lock owner", obj, lock_owner,
			&lock_desc);

		/* Get the client for this open owner */
		clientid = open_owner->so_owner.so_nfs4_owner.so_clientrec;
		inc_client_id_ref(clientid);
	}

check_seqid:

	/* Check seqid (lock_seqid or open_seqid) */
	if (data->minorversion == 0) {
		PTHREAD_MUTEX_lock(&resp_owner->so_mutex);
		if (!Check_nfs4_seqid_locked(resp_owner, seqid, op, obj, resp,
					     lock_tag)) {
			/* Response is all setup for us and LogDebug
			 * told what was wrong
			 */
			PTHREAD_MUTEX_unlock(&resp_owner->so_mutex);
			goto out2;
		}
		PTHREAD_MUTEX_unlock(&resp_owner->so_mutex);
	}

	/* Lock length should not be 0 */
	if (arg_LOCK4->length == 0LL) {
		res_LOCK4->status = NFS4ERR_INVAL;
		LogDebug(COMPONENT_NFS_V4_LOCK, "LOCK failed length == 0");
		goto out;
	}

	/* Check for range overflow.  Comparing beyond 2^64 is not
	 * possible int 64 bits precision, but off+len > 2^64-1 is
	 * equivalent to len > 2^64-1 - off
	 */

	if (lock_desc.lock_length >
	    (STATE_LOCK_OFFSET_EOF - lock_desc.lock_start)) {
		res_LOCK4->status = NFS4ERR_INVAL;
		LogDebug(COMPONENT_NFS_V4_LOCK,
			 "LOCK failed length overflow start %" PRIx64
			 " length %" PRIx64,
			 lock_desc.lock_start, lock_desc.lock_length);
		goto out;
	}

	/* Check for range overflow past maxfilesize.  Comparing beyond 2^64 is
	 * not possible in 64 bits precision, but off+len > maxfilesize is
	 * equivalent to len > maxfilesize - off.  We checked 64-bit overflow
	 * above, so treat overflowing the FS maxsize as a request to lock the
	 * entire file.
	 */
	if (lock_desc.lock_length > (maxfilesize - lock_desc.lock_start)) {
		LogDebug(COMPONENT_NFS_V4_LOCK,
			 "LOCK past maxfilesize %" PRIx64 " start %" PRIx64
			 " length %" PRIx64,
			 maxfilesize, lock_desc.lock_start,
			 lock_desc.lock_length);
		lock_desc.lock_length = 0;
	}

	/* Check if open state has correct access for type of lock.
	 * With Allow_Write_Lock_On_Read_Open, a WRITE lock on a read-only
	 * open is granted if the user has write permission on the file (see
	 * write_lock_on_read_open_allowed()).
	 *
	 * Don't need to check for conflicting states since this open
	 * state assures there are no conflicting states.
	 */
	if (((arg_LOCK4->locktype == WRITE_LT ||
	      arg_LOCK4->locktype == WRITEW_LT) &&
	     ((state_open->state_data.share.share_access &
	       OPEN4_SHARE_ACCESS_WRITE) == 0) &&
	     !write_lock_on_read_open_allowed(obj)) ||
	    ((arg_LOCK4->locktype == READ_LT ||
	      arg_LOCK4->locktype == READW_LT) &&
	     ((state_open->state_data.share.share_access &
	       OPEN4_SHARE_ACCESS_READ) == 0))) {
		/* The open state doesn't allow access based on the
		 * type of lock
		 */
		LogLock(COMPONENT_NFS_V4_LOCK, NIV_DEBUG,
			"LOCK failed, SHARE doesn't allow access", obj,
			lock_owner, &lock_desc);

		res_LOCK4->status = NFS4ERR_OPENMODE;

		goto out;
	}

	fsal_grace =
		op_ctx->fsal_export->exp_ops.fs_supports(op_ctx->fsal_export,
							 fso_grace_method);

	/* Do grace period checking (use resp_owner below since a new
	 * lock request with a new lock owner doesn't have a lock owner
	 * yet, but does have an open owner - resp_owner is always one or
	 * the other and non-NULL at this point - so makes for a better log).
	 */
	if (!lock_reclaim_order_ok(data, clientid, arg_LOCK4->reclaim)) {
		LogLock(COMPONENT_NFS_V4_LOCK, NIV_DEBUG,
			arg_LOCK4->reclaim
				? "LOCK failed, reclaim after RECLAIM_COMPLETE"
				: "LOCK failed, no RECLAIM_COMPLETE yet",
			obj, resp_owner, &lock_desc);
		res_LOCK4->status = arg_LOCK4->reclaim ? NFS4ERR_NO_GRACE
						       : NFS4ERR_GRACE;
		goto out;
	}

	if (!fsal_grace) {
		if (arg_LOCK4->reclaim) {
			if (!clientid->cid_allow_reclaim) {
				LogLock(COMPONENT_NFS_V4_LOCK, NIV_DEBUG,
					"LOCK failed, invalid reclaim while in grace",
					obj, resp_owner, &lock_desc);
				res_LOCK4->status = NFS4ERR_NO_GRACE;
				goto out;
			}
			if (!nfs_get_grace_status(true)) {
				LogLock(COMPONENT_NFS_V4_LOCK, NIV_DEBUG,
					"LOCK failed, reclaim while not in grace",
					obj, resp_owner, &lock_desc);
				res_LOCK4->status = NFS4ERR_NO_GRACE;
				goto out;
			}
		} else {
			if (!nfs_get_grace_status(false)) {
				LogLock(COMPONENT_NFS_V4_LOCK, NIV_DEBUG,
					"LOCK failed, non-reclaim while in grace",
					obj, resp_owner, &lock_desc);
				res_LOCK4->status = NFS4ERR_GRACE;
				goto out;
			}
		}
		have_grace_ref = true;
	}

	/* Test if this request is attempting to create a new lock owner */
	if (arg_LOCK4->locker.new_lock_owner) {
		bool_t isnew;

		/* A lock owner is always associated with a previously
		   made open which has itself a previously made
		   stateid */

		/* This lock owner is not known yet, allocated and set
		   up a new one */
		lock_owner = create_nfs4_owner(&owner_name, clientid,
					       STATE_LOCK_OWNER_NFSV4,
					       open_owner, 0, &isnew,
					       CARE_ALWAYS, true, &owner_note);

		LogStateOwner("Lock: ", lock_owner);

		if (lock_owner == NULL) {
			/*
			 * gsh_calloc() aborts on allocation failure, so
			 * NULL is not out of memory. NFS4_OWNER_NOTE_NONE
			 * is an owner-table failure and stays
			 * NFS4ERR_RESOURCE. NFS4_OWNER_NOTE_BAD_SEQID is
			 * the v4.0 reject for a lock owner that already
			 * holds locks for another open (RFC 7530
			 * section 16.10).
			 */
			res_LOCK4->status =
				owner_note == NFS4_OWNER_NOTE_BAD_SEQID
					? NFS4ERR_BAD_SEQID
					: NFS4ERR_RESOURCE;
			LogLock(COMPONENT_NFS_V4_LOCK, NIV_EVENT,
				"LOCK failed to create new lock owner", obj,
				open_owner, &lock_desc);
			goto out2;
		}

		if (!isnew) {
			PTHREAD_MUTEX_lock(&lock_owner->so_mutex);
			/* Check lock_seqid if it has attached locks. */
			if (!glist_empty(&lock_owner->so_lock_list) &&
			    (data->minorversion == 0) &&
			    !Check_nfs4_seqid_locked(lock_owner,
						     arg_open_owner->lock_seqid,
						     op, obj, resp, lock_tag)) {
				LogLock(COMPONENT_NFS_V4_LOCK, NIV_DEBUG,
					"LOCK failed to create new lock owner, re-use",
					obj, open_owner, &lock_desc);
				dump_all_locks(
					"All locks (re-use of lock owner)");

				PTHREAD_MUTEX_unlock(&lock_owner->so_mutex);
				/* Response is all setup for us and
				 * LogDebug told what was wrong
				 */
				goto out2;
			}

			PTHREAD_MUTEX_unlock(&lock_owner->so_mutex);

			/* Lock owner is known, see if we also already have
			 * a stateid. Do this here since it's impossible for
			 * there to be such a state if the lock owner was
			 * previously unknown.
			 * This handles 4.0 replay locks with an open stateid
			 * and new_lock_owner == true. It also handles
			 * situations where all locks have been released and
			 * the client is claiming a new lock owner to get a
			 * new stateid, we will attempt to recycle.
			 */
			STATELOCK_lock(obj);
			st_lock_held = true;
			lock_state = nfs4_State_Get_Obj(obj, lock_owner);
		} else {
			/* Take the st_lock now */
			STATELOCK_lock(obj);
			st_lock_held = true;
		}

		if (lock_state == NULL) {
			/* Check again whether state_open exist in hashtable
			 * with the guard of STATELOCK. If does not exist,
			 * it means file already closed.
			 */
			if (nfs4_State_Get_Pointer(state_open->stateid_other) ==
			    NULL) {
				res_LOCK4->status = NFS4ERR_BAD_STATEID;
				goto out2;
			}

			dec_state_t_ref(state_open);

			/* Prepare state management structure */
			memset(&candidate_data, 0, sizeof(candidate_data));
			memcpy(candidate_data.lock.openstate_key,
			       state_open->stateid_other, OTHERSIZE);

			/* Add the lock state to the lock table */
			state_status = state_add_impl(
				obj, STATE_TYPE_LOCK, &candidate_data,
				lock_owner, &lock_state,
				data->minorversion > 0 ? &refer : NULL);

			if (state_status != STATE_SUCCESS) {
				res_LOCK4->status = NFS4ERR_RESOURCE;

				LogLock(COMPONENT_NFS_V4_LOCK, NIV_DEBUG,
					"LOCK failed to add new stateid", obj,
					lock_owner, &lock_desc);

				goto out2;
			}

			new_lock_state = true;

			glist_init(&lock_state->state_data.lock.state_locklist);

			/* Add lock state to the list of lock states belonging
			   to the open state */
			glist_add_tail(
				&state_open->state_data.share.share_lockstates,
				&lock_state->state_data.lock.state_sharelist);
			if (owner_note == NFS4_OWNER_NOTE_HELD_OTHER_OPEN)
				reassociate_related = true;
		} else if (memcmp(lock_state->state_data.lock.openstate_key,
				  state_open->stateid_other, OTHERSIZE) != 0) {
			/*
			 * One lock state per file and lock owner. Move
			 * it onto this open only after the lock is
			 * granted, so a denied LOCK leaves the previous
			 * open owning the bytes (RFC 5661 section 9.5).
			 *
			 * A lock stateid with its own fd can move: the
			 * fd moves with the state. An empty lock list
			 * can move too. A held lock that lives on the
			 * open's fd cannot: LOCKU and CLOSE would use
			 * an fd that does not hold the lock.
			 */
			if (lock_stateid_has_own_fd() ||
			    glist_empty(&lock_state->state_data.lock
						 .state_locklist)) {
				relink_lock_open = true;
				if (owner_note ==
				    NFS4_OWNER_NOTE_HELD_OTHER_OPEN)
					reassociate_related = true;
			} else {
				LogWarn(COMPONENT_NFS_V4_LOCK,
					"LOCK owner is in use on another open and this FSAL holds the lock on that open");
				res_LOCK4->status = NFS4ERR_RESOURCE;
				goto out2;
			}
		} else if (owner_note == NFS4_OWNER_NOTE_HELD_OTHER_OPEN) {
			/* Lock state is already on this open. */
			reassociate_related = true;
		}
	}

	if (data->minorversion == 0) {
		op_ctx->clientid =
			&lock_owner->so_owner.so_nfs4_owner.so_clientid;
	}

	/* Handle race with CLOSE and LOCK. Buggy clients could send
	 * CLOSE and LOCK requests at the same time for the same open
	 * stateid.  Make sure the open state is still in the hash
	 * table.  If we win here, CLOSE will fail. If CLOSE wins, we
	 * fail this LOCK request as though the open state wasn't
	 * available.
	 *
	 * A state is removed from the hash table while holding
	 * state_lock, and state_owner field is set to NULL in
	 * _state_del_locked()). We already have the state_lock so we
	 * can safely check if the state_owner is still valid.
	 */
	if (state_open->state_owner == NULL) {
		if (new_lock_state) {
			/* Need to destroy new state */
			state_del_locked(lock_state);
		}

		res_LOCK4->status = NFS4ERR_BAD_STATEID;
		goto out2;
	}

	if (blocking == STATE_BLOCKING) {
		pblock_data =
			gsh_calloc(1, sizeof(*pblock_data), MEM_COMP_STATE);
		pblock_data->sbd_granted_callback = nfsv4_granted_callback;
		pblock_data->sbd_prot.sbd_v4.snbd_last_poll_time = time(NULL);
		pblock_data->sbd_prot.sbd_v4.snbd_notified_eligible_time = 0;
	}
	conflict_desc = lock_desc;
	/* Now we have a lock owner and a stateid.  Go ahead and push
	 * lock into SAL (and FSAL). */
	state_status = state_lock(obj, lock_owner, lock_state, blocking,
				  LOCK_NFSv4, &pblock_data, &lock_desc,
				  &conflict_owner, &conflict_desc);
	/* If we didn't block, release the block data. Note that
	 * state_lock() would set pblock_data to NULL if the lock was
	 * blocked!
	 */
	gsh_free(pblock_data, MEM_COMP_STATE);

	if (state_status != STATE_SUCCESS) {
		LogDebug(COMPONENT_NFS_V4_LOCK, "LOCK failed with status %s",
			 state_err_str(state_status));

		if (state_status == STATE_LOCK_CONFLICT ||
		    state_status == STATE_LOCK_BLOCKED) {
			/* A conflicting lock from a different lock_owner,
			 * returns NFS4ERR_DENIED, but check that the
			 * response will fit, if not, return response error.
			 */
			res_LOCK4->status = Process_nfs4_conflict(
				&res_LOCK4->LOCK4res_u.denied, conflict_owner,
				&conflict_desc, data);
		} else {
			res_LOCK4->status = nfs4_Errno_state(state_status);
		}

		/* Save the response in the lock or open owner */
		if (res_LOCK4->status != NFS4ERR_RESOURCE &&
		    res_LOCK4->status != NFS4ERR_BAD_STATEID &&
		    data->minorversion == 0) {
			Copy_nfs4_state_req(resp_owner, seqid, op, obj, resp,
					    lock_tag);
		}

		if (new_lock_state && state_status != STATE_LOCK_BLOCKED) {
			/* Keep the state only if the lock was granted or
			   blocked */
			state_del_locked(lock_state);
		} else if (new_lock_state && reassociate_related) {
			/* Blocked lock state stays on this open. */
			reassociate_lock_open(lock_owner, open_owner);
		}

		goto out2;
	}

	if (data->minorversion == 0)
		op_ctx->clientid = NULL;

	res_LOCK4->status = NFS4_OK;
	data->op_resp_size = SUCCESS_RESP_SIZE;

	if (reassociate_related)
		reassociate_lock_open(lock_owner, open_owner);

	if (relink_lock_open) {
		/*
		 * STATELOCK is still held. CLOSE walks share_lockstates
		 * under that same lock.
		 */
		LogInfo(COMPONENT_NFS_V4_LOCK,
			"Associating existing lock state with the open in this LOCK");
		if (!glist_null(&lock_state->state_data.lock.state_sharelist))
			glist_del(&lock_state->state_data.lock.state_sharelist);
		glist_add_tail(&state_open->state_data.share.share_lockstates,
			       &lock_state->state_data.lock.state_sharelist);
		memcpy(lock_state->state_data.lock.openstate_key,
		       state_open->stateid_other, OTHERSIZE);
	}

	/* Handle stateid/seqid for success */
	update_stateid_locked(lock_state,
			      &res_LOCK4->LOCK4res_u.resok4.lock_stateid, data,
			      lock_tag);

	if (arg_LOCK4->locker.new_lock_owner) {
		/* Also save the response in the lock owner */
		Copy_nfs4_state_req(lock_owner, arg_open_owner->lock_seqid, op,
				    obj, resp, lock_tag);
	}

	if (isFullDebug(COMPONENT_NFS_V4_LOCK)) {
		char str[LOG_BUFF_LEN] = "\0";
		struct display_buffer dspbuf = { sizeof(str), str, str };

		display_stateid(&dspbuf, lock_state);

		LogFullDebug(COMPONENT_NFS_V4_LOCK, "LOCK stateid %s", str);
	}

	LogLock(COMPONENT_NFS_V4_LOCK, NIV_FULL_DEBUG, "LOCK applied", obj,
		lock_owner, &lock_desc);

out:

	if (data->minorversion == 0) {
		/* Save the response in the lock or open owner */
		Copy_nfs4_state_req(resp_owner, seqid, op, obj, resp, lock_tag);
	}

out2:
	if (have_grace_ref)
		nfs_put_grace_status();

	if (st_lock_held) {
		/* Now release the st_lock */
		STATELOCK_unlock(obj);
	}

	if (state_obj_from_stateid != NULL) {
		state_obj_from_stateid->obj_ops->put_ref(
			state_obj_from_stateid);
	}

	if (state_open != NULL)
		dec_state_t_ref(state_open);

	if (lock_state != NULL)
		dec_state_t_ref(lock_state);

	LogStateOwner("Open: ", open_owner);
	LogStateOwner("Lock: ", lock_owner);

	if (open_owner != NULL)
		dec_state_owner_ref(open_owner);

	if (lock_owner != NULL)
		dec_state_owner_ref(lock_owner);

	if (clientid != NULL)
		dec_client_id_ref(clientid);

	if (res_LOCK4->status == NFS4_OK)
		GSH_AUTO_TRACEPOINT(
			nfs4, op_lock_end_ok, TRACE_INFO,
			"LOCK res: status={} stateid={}", res_LOCK4->status,
			res_LOCK4->LOCK4res_u.resok4.lock_stateid.seqid);
	else if (res_LOCK4->status == NFS4ERR_DENIED) {
		const lock_owner4 *const owner =
			&res_LOCK4->LOCK4res_u.denied.owner;
		GSH_AUTO_TRACEPOINT(
			nfs4, op_lock_end_denied, TRACE_INFO,
			"LOCK conflict: status={} offset={} length={} type={} clientid={}",
			res_LOCK4->status, res_LOCK4->LOCK4res_u.denied.offset,
			res_LOCK4->LOCK4res_u.denied.length,
			res_LOCK4->LOCK4res_u.denied.locktype, owner->clientid);
		GSH_AUTO_TRACEPOINT(
			nfs4, op_lock_end_denied_owner, TRACE_INFO,
			"LOCK conflict: owner[{}]={}", owner->owner.owner_len,
			TP_BYTE_ARR_TRUNCATED(owner->owner.owner_val,
					      owner->owner.owner_len));
	} else
		GSH_AUTO_TRACEPOINT(nfs4, op_lock_end_err, TRACE_INFO,
				    "LOCK res: status={}", res_LOCK4->status);

	return nfsstat4_to_nfs_req_result(res_LOCK4->status);
} /* nfs4_op_lock */

/**
 * @brief Free memory allocated for LOCK result
 *
 * This function frees any memory allocated for the result of the
 * NFS4_OP_LOCK operation.
 *
 * @param[in,out] resp nfs4_op results
 *
 */
void nfs4_op_lock_Free(nfs_resop4 *res)
{
	LOCK4res *resp = &res->nfs_resop4_u.oplock;

	if (resp->status == NFS4ERR_DENIED)
		Release_nfs4_denied(&resp->LOCK4res_u.denied);
} /* nfs4_op_lock_Free */

void nfs4_op_lock_CopyRes(LOCK4res *res_dst, LOCK4res *res_src)
{
	if (res_src->status == NFS4ERR_DENIED)
		Copy_nfs4_denied(&res_dst->LOCK4res_u.denied,
				 &res_src->LOCK4res_u.denied);
}
