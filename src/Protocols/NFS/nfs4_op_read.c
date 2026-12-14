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
 * @file    nfs4_op_read.c
 * @brief   NFSv4 read operation
 *
 * This file implements NFS4_OP_READ within an NFSv4 compound call.
 */
#include "config.h"
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include "hashtable.h"
#include "log.h"
#include "fsal.h"
#include "nfs_core.h"
#include "sal_functions.h"
#include "nfs_proto_functions.h"
#include "nfs_proto_tools.h"
#include "nfs_convert.h"
#include <stdlib.h>
#include <unistd.h>
#include "fsal_pnfs.h"
#include "server_stats.h"
#include "export_mgr.h"
#include "nfs_exports.h"
#include "nfs_qos.h"

#include "gsh_lttng/gsh_lttng.h"
#if defined(USE_LTTNG) && !defined(LTTNG_PARSING)
#include "gsh_lttng/generated_traces/nfs4.h"
#endif

struct nfs4_read_data {
	/** Results for read */
	READ4res *res_READ4;
	/** Owner of state */
	state_owner_t *owner;
	/* Pointer to compound data */
	compound_data_t *data;
	/** Object being acted on */
	struct fsal_obj_handle *obj;
	/** Flags to control synchronization */
	uint32_t flags;
#ifdef ENABLE_QOS
	/* QOS flag used while resuming the op */
	uint32_t qos_flag;
#endif
	/** IO Info for READ_PLUS */
	struct io_info info;
	/** Arguments for read call - must be last */
	struct fsal_io_arg read_arg;
};

/**
 * Indicate type of read operation this is.
 */

typedef enum io_direction__ {
	IO_READ = 1, /*< Reading */
	IO_READ_PLUS = 2, /*< Reading plus */
} io_direction_t;

static enum nfs_req_result nfs4_complete_read(struct nfs4_read_data *data)
{
	struct fsal_io_arg *read_arg = &data->read_arg;

	if (data->res_READ4->status == NFS4_OK) {
		READ4resok *resok = &data->res_READ4->READ4res_u.resok4;

		if (nfs_param.core_param.getattrs_in_complete_read &&
		    !read_arg->end_of_file) {
			/*
			 * NFS requires to set the EOF flag for all reads that
			 * reach the EOF, i.e., even the ones returning data.
			 * Most FSALs don't set the flag in this case. The only
			 * client that cares about this is ESXi. Other clients
			 * will just see a short read and continue reading and
			 * then get the EOF flag as 0 bytes are returned.
			 */
			struct fsal_attrlist attrs;
			fsal_status_t status;

			fsal_prepare_attrs(&attrs, ATTR_SIZE);
			status =
				data->obj->obj_ops->getattrs(data->obj, &attrs);

			if (FSAL_IS_SUCCESS(status)) {
				read_arg->end_of_file = (read_arg->offset +
							 read_arg->io_amount) >=
							attrs.filesize;
			}

			/* Done with the attrs */
			fsal_release_attrs(&attrs);
		}

		/* Is EOF met or not ? */
		resok->eof = read_arg->end_of_file;
		resok->data.data_len = read_arg->io_amount;

		if (read_arg->io_amount == 0) {
			/* We won't need the FSAL's iovec and buffers if it used
			 * them
			 */
			if (read_arg->iov_release != NULL) {
				read_arg->iov_release(read_arg->release_data);
				read_arg->iov[0].iov_base = NULL;
				read_arg->iov_release = NULL;
			}

			/* We will use the iov we set up before the call, but
			 * set the length of the buffer to 0. The
			 * io_data->release is already set up.
			 */
			resok->data.iov[0].iov_len = 0;
		} else {
			if (read_arg->iov != resok->data.iov) {
				/* FSAL returned a different iovector */
				resok->data.iov = read_arg->iov;
				resok->data.iovcnt = read_arg->iov_count;
			}

			if (read_arg->iov_release != resok->data.release) {
				/* The FSAL replaced the release */
				resok->data.release = read_arg->iov_release;
				resok->data.release_data =
					read_arg->release_data;
			}
		}

		LogFullDebug(COMPONENT_NFS_V4,
			     "NFS4_OP_READ: offset = %" PRIu64
			     " read length = %zu eof=%u",
			     read_arg->offset, read_arg->io_amount,
			     read_arg->end_of_file);
	} else {
		/* Just in case... We won't need the FSAL's iovec and
		 * buffers if it used them
		 */
		if (read_arg->iov_release != NULL)
			read_arg->iov_release(read_arg->release_data);
	}

	server_stats_io_done(read_arg->io_request, read_arg->io_amount,
			     (data->res_READ4->status == NFS4_OK) ? true
								  : false,
			     false);

	if (data->owner != NULL) {
		op_ctx->clientid = NULL;
		dec_state_owner_ref(data->owner);
	}

	if (read_arg->state)
		dec_state_t_ref(read_arg->state);

	return nfsstat4_to_nfs_req_result(data->res_READ4->status);
}

static void nfs4_complete_read_plus(struct nfs_resop4 *resp,
				    struct io_info *info)
{
	READ4res *const res_READ4 = &resp->nfs_resop4_u.opread;
	READ_PLUS4res *const res_RPLUS = &resp->nfs_resop4_u.opread_plus;
	contents *contentp = &res_RPLUS->rpr_resok4.rpr_contents;
	READ4resok *read_resok = &res_READ4->READ4res_u.resok4;
	bool_t eof = res_READ4->READ4res_u.resok4.eof;
	struct iovec iov0 = read_resok->iov0;
	io_data data = read_resok->data;
	bool use_iov0 = data.iov == &read_resok->iov0;

	/* Fixup the eof status from the res_READ4 that res_RPLUS overlays. */
	res_RPLUS->rpr_resok4.rpr_eof = eof;

	/* Now fill in the rest of res_RPLUS */
	contentp->what = info->io_content.what;
	res_RPLUS->rpr_resok4.rpr_contents_count = 1;

	if (info->io_content.what == NFS4_CONTENT_HOLE) {
		contentp->hole.di_offset = info->io_content.hole.di_offset;
		contentp->hole.di_length = info->io_content.hole.di_length;
	}

	if (info->io_content.what == NFS4_CONTENT_DATA) {
		contentp->data.d_offset = info->io_content.data.d_offset;
		contentp->data.d_data = data;
		if (use_iov0) {
			contentp->data.iov0 = iov0;
			contentp->data.d_data.iov = &contentp->data.iov0;
		}
	}
}

