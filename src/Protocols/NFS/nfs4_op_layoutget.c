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

#include "config.h"
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <fcntl.h>
#include <sys/file.h>
#include <stdint.h>
#include "hashtable.h"
#include "log.h"
#include "nfs4.h"
#include "nfs_core.h"
#include "nfs_exports.h"
#include "export_mgr.h"
#include "nfs_proto_functions.h"
#include "nfs_proto_tools.h"
#include "nfs_file_handle.h"
#include "fsal.h"
#include "fsal_api.h"
#include "fsal_pnfs.h"
#include "sal_data.h"
#include "sal_functions.h"

/* status, return on close, layout len, stateid */
#define LAYOUTGET_RESP_BASE_SIZE (3 * BYTES_PER_XDR_UNIT + sizeof(stateid4))

/* io_offset, io_length, io_mode, loc_type, body length */
#define LAYOUYSEGMENT_BASE_SIZE \
	(sizeof(offset4) + sizeof(length4) + 3 * BYTES_PER_XDR_UNIT)

/**
 *
 * @brief Get or make a layout state
 *
 * If the stateid supplied by the client refers to a layout state,
 * that state is returned.  Otherwise, if it is a share, lock, or
 * delegation, a new state is created.  Any layout state matching
 * clientid, file, and type is freed.
 *
 * @param[in,out] data Compound    Compound request's data
 * @param[in]     supplied_stateid The stateid included in
 *                                 the arguments to layoutget
 * @param[in]     layout_type      Type of layout being requested
 * @param[out]    layout_state     The layout state
 * @param[out]    out_state_handle_lock_held Whether state handle lock is
 *                                           held on return
 *
 * @return NFS4_OK if successful, other values on error
 */

