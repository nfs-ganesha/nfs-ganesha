// SPDX-License-Identifier: LGPL-3.0-or-later
/*
 * Copyright CEA/DAM/DIF  2010
 *  Author: Philippe Deniel (philippe.deniel@cea.fr)
 *
 * --------------------------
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

#include "config.h"
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <fcntl.h>
#include <sys/file.h> /* for having FNDELAY */
#include "hashtable.h"
#include "log.h"
#include "nfs_core.h"
#include "nfs_exports.h"
#include <os/quota.h> /* For USRQUOTA */
#include "rquota.h"
#include "nfs_proto_functions.h"
#include "export_mgr.h"
#include "nfs_creds.h"

/**
 * @brief The Rquota getquota function, for all versions.
 *
 * @param[in]  arg    Ignored
 * @param[in]  req    Ignored
 * @param[out] res    Ignored
 *
 */
int rquota_getquota(nfs_arg_t *arg, struct svc_req *req, nfs_res_t *res)
{
	fsal_status_t fsal_status;
	fsal_quota_t fsal_quota;
	int quota_type = USRQUOTA;
	struct gsh_export *exp = NULL;
	char *quota_path;
	getquota_rslt *qres = &res->res_rquota_getquota;
	char path[MAXPATHLEN];
	int quota_id;
	uint64_t bhardlimitscaled = 0;
	uint64_t bsoftlimitscaled = 0;
	uint64_t curblocksscaled = 0;
	uint64_t bsizescaled = 0;

	LogFullDebug(COMPONENT_NFSPROTO,
		     "REQUEST PROCESSING: Calling RQUOTA_GETQUOTA");

	if (req->rq_msg.cb_vers == EXT_RQUOTAVERS) {
		quota_type = arg->arg_ext_rquota_getquota.gqa_type;
		quota_id = arg->arg_ext_rquota_getquota.gqa_id;
	} else {
		quota_id = arg->arg_rquota_getquota.gqa_uid;
	}
	qres->status = Q_EPERM;

	quota_path = check_handle_lead_slash(arg->arg_rquota_getquota.gqa_pathp,
					     path, MAXPATHLEN);
	if (quota_path == NULL)
		return NFS_REQ_OK;

	/*  Find the export for the dirname (using as well Path, Pseudo, or Tag)
	 */
	if (quota_path[0] != '/') {
		LogFullDebug(COMPONENT_NFSPROTO,
			     "Searching for export by tag for %s", quota_path);
		exp = get_gsh_export_by_tag(quota_path);
	} else if (nfs_param.core_param.mount_path_pseudo) {
		LogFullDebug(COMPONENT_NFSPROTO,
			     "Searching for export by pseudo for %s",
			     quota_path);
		exp = get_gsh_export_by_pseudo(quota_path, false);
	} else {
		LogFullDebug(COMPONENT_NFSPROTO,
			     "Searching for export by path for %s", quota_path);
		exp = get_gsh_export_by_path(quota_path, false);
	}

	if (exp == NULL) {
		/* No export found, return ACCESS error. */
		LogEvent(COMPONENT_NFSPROTO, "Export entry for %s not found",
			 quota_path);

		/* entry not found. */
		return NFS_REQ_OK;
	}

	/* Add export to op_ctx, will be released in free_args */
	set_op_context_export(exp);

	/* The dispatcher's export access gate already ran, but it ran
	 * before this path was resolved, so op_ctx->ctx_export was still
	 * NULL and every one of its branches was skipped.  Apply the
	 * export's permissions here instead, the way mnt_Mnt() does for
	 * MOUNT, which resolves its export the same way and for the same
	 * reason.
	 *
	 * This has to come before nfs_req_creds() so that squash_creds()
	 * sees the export's Squash setting.  Until it did, export_perms
	 * still held the all-access, no-squash defaults that
	 * init_op_context() seeds, so a caller claiming uid 0 stayed root
	 * no matter what the export said.
	 */
	export_check_access();

	if ((op_ctx->export_perms.options &
	     (EXPORT_OPTION_READ_ACCESS | EXPORT_OPTION_MD_READ_ACCESS)) == 0) {
		LogInfo(COMPONENT_NFSPROTO,
			"Client %s may not read a quota on Export_Id %d (%s)",
			op_ctx->client ? op_ctx->client->hostaddr_str
				       : "unknown client",
			exp->export_id, quota_path);

		/* qres->status is already Q_EPERM */
		return NFS_REQ_OK;
	}

	/* Test if the export allows the authentication flavour used.
	 *
	 * For NFS and NFSACL the gate does this, but only for a procedure
	 * whose dispatch entry carries SUPPORTS_GSS.  Adding that bit to
	 * the RQUOTA entries would change nothing, for the same reason
	 * MAKES_WRITE would not have: the block it gates is inside the
	 * same ctx_export != NULL test as everything else there.
	 */
	if (!export_check_security(req)) {
		LogInfo(COMPONENT_NFSPROTO,
			"Client %s may not read a quota on Export_Id %d (%s) with the authentication flavour it used",
			op_ctx->client ? op_ctx->client->hostaddr_str
				       : "unknown client",
			exp->export_id, quota_path);

		/* qres->status is already Q_EPERM */
		return NFS_REQ_OK;
	}

	/* Get creds */
	if (nfs_req_creds(req) == NFS4ERR_ACCESS) {
		const char *client_ip = op_ctx->client
						? op_ctx->client->hostaddr_str
						: "<unknown client>";

		LogInfo(COMPONENT_NFSPROTO,
			"could not get uid and gid, rejecting client %s",
			client_ip);
		return NFS_REQ_OK;
	}

	fsal_status = exp->fsal_export->exp_ops.get_quota(exp->fsal_export,
							  CTX_FULLPATH(op_ctx),
							  quota_type, quota_id,
							  &fsal_quota);

	if (FSAL_IS_ERROR(fsal_status)) {
		if (fsal_status.major == ERR_FSAL_NO_QUOTA)
			qres->status = Q_NOQUOTA;
		return NFS_REQ_OK;
	}
	/* success */
	bhardlimitscaled = fsal_quota.bhardlimit;
	bsoftlimitscaled = fsal_quota.bsoftlimit;
	curblocksscaled = fsal_quota.curblocks;
	bsizescaled = fsal_quota.bsize;
	while ((bhardlimitscaled > UINT32_MAX) ||
	       (bsoftlimitscaled > UINT32_MAX) ||
	       (curblocksscaled > UINT32_MAX)) {
		/* check if we hit the limit of scaling, then limit to max */
		if ((bsizescaled << 1) > UINT32_MAX) {
			if (bhardlimitscaled > UINT32_MAX)
				bhardlimitscaled = UINT32_MAX;
			if (bsoftlimitscaled > UINT32_MAX)
				bsoftlimitscaled = UINT32_MAX;
			if (curblocksscaled > UINT32_MAX)
				curblocksscaled = UINT32_MAX;
		} else {
			/* we can still scale */
			bhardlimitscaled = bhardlimitscaled >> 1;
			bsoftlimitscaled = bsoftlimitscaled >> 1;
			curblocksscaled = curblocksscaled >> 1;
			bsizescaled = bsizescaled << 1;
		}
	}
	qres->getquota_rslt_u.gqr_rquota.rq_active = TRUE;
	/* items that have changed due to scaling */
	qres->getquota_rslt_u.gqr_rquota.rq_bsize = bsizescaled;
	qres->getquota_rslt_u.gqr_rquota.rq_bhardlimit = bhardlimitscaled;
	qres->getquota_rslt_u.gqr_rquota.rq_bsoftlimit = bsoftlimitscaled;
	qres->getquota_rslt_u.gqr_rquota.rq_curblocks = curblocksscaled;
	/* items carried over unchanged */
	qres->getquota_rslt_u.gqr_rquota.rq_curfiles = fsal_quota.curfiles;
	qres->getquota_rslt_u.gqr_rquota.rq_fhardlimit = fsal_quota.fhardlimit;
	qres->getquota_rslt_u.gqr_rquota.rq_fsoftlimit = fsal_quota.fsoftlimit;
	qres->getquota_rslt_u.gqr_rquota.rq_btimeleft = fsal_quota.btimeleft;
	qres->getquota_rslt_u.gqr_rquota.rq_ftimeleft = fsal_quota.ftimeleft;
	qres->status = Q_OK;

	return NFS_REQ_OK;
} /* rquota_getquota */

/**
 * @brief Free the result structure allocated for rquota_getquota
 *
 *
 * @param[in,out] res Pointer to the result structure.
 */
void rquota_getquota_Free(nfs_res_t *res)
{
	/* Nothing to do */
}