static fsal_status_t allow_read(struct fsal_obj_handle *obj,
				uint32_t read_access_check_policy_to_check)
{
	const uint32_t policies = atomic_fetch_uint32_t(
		&op_ctx->ctx_export->access_check_policies);
	const uint32_t read_policy =
		(policies >> READ_ACCESS_CHECK_POLICY_SHIFT) &
		ACCESS_CHECK_POLICY_ALL_MASK;
	fsal_status_t ret = { 0, 0 };

	if (read_policy & read_access_check_policy_to_check) {
		ret = obj->obj_ops->test_access(obj, FSAL_READ_ACCESS, NULL,
						NULL, true);

		if (ret.major == ERR_FSAL_ACCESS) {
			/* Test for execute permission */
			ret = fsal_access(
				obj, FSAL_MODE_MASK_SET(FSAL_X_OK) |
					     FSAL_ACE4_MASK_SET(
						     FSAL_ACE_PERM_EXECUTE));
		}
	}

	return ret;
}

/**
 * @brief Callback for NFS4 read done
 *
 * @param[in] obj		Object being acted on
 * @param[in] ret		Return status of call
 * @param[in] read_data		Data for read call
 * @param[in] caller_data	Data for caller
 */
static void nfs4_read_cb(struct fsal_obj_handle *obj, fsal_status_t ret,
			 void *read_data, void *caller_data)
{
	struct nfs4_read_data *data = caller_data;
	uint32_t flags;

	/* Fixup FSAL_SHARE_DENIED status */
	if (ret.major == ERR_FSAL_SHARE_DENIED)
		ret = fsalstat(ERR_FSAL_LOCKED, 0);

	if (!FSAL_IS_ERROR(ret)) {
		/* Perform permission checks after the FSAL does the read */
		ret = allow_read(obj, ACCESS_CHECK_POLICY_POST);
	}

	/* Get result */
	data->res_READ4->status = nfs4_Errno_status(ret);

	flags = atomic_postset_uint32_t_bits(&data->flags, ASYNC_PROC_DONE);

	if ((flags & ASYNC_PROC_EXIT) == ASYNC_PROC_EXIT) {
		/* nfs4_read has already exited, we will need to reschedule
		 * the request for completion.
		 */
		svc_resume(data->data->req);
	}
}

#ifdef ENABLE_QOS
/**
 * @brief Callback function for QOS BW control, NFS4 read operations.
 *
 * This function is called on resuming the IO after ratelimiting considerations.
 * It handles both rate-limited and token-based I/O,
 *  resuming the service request if necessary.
 *
 * @param args Pointer to qos_op_cb_arg structure containing callback arguments
 */
void nfs4_qos_read_cb(void *args)
{
	struct qos_op_cb_arg *qos_cb_args = args;
	struct nfs4_read_data *read_data = qos_cb_args->caller_data;

	if (qos_cb_args->ratecontrol) {
		/* BW io, needs to be resumed, should take default path */
		LogFullDebug(COMPONENT_QOS, "Ratecontrol IO exit read_data: %p",
			     read_data);
		read_data->res_READ4->status = NFS4_OK;
		svc_resume(read_data->data->req);

	} else {
		/* Execution reaching here indicates that this is a
		 * token-exhausted IO. This means no data quota is currently
		 * available for the IO to proceed.
		 * Return NFS_ERR_DELAY so that client will retry the IO later.
		 * The QOS layer has deferred this IO for either
		 * TOKEN_NFS_ERR_DELAY_DEFAULT or TOKEN_NFS_ERR_DELAY_IMMED
		 * duration. This delay ensures the client does not retry the
		 * IO immediately, preventing unnecessary network consumption.
		 * */
		LogFullDebug(COMPONENT_QOS, "Token IO exit read_data: %p",
			     read_data);
		/* Reset the flas indicating IO should not continue */
		read_data->qos_flag = 0;
		read_data->res_READ4->status = NFS4ERR_DELAY;
		atomic_postset_uint32_t_bits(&read_data->flags,
					     ASYNC_PROC_DONE);
		svc_resume(read_data->data->req);
	}
	gsh_free(args, MEM_COMP_QOS);
}
#endif

#ifdef ENABLE_QOS
static enum nfs_req_result nfs4_op_ds_read_resume(struct nfs_argop4 *op,
						  compound_data_t *data,
						  struct nfs_resop4 *resp)
{
	struct nfs4_read_data *read_data = data->op_data;
	READ4args *const arg_READ4 = &op->nfs_argop4_u.opread;
	READ4res *const res_READ4 = &resp->nfs_resop4_u.opread;
	READ4resok *resok = &res_READ4->READ4res_u.resok4;
	nfsstat4 nfs_status = 0;
	void *buffer = NULL;
	bool eof = false;

	read_data->qos_flag = 0;
	buffer = gsh_malloc_aligned(4096, RNDUP(arg_READ4->count),
				    MEM_COMP_IO_BUFFER);
	resok->iov0.iov_base = buffer;
	resok->iov0.iov_len = arg_READ4->count;
	resok->data.data_len = arg_READ4->count;
	resok->data.iovcnt = 1;
	resok->data.iov = &resok->iov0;

	nfs_status = op_ctx->ctx_pnfs_ds->s_ops.dsh_read(
		data->current_ds, &arg_READ4->stateid, arg_READ4->offset,
		arg_READ4->count, resok->iov0.iov_base, &resok->data.data_len,
		&eof);

	if (nfs_status != NFS4_OK) {
		gsh_free(buffer, MEM_COMP_IO_BUFFER);
		resok->iov0.iov_len = 0;
		resok->iov0.iov_base = NULL;
		resok->data.data_len = 0;
	}

	resok->eof = eof;
	res_READ4->status = nfs_status;

	/* Free op_data and return */
	gsh_free(read_data, MEM_COMP_PROTOCOL);
	data->op_data = NULL;

	server_stats_io_done(arg_READ4->count, resok->data.data_len,
			     res_READ4->status == NFS4_OK, false);
	return nfsstat4_to_nfs_req_result(res_READ4->status);
}
#endif