static nfsstat4 acquire_layout_state(compound_data_t *data,
				     stateid4 *supplied_stateid,
				     layouttype4 layout_type,
				     state_t **layout_state,
				     bool *out_state_handle_lock_held,
				     const char *tag)
{
	/* State associated with the client-supplied stateid */
	state_t *supplied_state = NULL;
	/* State owner for per-clientid states */
	state_owner_t *clientid_owner = NULL;
	/* Return from this function */
	nfsstat4 nfs_status = 0;
	/* Return from state functions */
	state_status_t state_status = 0;
	/* Layout state, forgotten about by caller */
	state_t *condemned_state = NULL;
	/* Tracking data for the layout state */
	struct state_refer refer;
	struct fsal_obj_handle *layout_obj = NULL;
	state_owner_t *layout_owner = NULL;

	*out_state_handle_lock_held = false;

	memcpy(refer.session, data->session->session_id, sizeof(sessionid4));
	refer.sequence = data->sequence;
	refer.slotid = data->slotid;

	clientid_owner = &data->session->clientid_record->cid_owner;

	/* Retrieve state corresponding to supplied ID, inspect it
	 * and, if necessary, create a new layout state
	 */
	nfs_status = nfs4_check_stateid_acquire_state_lock(
		supplied_stateid, data->current_obj, data,
		STATEID_SPECIAL_CURRENT | STATEID_SPECIAL_OLD_LAYOUT, 0, false,
		/*should_lock=*/true, tag, &supplied_state, &layout_obj,
		&layout_owner, out_state_handle_lock_held);

	if (layout_owner != NULL) {
		dec_state_owner_ref(layout_owner);
		layout_owner = NULL;
	}
	if (layout_obj != NULL) {
		layout_obj->obj_ops->put_ref(layout_obj);
		layout_obj = NULL;
	}

	if (nfs_status != NFS4_OK) {
		/* The supplied stateid was invalid */
		goto out;
	}

	if (supplied_state->state_type == STATE_TYPE_LAYOUT) {
		/* If the state supplied is a layout state, we can
		 * simply use it, return with the reference we just
		 * acquired.
		 */
		*layout_state = supplied_state;
		supplied_state = NULL;
		return NFS4_OK;
	} else if ((supplied_state->state_type == STATE_TYPE_SHARE) ||
		   (supplied_state->state_type == STATE_TYPE_DELEG) ||
		   (supplied_state->state_type == STATE_TYPE_LOCK)) {
		/* For share, delegation, and lock states, create a
		   new layout state. */
		union state_data layout_data;

		memset(&layout_data, 0, sizeof(layout_data));

		/* See if a layout state already exists */
		state_status = state_lookup_layout_state(data->current_obj,
							 clientid_owner,
							 layout_type,
							 &condemned_state);

		/* If it does, we assume that the client is using the
		 * forgetful model and has forgotten it had any
		 * layouts.  Free all layouts associated with the
		 * state and delete it.
		 */
		if (state_status == STATE_SUCCESS) {
			/* Flag indicating whether all layouts were returned
			 * and the state was deleted
			 */
			bool deleted = false;
			struct pnfs_segment entire = {
				.io_mode = LAYOUTIOMODE4_ANY,
				.offset = 0,
				.length = NFS4_UINT64_MAX
			};

			if (atomic_fetch_uint32_t(&condemned_state->state_data
							   .layout.granting)) {
				nfs_status = NFS4ERR_DELAY;
				dec_state_t_ref(condemned_state);
				goto out;
			}

			nfs_status = nfs4_return_one_state(
				data->current_obj, 0, circumstance_forgotten,
				condemned_state, entire, 0, NULL, &deleted);

			dec_state_t_ref(condemned_state);

			if (nfs_status != NFS4_OK)
				goto out;

			if (!deleted) {
				nfs_status = NFS4ERR_SERVERFAULT;
				goto out;
			}

			condemned_state = NULL;
		}

		layout_data.layout.state_layout_type = layout_type;
		layout_data.layout.state_return_on_close = false;

		state_status = state_add_impl(data->current_obj,
					      STATE_TYPE_LAYOUT, &layout_data,
					      clientid_owner, layout_state,
					      &refer);

		if (state_status != STATE_SUCCESS) {
			nfs_status = nfs4_Errno_state(state_status);
			goto out;
		}

		glist_init(&(*layout_state)->state_data.layout.state_segments);
	} else {
		/* A state exists but is of an invalid type. */
		nfs_status = NFS4ERR_BAD_STATEID;
		goto out;
	}

out:

	if (supplied_state != NULL) {
		dec_state_t_ref(supplied_state);
	}

	if (nfs_status != NFS4_OK && *out_state_handle_lock_held) {
		STATELOCK_unlock(data->current_obj);
		*out_state_handle_lock_held = false;
	}

	return nfs_status;
}

/**
 *
 * @brief Free layouts array.
 *
 * @param[in]     layouts    Layouts array
 * @param[in]     numlayouts Size of array
 */

void free_layouts(layout4 *layouts, uint32_t numlayouts)
{
	size_t i;

	for (i = 0; i < numlayouts; i++) {
		if (layouts[i].lo_content.loc_body.loc_body_val)
			gsh_free(layouts[i].lo_content.loc_body.loc_body_val,
				 MEM_COMP_STATE);
	}

	gsh_free(layouts, MEM_COMP_STATE);
}

/**
 *
 * @brief Grant and add one layout segment
 *
 * This is a wrapper around the FSAL call that populates one entry in
 * the logr_layout array and adds one segment to the state list.
 *
 * @param[in]     obj     File handle
 * @param[in]     arg     Input arguments to the FSAL
 * @param[in,out] res     Input/output and output arguments to the FSAL
 * @param[out]    current The current entry in the logr_layout array.
 *
 * @return NFS4_OK if successful, other values show an error.
 */

static nfsstat4 one_segment(struct fsal_obj_handle *obj, state_t *layout_state,
			    const struct fsal_layoutget_arg *arg,
			    struct fsal_layoutget_res *res, layout4 *current)
{
	/* The initial position of the XDR stream after creation, so we
	   can find the total length of encoded data. */
	size_t start_position = 0;
	/* XDR stream to encode loc_body of the current segment */
	XDR loc_body;
	/* Return code from this function */
	nfsstat4 nfs_status = 0;
	/* Return from state calls */
	state_status_t state_status = 0;
	/* Size of a loc_body buffer */
	size_t loc_body_size =
		MIN(op_ctx->fsal_export->exp_ops.fs_loc_body_size(
			    op_ctx->fsal_export),
		    arg->maxcount);