enum nfs_req_result nfs4_op_read_resume(struct nfs_argop4 *op,
					compound_data_t *data,
					struct nfs_resop4 *resp)
{
	struct nfs4_read_data *read_data = data->op_data;
	enum nfs_req_result rc;
	uint32_t flags;
#ifdef ENABLE_QOS
	if (read_data->qos_flag & IS_QOS_IO) {
		/* If this is a DS handle, perform DS read directly on resume */
		if (nfs4_Is_Fh_DSHandle(&data->currentFH)) {
			return nfs4_op_ds_read_resume(op, data, resp);
		}

		bool bypass = read_data->qos_flag & IS_QOS_IO_READ_BYPASS;

		read_data->qos_flag = 0;
		atomic_postclear_uint32_t_bits(
			&read_data->flags, ASYNC_PROC_EXIT | ASYNC_PROC_DONE);
		/*  Do the actual read */
		fsal_read2(read_data->obj, bypass, nfs4_read_cb,
			   &read_data->read_arg, read_data);
		flags = atomic_postset_uint32_t_bits(&read_data->flags,
						     ASYNC_PROC_EXIT);
		if ((flags & ASYNC_PROC_DONE) != ASYNC_PROC_DONE) {
			return NFS_REQ_ASYNC_WAIT;
		}
	}
#endif
	if (read_data->read_arg.fsal_resume) {
		/* FSAL is requesting another read2 call on resume */
		atomic_postclear_uint32_t_bits(
			&read_data->flags, ASYNC_PROC_EXIT | ASYNC_PROC_DONE);

		read_data->obj->obj_ops->read2(read_data->obj, true,
					       nfs4_read_cb,
					       &read_data->read_arg, read_data);

		/* Only atomically set the flags if we actually call read2,
		 * otherwise we will have indicated as having been DONE.
		 */
		flags = atomic_postset_uint32_t_bits(&read_data->flags,
						     ASYNC_PROC_EXIT);

		if ((flags & ASYNC_PROC_DONE) != ASYNC_PROC_DONE) {
			/* The read was not finished before we got here. When
			 * the read completes, nfs4_read_cb() will have to
			 * reschedule the request for completion. The resume
			 * will be resolved by nfs4_op_read_resume() which will
			 * free read_data and return the appropriate return
			 * result. We will NOT go async again for the read op
			 * (but could for a subsequent op in the compound).
			 */
			return NFS_REQ_ASYNC_WAIT;
		}
	}

	rc = nfs4_complete_read(data->op_data);

	if (rc != NFS_REQ_ASYNC_WAIT) {
		/* We are completely done with the request. This test wasn't
		 * strictly necessary since nfs4_complete_read doesn't async but
		 * at some future time, the getattr it does might go async so we
		 * might as well be prepared here. Our caller is already
		 * prepared for such a scenario.
		 */
		gsh_free(data->op_data, MEM_COMP_PROTOCOL);
		data->op_data = NULL;
	}

	return rc;
}

enum nfs_req_result nfs4_op_read_plus_resume(struct nfs_argop4 *op,
					     compound_data_t *data,
					     struct nfs_resop4 *resp)
{
	struct nfs4_read_data *read_data = data->op_data;
	enum nfs_req_result rc;
	uint32_t flags;

	if (read_data->read_arg.fsal_resume) {
		/* FSAL is requesting another read2 call on resume */
		atomic_postclear_uint32_t_bits(
			&read_data->flags, ASYNC_PROC_EXIT | ASYNC_PROC_DONE);

		read_data->obj->obj_ops->read2(read_data->obj, true,
					       nfs4_read_cb,
					       &read_data->read_arg, read_data);

		/* Only atomically set the flags if we actually call read2,
		 * otherwise we will have indicated as having been DONE.
		 */
		flags = atomic_postset_uint32_t_bits(&read_data->flags,
						     ASYNC_PROC_EXIT);

		if ((flags & ASYNC_PROC_DONE) != ASYNC_PROC_DONE) {
			/* The read was not finished before we got here. When
			 * the read completes, nfs4_read_cb() will have to
			 * reschedule the request for completion. The resume
			 * will be resolved by nfs4_op_read_resume() which will
			 * free read_data and return the appropriate return
			 * result. We will NOT go async again for the read op
			 * (but could for a subsequent op in the compound).
			 */
			return NFS_REQ_ASYNC_WAIT;
		}
	}

	rc = nfs4_complete_read(read_data);

	if (rc == NFS_REQ_OK) {
		nfs4_complete_read_plus(resp, &read_data->info);
	}

	if (rc != NFS_REQ_ASYNC_WAIT) {
		/* We are completely done with the request. This test wasn't
		 * strictly necessary since nfs4_complete_read doesn't async but
		 * at some future time, the getattr it does might go async so we
		 * might as well be prepared here. Our caller is already
		 * prepared for such a scenario.
		 */
		gsh_free(read_data, MEM_COMP_PROTOCOL);
		data->op_data = NULL;
	}

	return rc;
}

/**
 * @brief Read on a pNFS pNFS data server
 *
 * This function bypasses mdcache and calls directly into the FSAL
 * to perform a data-server read.
 *
 * @param[in]     op   Arguments for nfs41_op
 * @param[in,out] data Compound request's data
 * @param[out]    resp Results for nfs41_op
 *
 * @return per RFC5661, p. 371
 *
 */

static enum nfs_req_result op_dsread(struct nfs_argop4 *op,
				     compound_data_t *data,
				     struct nfs_resop4 *resp)
{
	READ4args *const arg_READ4 = &op->nfs_argop4_u.opread;
	READ4res *const res_READ4 = &resp->nfs_resop4_u.opread;
	/* NFSv4 return code */
	nfsstat4 nfs_status = 0;
	/* Buffer into which data is to be read */
	void *buffer = NULL;
	/* End of file flag */
	bool eof = false;
	READ4resok *resok = &res_READ4->READ4res_u.resok4;

	/* Don't bother calling the FSAL if the read length is 0. */
	if (arg_READ4->count == 0) {
		resok->eof = FALSE;
		resok->data.data_len = 0;
		resok->data.iovcnt = 1;
		resok->data.iov = &resok->iov0;
		resok->iov0.iov_len = 0;
		resok->iov0.iov_base = NULL;
		res_READ4->status = NFS4_OK;
		server_stats_io_done(0, 0, true, false);
		return NFS_REQ_OK;
	}

#ifdef ENABLE_QOS
	struct nfs4_read_data *read_data =
		gsh_calloc(1, sizeof(*read_data), MEM_COMP_PROTOCOL);
	int qos_async_scheduled = 0;

	read_data->res_READ4 = res_READ4;
	read_data->data = data;
	read_data->obj = data->current_obj;
	data->op_data = read_data;
	read_data->qos_flag = IS_QOS_IO;
	qos_async_scheduled =
		qos_process(arg_READ4->count, read_data, data, QOS_READ, true);
	if (qos_async_scheduled == QOS_TASK_SUSPENDED)
		return NFS_REQ_ASYNC_WAIT;

	/* Not suspended: we won't need read_data; free it */
	read_data->qos_flag = 0;
	gsh_free(read_data, MEM_COMP_PROTOCOL);
	data->op_data = NULL;
#endif

	/* Construct the FSAL file handle */

	/* Must allocate buffer as a multiple of BYTES_PER_XDR_UNIT */
	buffer = get_buffer_for_io_response(RNDUP(arg_READ4->count),
					    &resok->data.last_iov_buf_size,
					    false);

	resok->iov0.iov_base = buffer;
	resok->iov0.iov_len = arg_READ4->count;
	resok->data.data_len = arg_READ4->count;
	resok->data.iovcnt = 1;
	resok->data.iov = &resok->iov0;

	nfs_status = op_ctx->ctx_pnfs_ds->s_ops.dsh_read(
		data->current_ds, &arg_READ4->stateid, arg_READ4->offset,
		arg_READ4->count, resok->iov0.iov_base, &resok->data.data_len,
		&eof);

	if (nfs_status != NFS4_OK) {
		server_stats_io_done(arg_READ4->count, 0, false, false);
		if (!op_ctx->is_rdma_buff_used) {
			gsh_free(buffer, MEM_COMP_IO_BUFFER);
		}
		resok->data.data_len = 0;
		resok->iov0.iov_len = 0;
		resok->iov0.iov_base = NULL;
	} else {
		resok->iov0.iov_len = resok->data.data_len;
	}

	resok->eof = eof;

	res_READ4->status = nfs_status;

	server_stats_io_done(arg_READ4->count,
			     res_READ4->READ4res_u.resok4.data.data_len,
			     res_READ4->status == NFS4_OK, false);
	return nfsstat4_to_nfs_req_result(res_READ4->status);
}

/**
 * @brief Read on a pNFS pNFS data server
 *
 * This function bypasses mdcache and calls directly into the FSAL
 * to perform a data-server read.
 *
 * @param[in]     op   Arguments for nfs41_op
 * @param[in,out] data Compound request's data
 * @param[out]    resp Results for nfs41_op
 *
 * @return per RFC5661, p. 371
 *
 */

static void read_plus_io_data_release(void *release_data)
{
	gsh_free(release_data, MEM_COMP_IO_BUFFER);
}

static enum nfs_req_result op_dsread_plus(struct nfs_argop4 *op,
					  compound_data_t *data,
					  struct nfs_resop4 *resp,
					  struct io_info *info)
{
	READ4args *const arg_READ4 = &op->nfs_argop4_u.opread;
	READ_PLUS4res *const res_RPLUS = &resp->nfs_resop4_u.opread_plus;
	contents *contentp = &res_RPLUS->rpr_resok4.rpr_contents;
	/* NFSv4 return code */
	nfsstat4 nfs_status = 0;
	/* Buffer into which data is to be read */
	void *buffer = NULL;
	/* End of file flag */
	bool eof = false;

	/* Don't bother calling the FSAL if the read length is 0. */

	if (arg_READ4->count == 0) {
		res_RPLUS->rpr_resok4.rpr_contents_count = 1;
		res_RPLUS->rpr_resok4.rpr_eof = FALSE;
		contentp->what = NFS4_CONTENT_DATA;
		contentp->data.d_offset = arg_READ4->offset;
		contentp->data.d_data.data_len = 0;
		contentp->data.d_data.iovcnt = 1;
		contentp->data.d_data.iov = &contentp->data.iov0;
		contentp->data.iov0.iov_len = 0;
		contentp->data.iov0.iov_base = NULL;
		res_RPLUS->rpr_status = NFS4_OK;
		server_stats_io_done(0, 0, true, false);
		return NFS_REQ_OK;
	}

	/* Construct the FSAL file handle */

	buffer = gsh_malloc_aligned(4096, RNDUP(arg_READ4->count),
				    MEM_COMP_IO_BUFFER);

	nfs_status = op_ctx->ctx_pnfs_ds->s_ops.dsh_read_plus(
		data->current_ds, &arg_READ4->stateid, arg_READ4->offset,
		arg_READ4->count, buffer, arg_READ4->count, &eof, info);

	res_RPLUS->rpr_status = nfs_status;
	if (nfs_status != NFS4_OK) {
		server_stats_io_done(arg_READ4->count, 0, false, false);
		gsh_free(buffer, MEM_COMP_IO_BUFFER);
		return NFS_REQ_ERROR;
	}

	contentp->what = info->io_content.what;
	res_RPLUS->rpr_resok4.rpr_contents_count = 1;
	res_RPLUS->rpr_resok4.rpr_eof = eof;

	if (info->io_content.what == NFS4_CONTENT_HOLE) {
		gsh_free(buffer, MEM_COMP_IO_BUFFER);
		contentp->hole.di_offset = info->io_content.hole.di_offset;
		contentp->hole.di_length = info->io_content.hole.di_length;
		server_stats_io_done(arg_READ4->count,
				     info->io_content.hole.di_length, true,
				     false);
	}
	if (info->io_content.what == NFS4_CONTENT_DATA) {
		contentp->data.d_offset = info->io_content.data.d_offset;
		contentp->data.d_data.data_len =
			info->io_content.data.d_data.data_len;
		contentp->data.d_data.iovcnt = 1;
		contentp->data.d_data.iov = &contentp->data.iov0;
		contentp->data.iov0.iov_len =
			info->io_content.data.d_data.data_len;
		contentp->data.iov0.iov_base = buffer;
		contentp->data.d_data.release = read_plus_io_data_release;
		contentp->data.d_data.release_data = buffer;
		server_stats_io_done(arg_READ4->count,
				     info->io_content.data.d_data.data_len,
				     true, false);
	}
	return nfsstat4_to_nfs_req_result(res_RPLUS->rpr_status);
}

static void read4_io_data_release(void *release_data)
{
	/* Nothing to do */
}