	if (loc_body_size == 0) {
		LogCrit(COMPONENT_PNFS,
			"The FSAL must specify a non-zero loc_body_size.");
		return NFS4ERR_SERVERFAULT;
	}

	/* Initialize the layout_content4 structure, allocate a buffer,
	   and create an XDR stream for the FSAL to encode to. */

	current->lo_content.loc_type = arg->type;
	current->lo_content.loc_body.loc_body_val =
		gsh_malloc(loc_body_size, MEM_COMP_STATE);

	xdrmem_create(&loc_body, current->lo_content.loc_body.loc_body_val,
		      loc_body_size, XDR_ENCODE);

	start_position = xdr_getpos(&loc_body);

	atomic_inc_uint32_t(&layout_state->state_data.layout.granting);

	nfs_status = obj->obj_ops->layoutget(obj, &loc_body, arg, res);

	atomic_dec_uint32_t(&layout_state->state_data.layout.granting);

	current->lo_content.loc_body.loc_body_len =
		xdr_getpos(&loc_body) - start_position;

	xdr_destroy(&loc_body);

	if (nfs_status != NFS4_OK)
		goto out;

	current->lo_offset = res->segment.offset;
	current->lo_length = res->segment.length;
	current->lo_iomode = res->segment.io_mode;

	state_status = state_add_segment(layout_state, &res->segment,
					 res->fsal_seg_data,
					 res->return_on_close);

	if (state_status != STATE_SUCCESS) {
		nfs_status = nfs4_Errno_state(state_status);
		goto out;
	}

	/**
	 * @todo This is where you would want to record layoutget
	 * operation.  You can get the details of every segment added
	 * here, including the segment description in
	 * res->fsal_seg_data and clientid in *op_ctx->clientid.
	 */

out:

	if (nfs_status != NFS4_OK)
		gsh_free(current->lo_content.loc_body.loc_body_val,
			 MEM_COMP_STATE);

	return nfs_status;
}

/**
 * @brief The NFS4_OP_LAYOUTGET operation
 *
 * This function implements the NFS4_OP_LAYOUTGET operation.
 *
 * @param[in]     op    Arguments for nfs4_op
 * @param[in,out] data  Compound request's data
 * @param[out]    resp  Results for nfs4_op
 *
 * @return per RFC5661 pp. 366-7
 *
 * @see nfs4_Compound
 */

enum nfs_req_result nfs4_op_layoutget(struct nfs_argop4 *op,
				      compound_data_t *data,
				      struct nfs_resop4 *resp)
{
	/* Convenience alias for arguments */
	LAYOUTGET4args *const arg_LAYOUTGET4 = &op->nfs_argop4_u.oplayoutget;
	/* Convenience alias for response */
	LAYOUTGET4res *const res_LAYOUTGET4 = &resp->nfs_resop4_u.oplayoutget;
	/* Convenience alias for response */
	LAYOUTGET4resok *resok = &res_LAYOUTGET4->LAYOUTGET4res_u.logr_resok4;
	/* NFSv4.1 status code */
	nfsstat4 nfs_status = 0;
	/* Pointer to state governing layouts */
	state_t *layout_state = NULL;
	/* Pointer to the array of layouts */
	layout4 *layouts = NULL;
	/* Total number of layout segments returned by the FSAL */
	uint32_t numlayouts = 0;
	/* Tag supplied to SAL functions for debugging messages */
	const char *tag = "LAYOUTGET";
	/* Input arguments of layoutget */
	struct fsal_layoutget_arg arg;
	/* Input/output and output arguments of layoutget */
	struct fsal_layoutget_res res;
	/* Maximum number of segments this FSAL will ever return for a
	   single LAYOUTGET */
	int max_segment_count = 0;
	uint32_t resp_size = LAYOUTGET_RESP_BASE_SIZE;
	bool state_handle_lock_held = false;

	resp->resop = NFS4_OP_LAYOUTGET;