static enum nfs_req_result nfs4_read(struct nfs_argop4 *op,
				     compound_data_t *data,
				     struct nfs_resop4 *resp, io_direction_t io,
				     struct io_info *info)
{
	READ4args *const arg_READ4 = &op->nfs_argop4_u.opread;
	READ4res *const res_READ4 = &resp->nfs_resop4_u.opread;
	uint64_t size = 0;
	uint64_t offset = 0;
	uint64_t MaxRead = 0;
	uint64_t MaxOffsetRead = 0;
	fsal_status_t fsal_status = { 0, 0 };
	state_t *state_found = NULL;
	state_t *state_open = NULL;
	struct fsal_obj_handle *obj = NULL;
	bool anonymous_started = false;
	state_owner_t *owner = NULL;
	bool bypass = false;
	struct nfs4_read_data *read_data = NULL;
	struct fsal_io_arg *read_arg = NULL;
	uint32_t resp_size;
	/* In case we don't call read2, we indicate the I/O as already done
	 * since in that case we should go ahead and exit as expected.
	 */
	uint32_t flags = ASYNC_PROC_DONE;
	READ4resok *resok = &res_READ4->READ4res_u.resok4;

	res_READ4->status = NFS4_OK;

	/* Do basic checks on a filehandle Only files can be read */
	res_READ4->status = nfs4_sanity_check_FH(data, REGULAR_FILE, true);
	if (res_READ4->status != NFS4_OK)
		return NFS_REQ_ERROR;

	obj = data->current_obj;
	/* Check stateid correctness and get pointer to state (also
	   checks for special stateids) */

	res_READ4->status =
		nfs4_Check_Stateid(&arg_READ4->stateid, obj, &state_found, data,
				   STATEID_SPECIAL_ANY, 0, false, "READ");
	if (res_READ4->status != NFS4_OK)
		return NFS_REQ_ERROR;

	/* NB: After this point, if state_found == NULL, then the
	   stateid is all-0 or all-1 */

	if (state_found != NULL) {
		if (info)
			info->io_advise = state_found->state_data.io_advise;
		switch (state_found->state_type) {
		case STATE_TYPE_SHARE:
			state_open = state_found;
			/* Note this causes an extra refcount, but it
			 * simplifies logic below.
			 */
			inc_state_t_ref(state_open);
			/**
			 * @todo FSF: need to check against existing locks
			 */
			break;

		case STATE_TYPE_LOCK:
			state_open = nfs4_State_Get_Pointer(
				state_found->state_data.lock.openstate_key);

			if (state_open == NULL) {
				res_READ4->status = NFS4ERR_BAD_STATEID;
				goto out;
			}

			/**
			 * @todo FSF: should check that write is in
			 * range of an byte range lock...
			 */
			break;

		case STATE_TYPE_DELEG:
			/* While doing read operation, we need not check
			 * for deleg state or share access. If share access
			 * is write or read or both, we will always allow
			 * reads as per page 112 in RFC 7530.
			 */

			state_open = NULL;
			break;

		default:
			res_READ4->status = NFS4ERR_BAD_STATEID;
			LogDebug(COMPONENT_STATE,
				 "READ with invalid statid of type %d",
				 state_found->state_type);
			goto out;
		}

		/* This is a read operation, this means that the file
		   MUST have been opened for reading */
		if (state_open != NULL &&
		    (state_open->state_data.share.share_access &
		     OPEN4_SHARE_ACCESS_READ) == 0) {
			/* Even if file is open for write, the client
			 * may do accidentally read operation (caching).
			 * Because of this, READ is allowed if not
			 * explicitly denied.  See page 112 in RFC 7530
			 * for more details.
			 */

			if (state_open->state_data.share.share_deny &
			    OPEN4_SHARE_DENY_READ) {
				/* Bad open mode, return NFS4ERR_OPENMODE */
				res_READ4->status = NFS4ERR_OPENMODE;

				if (isDebug(COMPONENT_STATE)) {
					char str[LOG_BUFF_LEN] = "\0";
					struct display_buffer dspbuf = {
						sizeof(str), str, str
					};
					display_stateid(&dspbuf, state_found);
					LogDebug(
						COMPONENT_STATE,
						"READ %s doesn't have OPEN4_SHARE_ACCESS_READ",
						str);
				}
				goto out;
			}
		}

		/**
		 * @todo : this piece of code looks a bit suspicious
		 *  (see Rong's mail)
		 *
		 * @todo: ACE: This works for now.  How do we want to
		 * handle owner confirmation across NFSv4.0/NFSv4.1?
		 * Do we want to mark every NFSv4.1 owner
		 * pre-confirmed, or make the check conditional on
		 * minorversion like we do here?
		 */
		switch (state_found->state_type) {
		case STATE_TYPE_SHARE:
			if (!state_owner_confirmed(state_found)) {
				res_READ4->status = NFS4ERR_BAD_STATEID;
				goto out;
			}
			break;
		case STATE_TYPE_LOCK:
		case STATE_TYPE_DELEG:
			break;
		default:
			/* Sanity check: all other types are illegal.
			 * we should not got that place (similar check
			 * above), anyway it costs nothing to add this
			 * test */
			res_READ4->status = NFS4ERR_BAD_STATEID;
			goto out;
		}
	} else {
		/* Special stateid, no open state, check to see if any
		   share conflicts */
		state_open = NULL;

		/* Special stateid, no open state, check to see if any share
		 * conflicts The stateid is all-0 or all-1
		 */
		bypass = arg_READ4->stateid.seqid != 0;

		/* Check for delegation conflict. */
		if (state_deleg_conflict(obj, false)) {
			res_READ4->status = NFS4ERR_DELAY;
			goto out;
		}

		anonymous_started = true;
	}

	/* Perform permission checks before the FSAL does the read */
	fsal_status = allow_read(obj, ACCESS_CHECK_POLICY_PRE);

	if (FSAL_IS_ERROR(fsal_status)) {
		res_READ4->status = nfs4_Errno_status(fsal_status);
		goto out;
	}

	MaxRead = atomic_fetch_uint64_t(&op_ctx->ctx_export->MaxRead);
	MaxOffsetRead =
		atomic_fetch_uint64_t(&op_ctx->ctx_export->MaxOffsetRead);

	/* Get the size and offset of the read operation */
	offset = arg_READ4->offset;
	size = arg_READ4->count;

	if (MaxOffsetRead < UINT64_MAX) {
		LogFullDebug(COMPONENT_NFS_V4,
			     "Read offset=%" PRIu64 " size=%" PRIu64
			     " MaxOffSet=%" PRIu64,
			     offset, size, MaxOffsetRead);

		/* If the requested offset is at/after the maximum readable
		 * offset, treat as EOF per RFC 7530
		 * return NFS4_OK with 0 bytes and eof=TRUE.
		 */
		if (offset > MaxOffsetRead) {
			/* Offset is beyond max readable offset – treat
			 * as EOF
			 */
			resok->eof = true;
			resok->data.data_len = 0;
			resok->data.iovcnt = 1;
			resok->data.iov = &resok->iov0;
			resok->iov0.iov_len = 0;
			resok->iov0.iov_base = NULL;
			res_READ4->status = NFS4_OK;
			goto out;
		}
		/* Clamp size if the request would run past MaxOffsetRead */
		else if (size > MaxOffsetRead - offset) {
			size = MaxOffsetRead - offset;
		}
	}

	if (size > MaxRead) {
		/* the client asked for too much data, this should normally
		   not happen because client will get FATTR4_MAXREAD value
		   at mount time */

		if (info == NULL ||
		    info->io_content.what != NFS4_CONTENT_HOLE) {
			LogFullDebug(COMPONENT_NFS_V4,
				     "read requested size = %" PRIu64
				     " read allowed size = %" PRIu64,
				     size, MaxRead);
			size = MaxRead;
		}
	}

	/* Now check response size.
	 * size + space for nfsstat4, eof, and data len
	 */
	resp_size = RNDUP(size) + sizeof(nfsstat4) + 2 * sizeof(uint32_t);

	res_READ4->status = check_resp_room(data, resp_size);

	if (res_READ4->status != NFS4_OK)
		goto out;

	data->op_resp_size = resp_size;

	/* If size == 0, no I/O is to be made and everything is
	   alright */
	if (size == 0) {
		/** @todo Should we handle this case for READ_PLUS? */
		/* A size = 0 can not lead to EOF */
		resok->eof = false;
		resok->data.data_len = 0;
		resok->data.iovcnt = 1;
		resok->data.iov = &resok->iov0;
		resok->iov0.iov_len = 0;
		resok->iov0.iov_base = NULL;
		res_READ4->status = NFS4_OK;
		goto out;
	}

	/* Some work is to be done */
	if (!anonymous_started && data->minorversion == 0) {
		owner = get_state_owner_ref(state_found);
		if (owner != NULL) {
			op_ctx->clientid =
				&owner->so_owner.so_nfs4_owner.so_clientid;
		}
	}

	/* Set up result using internal iovec of length 1 that allows FSAL
	 * layer to allocate the read buffer.
	 */
	resok->data.data_len = size;
	resok->data.iovcnt = 1;
	resok->data.iov = &resok->iov0;
	resok->data.iov[0].iov_len = size;
	resok->data.iov[0].iov_base = NULL;
	resok->data.last_iov_buf_size = 0;
	resok->data.release = read4_io_data_release;

	/* Set up args, allocate from heap, iov_len will be 1 */
	read_data = gsh_calloc(1, sizeof(*read_data), MEM_COMP_PROTOCOL);
	LogFullDebug(COMPONENT_NFS_V4, "Allocated read_data %p", read_data);
	read_arg = &read_data->read_arg;
	read_arg->info = info;
	read_arg->state = state_found;
	read_arg->io_request = size;
	read_arg->offset = offset;
	read_arg->iov_count = resok->data.iovcnt;
	read_arg->last_iov_buf_size = &resok->data.last_iov_buf_size;
	read_arg->iov = resok->data.iov;
	read_arg->io_amount = 0;
	read_arg->end_of_file = false;

	read_data->res_READ4 = res_READ4;
	read_data->owner = owner;
	read_data->data = data;
	read_data->obj = obj;

	data->op_data = read_data;

	if (info != NULL) {
		/* We will be using the io_info that is part of read_data */
		read_data->info.io_advise = info->io_advise;
	}

#ifdef ENABLE_QOS
	int qos_async_scheduled = 0;

	read_data->qos_flag = IS_QOS_IO;
	read_data->qos_flag |= (unsigned int)bypass * IS_QOS_IO_READ_BYPASS;
	qos_async_scheduled =
		qos_process(size, read_data, data, QOS_READ, false);
	if (qos_async_scheduled == QOS_TASK_SUSPENDED)
		goto out;
	read_data->qos_flag = 0;
#endif

again:

	/* Do the actual read */
	fsal_read2(obj, bypass, nfs4_read_cb, read_arg, read_data);

	/* Only atomically set the flags if we actually call read2, otherwise
	 * we will have indicated as having been DONE.
	 */
	flags = atomic_postset_uint32_t_bits(&read_data->flags,
					     ASYNC_PROC_EXIT);

out:

	if (state_open != NULL) {
		dec_state_t_ref(state_open);
		state_open = NULL;
	}

#ifdef ENABLE_QOS
	if (qos_async_scheduled == QOS_TASK_SUSPENDED ||
	    (flags & ASYNC_PROC_DONE) != ASYNC_PROC_DONE) {
#else
	if ((flags & ASYNC_PROC_DONE) != ASYNC_PROC_DONE) {
#endif
		/* The read was not finished before we got here. When the
		 * read completes, nfs4_read_cb() will have to reschedule the
		 * request for completion. The resume will be resolved by
		 * nfs4_simple_resume() which will free read_data and return
		 * the appropriate return result. We will NOT go async again for
		 * the read op (but could for a subsequent op in the compound).
		 */
		return NFS_REQ_ASYNC_WAIT;
	}

	if (read_data != NULL && read_arg->fsal_resume) {
		/* FSAL is requesting another read2 call */
		atomic_postclear_uint32_t_bits(
			&read_data->flags, ASYNC_PROC_EXIT | ASYNC_PROC_DONE);
		/* Make the call with the same params, though the FSAL will be
		 * signaled by fsal_resume being set.
		 */
		goto again;
	}

	return nfsstat4_to_nfs_req_result(res_READ4->status);
} /* nfs4_op_read */

/**
 * @brief The NFS4_OP_READ operation
 *
 * This functions handles the READ operation in NFSv4.0 This
 * function can be called only from nfs4_Compound.
 *
 * @param[in]     op    The nfs4_op arguments
 * @param[in,out] data  The compound request's data
 * @param[out]    resp  The nfs4_op results
 *
 * @return Errors as specified by RFC3550 RFC5661 p. 371.
 */

enum nfs_req_result nfs4_op_read(struct nfs_argop4 *op, compound_data_t *data,
				 struct nfs_resop4 *resp)
{
	READ4args *const arg_READ4 = &op->nfs_argop4_u.opread;
	READ4res *const res_READ4 = &resp->nfs_resop4_u.opread;
	enum nfs_req_result rc;

	GSH_AUTO_TRACEPOINT(nfs4, op_read_start, TRACE_INFO,
			    "READ arg: stateid={} offset={} count={}",
			    arg_READ4->stateid.seqid, arg_READ4->offset,
			    arg_READ4->count);