	if (data->minorversion == 0) {
		res_LAYOUTGET4->logr_status = NFS4ERR_INVAL;
		return NFS_REQ_ERROR;
	}

	nfs_status = nfs4_sanity_check_FH(data, REGULAR_FILE, false);

	if (nfs_status != NFS4_OK)
		goto out;

	/*
	 * A layout is a licence to reach the file's data directly on the data
	 * servers, outside this COMPOUND and outside the exp_perm_flags gate
	 * in process_one_op().  That gate cannot express what is needed here,
	 * because what the layout permits depends on loga_iomode, so the
	 * table entry carries only EXPORT_OPTION_MD_READ_ACCESS and the rest
	 * has to be tested here.
	 *
	 * Reading the file through a layout needs the same export access as
	 * reading it with READ, and writing through one the same as WRITE.
	 * Without this a client could ask for a writable layout on an export
	 * that is Access_Type = RO or MDONLY_RO for it and then write to the
	 * data servers, while WRITE on the same file returned NFS4ERR_ROFS.
	 * A read-only OPEN is enough to get here, and acquire_layout_state()
	 * does not compare the requested iomode against the open share mode.
	 *
	 * RFC 8881 section 12.2.9 allows only LAYOUTIOMODE4_READ and
	 * LAYOUTIOMODE4_RW in a LAYOUTGET; LAYOUTIOMODE4_ANY "can only be
	 * used for LAYOUTRETURN and CB_LAYOUTRECALL".  Nothing rejected the
	 * others, and the FSALs read the field with the opposite polarity --
	 * FSAL_CEPH grants a read layout for LAYOUTIOMODE4_READ and a
	 * writable one for anything else -- so LAYOUTIOMODE4_ANY, or any out
	 * of range value, used to collect a writable layout.
	 *
	 * The error codes come from RFC 8881 section 15.2, which lists the
	 * valid errors for LAYOUTGET.  NFS4ERR_ROFS is not among them, so it
	 * cannot be used here however natural it looks.  NFS4ERR_BADIOMODE
	 * is, and section 15.1.10.1 describes this exact case: a client asks
	 * for LAYOUTIOMODE4_RW, the server is "neither able nor willing to
	 * let the client send write requests to data servers", and the
	 * client is then expected to retry with LAYOUTIOMODE4_READ.  Where
	 * not even a read layout could be granted, say so with
	 * NFS4ERR_ACCESS rather than inviting a retry that must also fail.
	 */
	if (arg_LAYOUTGET4->loga_iomode != LAYOUTIOMODE4_READ &&
	    arg_LAYOUTGET4->loga_iomode != LAYOUTIOMODE4_RW) {
		LogInfoAlt(
			COMPONENT_PNFS, COMPONENT_EXPORT,
			"LAYOUTGET with iomode %d, which is not valid for LAYOUTGET",
			arg_LAYOUTGET4->loga_iomode);
		nfs_status = NFS4ERR_BADIOMODE;
		goto out;
	}

	if (arg_LAYOUTGET4->loga_iomode == LAYOUTIOMODE4_RW &&
	    (op_ctx->export_perms.options & EXPORT_OPTION_WRITE_ACCESS) == 0) {
		LogInfoAlt(
			COMPONENT_PNFS, COMPONENT_EXPORT,
			"LAYOUTGET iomode RW on Export_Id %d %s which does not allow write access",
			op_ctx->ctx_export->export_id, CTX_PSEUDOPATH(op_ctx));
		nfs_status = (op_ctx->export_perms.options &
			      EXPORT_OPTION_READ_ACCESS)
				     ? NFS4ERR_BADIOMODE
				     : NFS4ERR_ACCESS;
		goto out;
	}

	if ((op_ctx->export_perms.options & EXPORT_OPTION_READ_ACCESS) == 0) {
		LogInfoAlt(
			COMPONENT_PNFS, COMPONENT_EXPORT,
			"LAYOUTGET on Export_Id %d %s which does not allow read access",
			op_ctx->ctx_export->export_id, CTX_PSEUDOPATH(op_ctx));
		nfs_status = NFS4ERR_ACCESS;
		goto out;
	}