	/* Say we are managing NFS4_OP_READ */
	resp->resop = NFS4_OP_READ;

	/* Encoding the reply hands the read buffer to the transport, which
	 * frees it once the reply is sent. So the slot reply cache can't keep
	 * READ data: a replay would send freed memory and free it again.
	 */
	if (data->sa_cachethis) {
		res_READ4->status = NFS4ERR_REP_TOO_BIG_TO_CACHE;
		return NFS_REQ_ERROR;
	}

	if ((data->minorversion > 0) && nfs4_Is_Fh_DSHandle(&data->currentFH)) {
		/* DS handle, call op_dsread */
		return op_dsread(op, data, resp);
	}

	rc = nfs4_read(op, data, resp, IO_READ, NULL);

	/* We need to complete the request now if we didn't async wait and
	 * op_data (read_data) is present.
	 */
	if (rc != NFS_REQ_ASYNC_WAIT && data->op_data != NULL) {
		/* Go ahead and complete the read. */
		rc = nfs4_complete_read(data->op_data);
	}

	if (rc != NFS_REQ_ASYNC_WAIT && data->op_data != NULL) {
		/* We are completely done with the request. This test wasn't
		 * strictly necessary since nfs4_complete_read doesn't async but
		 * at some future time, the getattr it does might go async so we
		 * might as well be prepared here. Our caller is already
		 * prepared for such a scenario.
		 */
		gsh_free(data->op_data, MEM_COMP_PROTOCOL);
		data->op_data = NULL;
	}

	GSH_AUTO_TRACEPOINT(nfs4, op_read_end, TRACE_INFO,
			    "READ res: rc={} status={} datalen={}", rc,
			    res_READ4->status,
			    res_READ4->READ4res_u.resok4.data.data_len);
	return rc;
}

void xdr_READ4res_uio_release(struct xdr_uio *uio, u_int flags)
{
	int ix;

	LogFullDebug(COMPONENT_NFS_V4,
		     "Releasing %p, references %" PRIi32 ", count %d", uio,
		     uio->uio_references, (int)uio->uio_count);

	if (!(--uio->uio_references)) {
		if (!(op_ctx && op_ctx->is_rdma_buff_used)) {
			for (ix = 0; ix < uio->uio_count; ix++)
				gsh_free(uio->uio_vio[ix].vio_base,
					 MEM_COMP_IO_BUFFER);
		}
		gsh_free(uio, MEM_COMP_PROTOCOL);
	}
}

/**
 * @brief Free data allocated for READ result.
 *
 * This function frees any data allocated for the result of the
 * NFS4_OP_READ operation.
 *
 * @param[in,out] resp  Results fo nfs4_op
 *
 */
void nfs4_op_read_Free(nfs_resop4 *res)
{
	/* Nothing to clean up. */
}

/**
 * @brief The NFS4_OP_READ_PLUS operation
 *
 * This functions handles the READ_PLUS operation in NFSv4.2 This
 * function can be called only from nfs4_Compound.
 *
 * @param[in]     op    The nfs4_op arguments
 * @param[in,out] data  The compound request's data
 * @param[out]    resp  The nfs4_op results
 *
 * @return Errors as specified by RFC3550 RFC5661 p. 371.
 */

enum nfs_req_result nfs4_op_read_plus(struct nfs_argop4 *op,
				      compound_data_t *data,
				      struct nfs_resop4 *resp)
{
	struct io_info info;
	enum nfs_req_result req_result;

	memset(&info, 0, sizeof(info));

	/* Say we are managing NFS4_OP_READ_PLUS */
	resp->resop = NFS4_OP_READ_PLUS;

	/* Like READ data, READ_PLUS data can't be kept in the slot reply cache
	 * (see nfs4_op_read()).
	 */
	if (data->sa_cachethis) {
		resp->nfs_resop4_u.opread_plus.rpr_status =
			NFS4ERR_REP_TOO_BIG_TO_CACHE;
		return NFS_REQ_ERROR;
	}

	/* Make sure there is a usable filehandle before looking inside it for
	 * the DS flag.  nfs4_sanity_check_FH() can't be used here, it needs a
	 * current_obj, which a DS handle doesn't have.
	 */
	resp->nfs_resop4_u.opread_plus.rpr_status =
		nfs4_Is_Fh_Empty(&data->currentFH);
	if (resp->nfs_resop4_u.opread_plus.rpr_status != NFS4_OK)
		return NFS_REQ_ERROR;

	resp->nfs_resop4_u.opread_plus.rpr_status =
		nfs4_Is_Fh_Invalid(&data->currentFH);
	if (resp->nfs_resop4_u.opread_plus.rpr_status != NFS4_OK)
		return NFS_REQ_ERROR;

	if ((data->minorversion > 0) && nfs4_Is_Fh_DSHandle(&data->currentFH)) {
		/* DS handle, call op_dsread */
		return op_dsread_plus(op, data, resp, &info);
	}

	req_result = nfs4_read(op, data, resp, IO_READ_PLUS, &info);

	/* We need to complete the request now if we didn't async wait and
	 * op_data (read_data) is present.
	 */
	if (req_result != NFS_REQ_ASYNC_WAIT && data->op_data != NULL) {
		/* Go ahead and complete the read. */
		req_result = nfs4_complete_read(data->op_data);
	}

	if (req_result == NFS_REQ_OK) {
		struct nfs4_read_data *read_data = data->op_data;

		nfs4_complete_read_plus(resp, read_data != NULL
						      ? &read_data->info
						      : &info);
	}

	if (req_result != NFS_REQ_ASYNC_WAIT && data->op_data != NULL) {
		/* We are completely done with the request. This test wasn't
		 * strictly necessary since nfs4_complete_read doesn't async but
		 * at some future time, the getattr it does might go async so we
		 * might as well be prepared here. Our caller is already
		 * prepared for such a scenario.
		 */
		gsh_free(data->op_data, MEM_COMP_PROTOCOL);
		data->op_data = NULL;
	}

	return req_result;
}

void nfs4_op_read_plus_Free(nfs_resop4 *res)
{
	/* Data buffers are released by xdr_io_data. */
}

/**
 * @brief The NFS4_OP_IO_ADVISE operation
 *
 * This functions handles the IO_ADVISE operation in NFSv4.2 This
 * function can be called only from nfs4_Compound.
 *
 * @param[in]     op    The nfs4_op arguments
 * @param[out]    resp  The nfs4_op results
 *
 * @return Errors as specified by RFC3550 RFC5661 p. 371.
 */

enum nfs_req_result nfs4_op_io_advise(struct nfs_argop4 *op,
				      compound_data_t *data,
				      struct nfs_resop4 *resp)
{
	IO_ADVISE4args *const arg_IO_ADVISE = &op->nfs_argop4_u.opio_advise;
	IO_ADVISE4res *const res_IO_ADVISE = &resp->nfs_resop4_u.opio_advise;
	fsal_status_t fsal_status = { 0, 0 };
	struct io_hints hints;
	state_t *state_found = NULL;
	struct fsal_obj_handle *obj = NULL;

	/* Say we are managing NFS4_OP_IO_ADVISE */
	resp->resop = NFS4_OP_IO_ADVISE;
	res_IO_ADVISE->iaa_status = NFS4_OK;

	hints.hints = 0;
	hints.offset = 0;
	hints.count = 0;

	if (data->minorversion < 2) {
		res_IO_ADVISE->iaa_status = NFS4ERR_NOTSUPP;
		goto done;
	}

	/* Do basic checks on a filehandle Only files can be set */

	res_IO_ADVISE->iaa_status =
		nfs4_sanity_check_FH(data, REGULAR_FILE, true);
	if (res_IO_ADVISE->iaa_status != NFS4_OK)
		goto done;

	obj = data->current_obj;
	/* Check stateid correctness and get pointer to state (also
	   checks for special stateids) */

	res_IO_ADVISE->iaa_status =
		nfs4_Check_Stateid(&arg_IO_ADVISE->iaa_stateid, obj,
				   &state_found, data, STATEID_SPECIAL_ANY, 0,
				   false, "IO_ADVISE");
	if (res_IO_ADVISE->iaa_status != NFS4_OK)
		goto done;

	if (state_found && obj) {
		hints.hints = arg_IO_ADVISE->iaa_hints.map[0];
		hints.offset = arg_IO_ADVISE->iaa_offset;
		hints.count = arg_IO_ADVISE->iaa_count;

		fsal_status = obj->obj_ops->io_advise(obj, &hints);
		if (FSAL_IS_ERROR(fsal_status)) {
			res_IO_ADVISE->iaa_status = NFS4ERR_NOTSUPP;
			goto done;
		}
		/* save hints to use with other operations */
		state_found->state_data.io_advise = hints.hints;

		res_IO_ADVISE->iaa_status = NFS4_OK;
		res_IO_ADVISE->iaa_hints.bitmap4_len = 1;
		res_IO_ADVISE->iaa_hints.map[0] = hints.hints;
	}
done:
	LogDebug(COMPONENT_NFS_V4,
		 "Status  %s hints 0x%X offset %" PRIu64 " count %" PRIu64,
		 nfsstat4_to_str(res_IO_ADVISE->iaa_status), hints.hints,
		 hints.offset, hints.count);

	if (state_found != NULL)
		dec_state_t_ref(state_found);

	return nfsstat4_to_nfs_req_result(res_IO_ADVISE->iaa_status);
} /* nfs4_op_io_advise */

/**
 * @brief Free memory allocated for IO_ADVISE result
 *
 * This function frees any memory allocated for the result of the
 * NFS4_OP_IO_ADVISE operation.
 *
 * @param[in,out] resp nfs4_op results
 */
void nfs4_op_io_advise_Free(nfs_resop4 *resp)
{
	/* Nothing to be done */
}

enum nfs_req_result nfs4_op_seek(struct nfs_argop4 *op, compound_data_t *data,
				 struct nfs_resop4 *resp)
{
	SEEK4args *const arg_SEEK = &op->nfs_argop4_u.opseek;
	SEEK4res *const res_SEEK = &resp->nfs_resop4_u.opseek;
	fsal_status_t fsal_status = { 0, 0 };
	state_t *state_found = NULL;
	struct fsal_obj_handle *obj = NULL;
	struct io_info info;

	/* Say we are managing NFS4_OP_SEEK */
	resp->resop = NFS4_OP_SEEK;

	if (data->minorversion < 2) {
		res_SEEK->sr_status = NFS4ERR_NOTSUPP;
		goto done;
	}
	res_SEEK->sr_status = NFS4_OK;

	/* Do basic checks on a filehandle Only files can be set */
	res_SEEK->sr_status = nfs4_sanity_check_FH(data, REGULAR_FILE, true);
	if (res_SEEK->sr_status != NFS4_OK)
		goto done;

	obj = data->current_obj;
	/* Check stateid correctness and get pointer to state (also
	   checks for special stateids) */

	res_SEEK->sr_status =
		nfs4_Check_Stateid(&arg_SEEK->sa_stateid, obj, &state_found,
				   data, STATEID_SPECIAL_ANY, 0, false, "SEEK");
	if (res_SEEK->sr_status != NFS4_OK)
		goto done;

	if (state_found != NULL) {
		info.io_advise = state_found->state_data.io_advise;
		info.io_content.what = arg_SEEK->sa_what;

		if (arg_SEEK->sa_what == NFS4_CONTENT_DATA ||
		    arg_SEEK->sa_what == NFS4_CONTENT_HOLE) {
			info.io_content.hole.di_offset = arg_SEEK->sa_offset;
		} else
			info.io_content.adb.adb_offset = arg_SEEK->sa_offset;

		fsal_status = obj->obj_ops->seek2(obj, state_found, &info);
		if (FSAL_IS_ERROR(fsal_status)) {
			res_SEEK->sr_status = nfs4_Errno_status(fsal_status);
			goto done;
		}
		res_SEEK->sr_resok4.sr_eof = info.io_eof;
		res_SEEK->sr_resok4.sr_offset = info.io_content.hole.di_offset;
	}
done:
	LogDebug(COMPONENT_NFS_V4, "Status  %s type %d offset %" PRIu64,
		 nfsstat4_to_str(res_SEEK->sr_status), arg_SEEK->sa_what,
		 arg_SEEK->sa_offset);

	if (state_found != NULL)
		dec_state_t_ref(state_found);

	return nfsstat4_to_nfs_req_result(res_SEEK->sr_status);
}

/**
 * @brief Free memory allocated for SEEK result
 *
 * This function frees any memory allocated for the result of the
 * NFS4_OP_SEEK operation.
 *
 * @param[in,out] resp nfs4_op results
 */
void nfs4_op_seek_Free(nfs_resop4 *resp)
{
	/* Nothing to be done */
}