	/* max_segment_count is also an indication of if fsal supports pnfs */
	max_segment_count = op_ctx->fsal_export->exp_ops.fs_maximum_segments(
		op_ctx->fsal_export);

	if (max_segment_count == 0) {
		LogWarn(COMPONENT_PNFS,
			"The FSAL must specify a non-zero fs_maximum_segments.");
		nfs_status = NFS4ERR_LAYOUTUNAVAILABLE;
		goto out;
	}

	nfs_status = acquire_layout_state(data, &arg_LAYOUTGET4->loga_stateid,
					  arg_LAYOUTGET4->loga_layout_type,
					  &layout_state,
					  &state_handle_lock_held, tag);

	if (nfs_status != NFS4_OK)
		goto out;

	/*
	 * Blank out argument structures and get the filehandle.
	 */

	memset(&arg, 0, sizeof(struct fsal_layoutget_arg));
	memset(&res, 0, sizeof(struct fsal_layoutget_res));

	/*
	 * Initialize segment array and fill out input-only arguments
	 */
	layouts =
		gsh_calloc(max_segment_count, sizeof(layout4), MEM_COMP_STATE);

	arg.type = arg_LAYOUTGET4->loga_layout_type;
	arg.iomode = arg_LAYOUTGET4->loga_iomode;
	arg.minlength = arg_LAYOUTGET4->loga_minlength;
	arg.export_id = op_ctx->ctx_export->export_id;
	arg.maxcount = arg_LAYOUTGET4->loga_maxcount;

	/* Guaranteed on the first call */
	res.context = NULL;

	/**
	 * @todo ACE: Currently we have no callbacks, so it makes no
	 * sense to pass the client-supplied value to the FSAL.  When
	 * we get callbacks, it will.
	 */
	res.signal_available = false;

	do {
		u_int blen;

		/* Since the FSAL writes to tis structure with every
		   call, we re-initialize it with the operation's
		   arguments */
		res.segment.io_mode = arg_LAYOUTGET4->loga_iomode;
		res.segment.offset = arg_LAYOUTGET4->loga_offset;
		res.segment.length = arg_LAYOUTGET4->loga_length;

		/* Clear anything from a previous segment */
		res.fsal_seg_data = NULL;

		nfs_status = one_segment(data->current_obj, layout_state, &arg,
					 &res, layouts + numlayouts);

		if (nfs_status != NFS4_OK)
			goto out;

		blen = layouts[numlayouts].lo_content.loc_body.loc_body_len;

		resp_size += LAYOUYSEGMENT_BASE_SIZE + blen;
		arg.maxcount -= LAYOUYSEGMENT_BASE_SIZE + blen;
		numlayouts++;

		if ((numlayouts == max_segment_count) && !res.last_segment) {
			nfs_status = NFS4ERR_SERVERFAULT;
			goto out;
		}
	} while (!res.last_segment);

	/* Now check response size. */
	nfs_status = check_resp_room(data, resp_size);

	if (nfs_status != NFS4_OK)
		goto out;

	/* Update stateid.seqid and copy to current */
	update_stateid_locked(layout_state, &resok->logr_stateid, data, tag);

	resok->logr_return_on_close =
		layout_state->state_data.layout.state_return_on_close;

	/* Now the layout specific information */
	resok->logr_layout.logr_layout_len = numlayouts;
	resok->logr_layout.logr_layout_val = layouts;

	nfs_status = NFS4_OK;

out:

	if (state_handle_lock_held) {
		STATELOCK_unlock(data->current_obj);
		state_handle_lock_held = false;
	}

	if (nfs_status != NFS4_OK) {
		if (layouts != NULL)
			free_layouts(layouts, numlayouts);

		if ((layout_state) && (layout_state->state_seqid == 0)) {
			state_del(layout_state);
			layout_state = NULL;
		}

		/* Poison the current stateid */
		data->current_stateid_valid = false;

		/* reset the response size */
		if (nfs_status == NFS4ERR_LAYOUTTRYLATER)
			resp_size = sizeof(nfsstat4) + BYTES_PER_XDR_UNIT;
		else
			resp_size = sizeof(nfsstat4);
	}

	if (layout_state != NULL)
		dec_state_t_ref(layout_state);

	res_LAYOUTGET4->logr_status = nfs_status;

	return nfsstat4_to_nfs_req_result(res_LAYOUTGET4->logr_status);
} /* nfs4_op_layoutget */

/**
 * @brief Free memory allocated for LAYOUTGET result
 *
 * This function frees any memory allocated for the NFS4_OP_LAYOUTGET
 * result.
 *
 * @param[in,out] resp nfs4_op results
 */
void nfs4_op_layoutget_Free(nfs_resop4 *res)
{
	LAYOUTGET4res *resp = &res->nfs_resop4_u.oplayoutget;
	LAYOUTGET4resok *resok = &resp->LAYOUTGET4res_u.logr_resok4;

	if (resp->logr_status == NFS4_OK)
		free_layouts(resok->logr_layout.logr_layout_val,
			     resok->logr_layout.logr_layout_len);

} /* nfs41_op_layoutget_Free */

enum nfs_req_result nfs4_op_layouterror(struct nfs_argop4 *op,
					compound_data_t *data,
					struct nfs_resop4 *resp)
{
	/* Convenience alias for arguments */
	LAYOUTERROR4args *const arg_LAYOUTERROR4 =
		&op->nfs_argop4_u.oplayouterror;
	/* Convenience alias for response */
	LAYOUTERROR4res *const res_LAYOUTERROR4 =
		&resp->nfs_resop4_u.oplayouterror;

	LogEvent(COMPONENT_PNFS,
		 "LAYOUTERROR offset: %" PRIu64 " length: %" PRIu64,
		 arg_LAYOUTERROR4->lea_offset, arg_LAYOUTERROR4->lea_length);
	for (u_int i = 0; i < arg_LAYOUTERROR4->lea_errors_len; i++) {
		LogEvent(COMPONENT_PNFS, "  OP %d status %d",
			 arg_LAYOUTERROR4->lea_errors_val[i].de_opnum,
			 arg_LAYOUTERROR4->lea_errors_val[i].de_status);
	}

	resp->resop = NFS4_OP_LAYOUTERROR;

	/** @todo: what else do we want to do with this error ???  */

	res_LAYOUTERROR4->ler_status = NFS4_OK;

	return NFS_REQ_OK;
}

void nfs4_op_layouterror_Free(nfs_resop4 *res)
{
}

enum nfs_req_result nfs4_op_layoutstats(struct nfs_argop4 *op,
					compound_data_t *data,
					struct nfs_resop4 *resp)
{
	/* Convenience alias for arguments */
	LAYOUTSTATS4args *const arg_LAYOUTSTATS4 =
		&op->nfs_argop4_u.oplayoutstats;
	/* Convenience alias for response */
	LAYOUTSTATS4res *const res_LAYOUTSTATS4 =
		&resp->nfs_resop4_u.oplayoutstats;

	LogEvent(COMPONENT_PNFS,
		 "LAYOUTSTATS offset %" PRIu64 " length %" PRIu64,
		 arg_LAYOUTSTATS4->lsa_offset, arg_LAYOUTSTATS4->lsa_length);

	LogEvent(COMPONENT_PNFS,
		 "LAYOUTSTATS read count %" PRIu64 " bytes %" PRIu64
		 " write count %" PRIu64 " bytes %" PRIu64,
		 arg_LAYOUTSTATS4->lsa_read.ii_count,
		 arg_LAYOUTSTATS4->lsa_read.ii_bytes,
		 arg_LAYOUTSTATS4->lsa_write.ii_count,
		 arg_LAYOUTSTATS4->lsa_write.ii_bytes);

	resp->resop = NFS4_OP_LAYOUTSTATS;

	/** @todo: what else do we want to do with the stats ???  */

	res_LAYOUTSTATS4->lsr_status = NFS4_OK;

	return NFS_REQ_OK;
}

void nfs4_op_layoutstats_Free(nfs_resop4 *res)
{
}
