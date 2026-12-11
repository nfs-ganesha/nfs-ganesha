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
 * @file  nfs_read_conf.c
 * @brief This file tables required for parsing the NFS specific parameters.
 */

#include "config.h"
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <fcntl.h>
#include <sys/file.h> /* for having FNDELAY */
#include <sys/socket.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <ctype.h>
#include <ifaddrs.h>
#include "log.h"
#include "fsal.h"
#include "nfs23.h"
#include "nfs4.h"
#include "mount.h"
#include "nfs_core.h"
#include "nfs_file_handle.h"
#include "nfs_exports.h"
#include "nfs_proto_functions.h"
#include "nfs_dupreq.h"
#include "config_parsing.h"
#include "pwnam_wrappers.h"
#include "nfs_qos.h"
#include "nfs_cluster_qos.h"
#include "cluster_members.h"

/**
 * @brief Core configuration parameters
 */

static struct config_item_list udp_listener_type[] = {
	CONFIG_LIST_TOK("false", UDP_LISTENER_NONE),
	CONFIG_LIST_TOK("no", UDP_LISTENER_NONE),
	CONFIG_LIST_TOK("off", UDP_LISTENER_NONE),
	CONFIG_LIST_TOK("true", UDP_LISTENER_ALL),
	CONFIG_LIST_TOK("yes", UDP_LISTENER_ALL),
	CONFIG_LIST_TOK("on", UDP_LISTENER_ALL),
	CONFIG_LIST_TOK("mount", UDP_LISTENER_MOUNT),
	CONFIG_LIST_TOK("nlm", UDP_LISTENER_NLM),
	CONFIG_LIST_TOK("rquota", UDP_LISTENER_RQUOTA),
	CONFIG_LIST_EOL
};

/**
 * @brief host options for assigning root privileges
 */

static struct config_item_list root_kerberos_principal_options[] = {
	CONFIG_LIST_TOK("none", ROOT_KERBEROS_PRINCIPAL_NONE),
	CONFIG_LIST_TOK("nfs", ROOT_KERBEROS_PRINCIPAL_NFS),
	CONFIG_LIST_TOK("root", ROOT_KERBEROS_PRINCIPAL_ROOT),
	CONFIG_LIST_TOK("host", ROOT_KERBEROS_PRINCIPAL_HOST),
	CONFIG_LIST_TOK("all", ROOT_KERBEROS_PRINCIPAL_ALL),
	CONFIG_LIST_EOL
};

static struct config_item_list pwnam_implementation_options[] = {
	CONFIG_LIST_TOK("nsswitch", PWNAM_IMPLEMENTATION__NSSWITCH),
	CONFIG_LIST_TOK("sssd", PWNAM_IMPLEMENTATION__SSSD),
	CONFIG_LIST_EOL,
};

static struct config_item_list protocols[] = {
	CONFIG_LIST_TOK("none", CORE_OPTION_NONE),
#ifdef _USE_NFS3
	CONFIG_LIST_TOK("3", CORE_OPTION_NFSV3),
	CONFIG_LIST_TOK("v3", CORE_OPTION_NFSV3),
	CONFIG_LIST_TOK("nfs3", CORE_OPTION_NFSV3),
	CONFIG_LIST_TOK("nfsv3", CORE_OPTION_NFSV3),
#endif
	CONFIG_LIST_TOK("4", CORE_OPTION_NFSV4),
	CONFIG_LIST_TOK("v4", CORE_OPTION_NFSV4),
	CONFIG_LIST_TOK("nfs4", CORE_OPTION_NFSV4),
	CONFIG_LIST_TOK("nfsv4", CORE_OPTION_NFSV4),
#ifdef RPC_VSOCK
	CONFIG_LIST_TOK("nfsvsock", CORE_OPTION_NFS_VSOCK),
#endif
#ifdef _USE_NFS_RDMA
	CONFIG_LIST_TOK("nfsrdma", CORE_OPTION_NFS_RDMA),
	CONFIG_LIST_TOK("rpcrdma", CORE_OPTION_NFS_RDMA),
#endif
	CONFIG_LIST_EOL
};

/**
 * @brief Support all protocols
 */
#ifdef _USE_NFS3
#define DEFAULT_INCLUDES_NFSV3 CORE_OPTION_NFSV3
#else
#define DEFAULT_INCLUDES_NFSV3 CORE_OPTION_NONE
#endif

#define DEFAULT_INCLUDES_NFSV4 CORE_OPTION_NFSV4

#define DEFAULT_PROTOCOLS (DEFAULT_INCLUDES_NFSV3 | DEFAULT_INCLUDES_NFSV4)

#ifdef _USE_NFS_RDMA
static struct config_item_list nfs_rdma_protocol_versions[] = {
	CONFIG_LIST_TOK("NONE", NFS_RDMA_ENABLE_FOR_NONE),

	CONFIG_LIST_TOK("3", NFS_RDMA_ENABLE_FOR_NFSV3),
	CONFIG_LIST_TOK("v3", NFS_RDMA_ENABLE_FOR_NFSV3),
	CONFIG_LIST_TOK("NFS3", NFS_RDMA_ENABLE_FOR_NFSV3),
	CONFIG_LIST_TOK("NFSv3", NFS_RDMA_ENABLE_FOR_NFSV3),

	CONFIG_LIST_TOK("4.0", NFS_RDMA_ENABLE_FOR_NFSV40),
	CONFIG_LIST_TOK("v4.0", NFS_RDMA_ENABLE_FOR_NFSV40),
	CONFIG_LIST_TOK("NFS4.0", NFS_RDMA_ENABLE_FOR_NFSV40),
	CONFIG_LIST_TOK("NFSv4.0", NFS_RDMA_ENABLE_FOR_NFSV40),

	CONFIG_LIST_TOK("4.1", NFS_RDMA_ENABLE_FOR_NFSV41),
	CONFIG_LIST_TOK("v4.1", NFS_RDMA_ENABLE_FOR_NFSV41),
	CONFIG_LIST_TOK("NFS4.1", NFS_RDMA_ENABLE_FOR_NFSV41),
	CONFIG_LIST_TOK("NFSv4.1", NFS_RDMA_ENABLE_FOR_NFSV41),

	CONFIG_LIST_TOK("4.2", NFS_RDMA_ENABLE_FOR_NFSV42),
	CONFIG_LIST_TOK("v4.2", NFS_RDMA_ENABLE_FOR_NFSV42),
	CONFIG_LIST_TOK("NFS4.2", NFS_RDMA_ENABLE_FOR_NFSV42),
	CONFIG_LIST_TOK("NFSv4.2", NFS_RDMA_ENABLE_FOR_NFSV42),

	CONFIG_LIST_TOK("ALL", NFS_RDMA_ENABLE_FOR_ALL),
	CONFIG_LIST_EOL
};
#endif

/**
 * @brief Process a list of hosts for haproxy_hosts
 *
 * CONFIG_PROC handler that gets called for each token in the term list.
 * Create a exportlist_client_entry for each token and link it into
 * the proto host's cle_list list head.  We will pass that head to the
 * export in commit.
 *
 * NOTES: this is the place to expand a node list with perhaps moving the
 * call to add_client into the expander rather than build a list there
 * to be then walked here...
 *
 * @param token [IN] pointer to token string from parse tree
 * @param type_hint [IN] a type hint from what the parser recognized
 * @param item [IN] pointer to the config item table entry
 * @param param_addr [IN] pointer to prototype host entry
 * @param err_type [OUT] error handling
 * @return error count
 */

static int haproxy_host_adder(const char *token, enum term_type type_hint,
			      struct config_item *item, void *param_addr,
			      void *cnode, struct config_error_type *err_type)
{
	struct base_client_entry *host;
	int rc;

	host = container_of(param_addr, struct base_client_entry, cle_list);

	LogMidDebug(COMPONENT_CONFIG, "Adding host %s", token);

	rc = add_client(COMPONENT_CONFIG, &host->cle_list, token, type_hint,
			MEM_COMP_CONFIG, cnode, err_type, NULL, NULL, NULL);
	return rc;
}

static int cluster_members_adder(const char *token, enum term_type type_hint,
				 struct config_item *item, void *param_addr,
				 void *cnode,
				 struct config_error_type *err_type)
{
	struct base_client_entry *host;
	int rc;

	if (type_hint != TERM_V4ADDR && type_hint != TERM_V6ADDR) {
		/* Currently only allow individual addresses */
		config_proc_error(cnode, err_type,
				  "Expected a IPv4 or IPv6 address, got (%s)",
				  token);
		err_type->invalid = true;
		return 1;
	}

	host = container_of(param_addr, struct base_client_entry, cle_list);

	LogMidDebug(COMPONENT_CONFIG, "Adding host %s", token);

	rc = add_client(COMPONENT_CONFIG, &host->cle_list, token, type_hint,
			MEM_COMP_CONFIG, cnode, err_type, NULL, NULL, NULL);
	return rc;
}

/**
 * @brief Initialize a core_param block
 *
 */

static void *core_param_init(void *link_mem, void *self_struct)
{
	if (self_struct != NULL) {
		/* Initialization case */
		nfs_core_parameter_t *core_param = self_struct;

		memset(core_param, 0, sizeof(*core_param));
		glist_init(&core_param->haproxy_hosts);
		glist_init(&core_param->cluster_members);
		glist_init(&core_param->cluster_self);
		return self_struct;
	} else if (self_struct == NULL) {
		return link_mem;
	} else {
		/* free resources case - this should never be called, but is
		 * present for completeness.
		 */
		return NULL;
	}
}

static int core_commit(void *node, void *link_mem, void *self_struct,
		       struct config_error_type *err_type)
{
	LogDebug(COMPONENT_CONFIG, "NFS_CORE_PARAM commit");

	PTHREAD_RWLOCK_wrlock(&nfs_core_lock);

	remove_self_cluster_members();

	Log_ClientList_Level(COMPONENT_CONFIG, NIV_INFO, "Cluster_Members",
			     &nfs_param.core_param.cluster_members);

	/* NOTE: qos_core_commit will call populate_cqos_hosts after core
	 *       paramaters have been fully processed. This ordering is
	 *       required so the Cluster_Members parameter has been processed.
	 */

	PTHREAD_RWLOCK_unlock(&nfs_core_lock);

	return 0;
}

void FreeCoreClient(struct base_client_entry *client)
{
	gsh_free(client, MEM_COMP_CONFIG);
}

static int core_update(void *node, void *link_mem, void *self_struct,
		       struct config_error_type *err_type)
{
	nfs_core_parameter_t *updates = self_struct;
	int errcnt = 0;

	PTHREAD_RWLOCK_wrlock(&nfs_core_lock);

	LogEvent(COMPONENT_CONFIG, "NFS_CORE_PARAM update");

	/* Process RPC parameter that cannot be updated */
	if (updates->rpc.gss.ctx_hash_partitions !=
	    NFS_pcp.rpc.gss.ctx_hash_partitions) {
		LogWarn(COMPONENT_CONFIG,
			"NFS_CORE_PARAM RPC_GSS_Npart can not be updated.");
		err_type->invalid = true;
		errcnt++;
	}

#ifdef _USE_NFS_RDMA
	if (updates->rpc.rdma_credits != NFS_pcp.rpc.rdma_credits) {
		LogWarn(COMPONENT_CONFIG,
			"NFS_CORE_PARAM MaxRPCRdmaCredits can not be updated.");
		err_type->invalid = true;
		errcnt++;
	}
#endif

	if (updates->rpc.max_recv_buffer_size !=
	    NFS_pcp.rpc.max_recv_buffer_size) {
		LogWarn(COMPONENT_CONFIG,
			"NFS_CORE_PARAM MaxRPCRecvBufferSize can not be updated.");
		err_type->invalid = true;
		errcnt++;
	}

	if (updates->rpc.max_send_buffer_size !=
	    NFS_pcp.rpc.max_send_buffer_size) {
		LogWarn(COMPONENT_CONFIG,
			"NFS_CORE_PARAM MaxRPCSendBufferSize can not be updated.");
		err_type->invalid = true;
		errcnt++;
	}

	if (updates->rpc.tcp_zerocopy_enabled !=
	    NFS_pcp.rpc.tcp_zerocopy_enabled) {
		LogWarn(COMPONENT_CONFIG,
			"NFS_CORE_PARAM Tcp_Zerocopy_Enabled can not be updated.");
		err_type->invalid = true;
		errcnt++;
	}

	/* Verify Cluster_Memners doesn't change from empty to non-empty or
	 * reverse. It is valid for the list to ONLY be a single address that is
	 * the node's address as a way of reducing from clustered to
	 * non-cluustered, but the list can't be entirely removed.
	 */
	if (glist_empty(&updates->cluster_members) &&
	    (!glist_empty(&NFS_pcp.cluster_members) ||
	     !glist_empty(&NFS_pcp.cluster_self))) {
		LogWarn(COMPONENT_CONFIG,
			"NFS_CORE_PARAM Change of Cluster_Members from non-empty to empty is invalid");
		err_type->invalid = true;
		errcnt++;
	}

	if (!glist_empty(&updates->cluster_members) &&
	    glist_empty(&NFS_pcp.cluster_members) &&
	    glist_empty(&NFS_pcp.cluster_self)) {
		LogWarn(COMPONENT_CONFIG,
			"NFS_CORE_PARAM Change of Cluster_Members from empty to non-empty is invalid");
		err_type->invalid = true;
		errcnt++;
	}

	if (errcnt > 0)
		goto out;

	/* Process the RPC parameters that can be updated */
	if (memcmp(&NFS_pcp.rpc, &updates->rpc, sizeof(updates->rpc)) != 0) {
		/* RPC parameters have changed */
		NFS_pcp.rpc = updates->rpc;
		if (!rpc_init_or_update()) {
			/* We really can't recover and we don't know what might
			 * have actually been done inside ntirpc so let's just
			 * abort.
			 */
			LogFatal(
				COMPONENT_CONFIG,
				"NFS_CORE_PARAM Update of RPC parameters failed.");
		}
	}

	/* Deal with update of HAProxy_Hosts and Cluster_Members */
	glist_swap_lists(&NFS_pcp.haproxy_hosts, &updates->haproxy_hosts);
	glist_swap_lists(&NFS_pcp.cluster_members, &updates->cluster_members);

	/* Drop prior self-stripped entries; rebuild from the new peer list. */
	FreeClientList(&NFS_pcp.cluster_self, FreeCoreClient);
	remove_self_cluster_members();

	Log_ClientList_Level(COMPONENT_CONFIG, NIV_INFO, "Cluster_Members",
			     &nfs_param.core_param.cluster_members);

#ifdef ENABLE_CLUSTER_QOS
	/*
	 * Cluster QoS global structures needs to be updated
	 * with cluster_members details.
	 *
	 * NOTE: QOS_DEFAULT_CONFIG parameters are NOT dynamically updateable
	 *       but Cluster QoS uses Cluster_Members and DOES support dynamic
	 *       update of cqos_hosts, so we need to handle that here.
	 */
	if (qos_block_config.enable_cluster_qos)
		populate_cqos_hosts();
#endif

out:

	/* Free any unused or swapped allocated memory */
	FreeClientList(&updates->haproxy_hosts, FreeCoreClient);
	FreeClientList(&updates->cluster_members, FreeCoreClient);

	gsh_free(updates->interface_name, MEM_COMP_CONFIG);
	updates->interface_name = NULL;
	gsh_free(updates->ganesha_modules_loc, MEM_COMP_CONFIG);
	updates->ganesha_modules_loc = NULL;
	gsh_free(updates->dbus_name_prefix, MEM_COMP_CONFIG);
	updates->dbus_name_prefix = NULL;

	PTHREAD_RWLOCK_unlock(&nfs_core_lock);

	return errcnt;
}

static struct config_item core_params[] = {
	CONF_ITEM_PROC_MULT("HAProxy_Hosts", noop_conf_init, haproxy_host_adder,
			    nfs_core_param, haproxy_hosts),
	CONF_ITEM_PROC_MULT("Cluster_Members", noop_conf_init,
			    cluster_members_adder, nfs_core_param,
			    cluster_members),
	CONF_ITEM_UI16("NFS_Port", 0, UINT16_MAX, NFS_PORT, nfs_core_param,
		       port[P_NFS]),
#ifdef _USE_NFS3
	CONF_ITEM_UI16("MNT_Port", 0, UINT16_MAX, 0, nfs_core_param,
		       port[P_MNT]),
#endif
#ifdef _USE_NLM
	CONF_ITEM_UI16("NLM_Port", 0, UINT16_MAX, 0, nfs_core_param,
		       port[P_NLM]),
	CONF_ITEM_BOOL("Unmonitor_On_Shutdown", true, nfs_core_param,
		       unmonitor_on_shutdown),
#ifdef _INTERNAL_STATD
	CONF_ITEM_UI16("NSM_Port", 0, UINT16_MAX, 0, nfs_core_param,
		       port[P_STATD]),
	CONF_ITEM_BOOL("Internal_statd", false, nfs_core_param, internal_statd),
	/* We need this config variable to provide SM_PROG to various parts of
	 * Ganesha, but it really should never be changed. Clients aren't
	 * going to know that they should look for statd using a different
	 * RPC program number. For this reason, the variable is not documented.
	 */
	CONF_ITEM_UI32("NSM_Program", SM_PROG, SM_PROG, SM_PROG, nfs_core_param,
		       program[P_STATD]),
#endif
#endif
#ifdef _USE_RQUOTA
	CONF_ITEM_UI16("Rquota_Port", 0, UINT16_MAX, RQUOTA_PORT,
		       nfs_core_param, port[P_RQUOTA]),
#endif
#ifdef ENABLE_CLUSTER_QOS
	CONF_ITEM_UI16("Cqos_Port", 0, UINT16_MAX, CQOS_PORT, nfs_core_param,
		       port[P_CQOS]),
#endif
#ifdef _USE_NFS_RDMA
	CONF_ITEM_UI16("NFS_RDMA_Port", 0, UINT16_MAX, NFS_RDMA_PORT,
		       nfs_core_param, port[P_NFS_RDMA]),
	CONF_ITEM_LIST("NFS_RDMA_Protocol_Versions", NFS_RDMA_ENABLE_BY_DEFAULT,
		       nfs_rdma_protocol_versions, nfs_core_param,
		       nfs_rdma_supported_protocol_versions),
#endif

	CONF_ITEM_IP_ADDR("Bind_Addr", "0.0.0.0", nfs_core_param, bind_addr),
	CONF_ITEM_STR("Interface_Name", 1, IF_NAMESIZE, NULL, nfs_core_param,
		      interface_name),
	CONF_ITEM_UI32("NFS_Program", 1, INT32_MAX, NFS_PROGRAM, nfs_core_param,
		       program[P_NFS]),
#ifdef _USE_NFS3
	CONF_ITEM_UI32("MNT_Program", 1, INT32_MAX, MOUNTPROG, nfs_core_param,
		       program[P_MNT]),
#endif
#ifdef _USE_NLM
	CONF_ITEM_UI32("NLM_Program", 1, INT32_MAX, NLMPROG, nfs_core_param,
		       program[P_NLM]),
#endif
#ifdef _USE_RQUOTA
	CONF_ITEM_UI32("Rquota_Program", 1, INT32_MAX, RQUOTAPROG,
		       nfs_core_param, program[P_RQUOTA]),
#endif
#ifdef ENABLE_CLUSTER_QOS
	CONF_ITEM_UI32("Cqos_Program", 1, INT32_MAX, CQOSPROG, nfs_core_param,
		       program[P_CQOS]),
#endif
#ifdef USE_NFSACL3
	CONF_ITEM_UI32("NFSACL_Program", 1, INT32_MAX, NFSACLPROG,
		       nfs_core_param, program[P_NFSACL]),
#endif
	CONF_ITEM_BOOL("Drop_IO_Errors", false, nfs_core_param, drop_io_errors),
	CONF_ITEM_BOOL("Drop_Inval_Errors", false, nfs_core_param,
		       drop_inval_errors),
	CONF_ITEM_BOOL("Drop_Delay_Errors", false, nfs_core_param,
		       drop_delay_errors),
	CONF_ITEM_BOOL("DRC_Disabled", false, nfs_core_param, drc.disabled),
	CONF_ITEM_UI32("DRC_Recycle_Hiwat", 1, 1000000, DRC_RECYCLE_HIWAT,
		       nfs_core_param, drc.recycle_hiwat),
	CONF_ITEM_UI32("DRC_TCP_Npart", 1, 20, DRC_TCP_NPART, nfs_core_param,
		       drc.tcp.npart),
	CONF_ITEM_UI32("DRC_TCP_Size", 1, 32767, DRC_TCP_SIZE, nfs_core_param,
		       drc.tcp.size),
	CONF_ITEM_UI32("DRC_TCP_Cachesz", 1, 255, DRC_TCP_CACHESZ,
		       nfs_core_param, drc.tcp.cachesz),
	CONF_ITEM_UI32("DRC_TCP_Hiwat", 1, 256, DRC_TCP_HIWAT, nfs_core_param,
		       drc.tcp.hiwat),
	CONF_ITEM_UI32("DRC_TCP_Recycle_Npart", 1, 20, DRC_TCP_RECYCLE_NPART,
		       nfs_core_param, drc.tcp.recycle_npart),
	CONF_ITEM_UI32("DRC_TCP_Recycle_Expire_S", 0, 60 * 60, 600,
		       nfs_core_param, drc.tcp.recycle_expire_s),
	CONF_ITEM_BOOL("DRC_TCP_Checksum", DRC_TCP_CHECKSUM, nfs_core_param,
		       drc.tcp.checksum),
	CONF_ITEM_UI32("DRC_UDP_Npart", 1, 100, DRC_UDP_NPART, nfs_core_param,
		       drc.udp.npart),
	CONF_ITEM_UI32("DRC_UDP_Size", 512, 32768, DRC_UDP_SIZE, nfs_core_param,
		       drc.udp.size),
	CONF_ITEM_UI32("DRC_UDP_Cachesz", 1, 2047, DRC_UDP_CACHESZ,
		       nfs_core_param, drc.udp.cachesz),
	CONF_ITEM_UI32("DRC_UDP_Hiwat", 1, 32768, DRC_UDP_HIWAT, nfs_core_param,
		       drc.udp.hiwat),
	CONF_ITEM_BOOL("DRC_UDP_Checksum", DRC_UDP_CHECKSUM, nfs_core_param,
		       drc.udp.checksum),
	CONF_ITEM_UI32("RPC_Max_Connections", 1, 1000000, 1024, nfs_core_param,
		       rpc.max_connections),
	CONF_ITEM_UI32("RPC_Idle_Timeout_S", 0, 60 * 60, 300, nfs_core_param,
		       rpc.idle_timeout_s),
	CONF_ITEM_UI32("MaxRPCSendBufferSize", 1, 1048576 * 9,
		       NFS_DEFAULT_SEND_BUFFER_SIZE, nfs_core_param,
		       rpc.max_send_buffer_size),
	CONF_ITEM_UI32("MaxRPCRecvBufferSize", 1, 1048576 * 9,
		       NFS_DEFAULT_RECV_BUFFER_SIZE, nfs_core_param,
		       rpc.max_recv_buffer_size),
#ifdef _USE_NFS_RDMA
	CONF_ITEM_UI32("RPC_Max_RDMA_Connections", 1, 4096, 256, nfs_core_param,
		       rpc.max_rdma_connections),
	CONF_ITEM_UI32("MaxRPCRdmaCredits", 1, 4096, 64, nfs_core_param,
		       rpc.rdma_credits),
#endif
	CONF_ITEM_UI32("RPC_Ioq_ThrdMin", 2, 1024 * 128, 2, nfs_core_param,
		       rpc.ioq_thrd_min),
	CONF_ITEM_UI32("RPC_Ioq_ThrdMax", 2, 1024 * 128, 200, nfs_core_param,
		       rpc.ioq_thrd_max),
	CONF_ITEM_UI32("RPC_GSS_Npart", 1, 1021, 13, nfs_core_param,
		       rpc.gss.ctx_hash_partitions),
	CONF_ITEM_UI32("RPC_GSS_Max_Ctx", 1, 1024 * 1024, 16384, nfs_core_param,
		       rpc.gss.max_ctx),
	CONF_ITEM_UI32("RPC_GSS_Max_GC", 1, 1024 * 1024, 200, nfs_core_param,
		       rpc.gss.max_gc),
	CONF_ITEM_BOOL("Tcp_Zerocopy_Enabled", NFS_TCP_ZEROCOPY_ENABLED,
		       nfs_core_param, rpc.tcp_zerocopy_enabled),
	CONF_ITEM_UI32("Tcp_Zerocopy_Min_Bytes", 4096, 1048576 * 9,
		       NFS_TCP_ZEROCOPY_MIN_BYTES, nfs_core_param,
		       rpc.tcp_zerocopy_min_bytes),
	CONF_ITEM_I64("Blocked_Lock_Poller_Interval", 0, 180, 10,
		      nfs_core_param, blocked_lock_poller_interval),
	CONF_ITEM_LIST("NFS_Protocols", DEFAULT_PROTOCOLS, protocols,
		       nfs_core_param, core_options),
	CONF_ITEM_LIST("Protocols", DEFAULT_PROTOCOLS, protocols,
		       nfs_core_param, core_options),
	CONF_ITEM_BOOL("Clustered", true, nfs_core_param, clustered),
#ifdef _USE_NLM
	CONF_ITEM_BOOL("Enable_NLM", true, nfs_core_param, enable_NLM),
	CONF_ITEM_BOOL("Disable_NLM_SHARE", false, nfs_core_param,
		       disable_NLM_SHARE),
	CONF_ITEM_BOOL("NSM_Use_Caller_Name", false, nfs_core_param,
		       nsm_use_caller_name),
#endif
#ifdef _USE_RQUOTA
	CONF_ITEM_BOOL("Enable_RQUOTA", true, nfs_core_param, enable_RQUOTA),
#endif
#ifdef USE_NFSACL3
	CONF_ITEM_BOOL("Enable_NFSACL", false, nfs_core_param, enable_NFSACL),
#endif
	CONF_ITEM_BOOL("Enable_TCP_keepalive", true, nfs_core_param,
		       enable_tcp_keepalive),
	CONF_ITEM_UI32("TCP_KEEPCNT", 0, 255, 0, nfs_core_param, tcp_keepcnt),
	CONF_ITEM_UI32("TCP_KEEPIDLE", 0, 65535, 0, nfs_core_param,
		       tcp_keepidle),
	CONF_ITEM_UI32("TCP_KEEPINTVL", 0, 65535, 0, nfs_core_param,
		       tcp_keepintvl),
	CONF_ITEM_BOOL("Enable_NFS_Stats", true, nfs_core_param,
		       enable_NFSSTATS),
	CONF_ITEM_BOOL("Enable_Fast_Stats", false, nfs_core_param,
		       enable_FASTSTATS),
	CONF_ITEM_BOOL("Enable_FSAL_Stats", false, nfs_core_param,
		       enable_FSALSTATS),
#ifdef _USE_NFS3
	CONF_ITEM_BOOL("Enable_FULLV3_Stats", false, nfs_core_param,
		       enable_FULLV3STATS),
#endif
	CONF_ITEM_BOOL("Enable_FULLV4_Stats", false, nfs_core_param,
		       enable_FULLV4STATS),
	CONF_ITEM_BOOL("Enable_AUTH_Stats", false, nfs_core_param,
		       enable_AUTHSTATS),
	CONF_ITEM_BOOL("Enable_CLNT_AllOps_Stats", false, nfs_core_param,
		       enable_CLNTALLSTATS),
	CONF_ITEM_BOOL("Mem_Stats_Disable", false, nfs_core_param,
		       mem_stats_disable),
	CONF_ITEM_BOOL("Short_File_Handle", false, nfs_core_param,
		       short_file_handle),
	CONF_ITEM_I64("Manage_Gids_Expiration", 0, 7 * 24 * 60 * 60, 30 * 60,
		      nfs_core_param, manage_gids_expiration),
	CONF_ITEM_PATH("Plugins_Dir", 1, MAXPATHLEN, FSAL_MODULE_LOC,
		       nfs_core_param, ganesha_modules_loc),
	CONF_ITEM_UI32("heartbeat_freq", 0, 5000, 1000, nfs_core_param,
		       heartbeat_freq),
	CONF_ITEM_BOOL("fsid_device", false, nfs_core_param, fsid_device),
	CONF_ITEM_BOOL("fsid_override", false, nfs_core_param, fsid_override),
	CONF_ITEM_UI32("resolve_fs_retries", 1, 1000, 10, nfs_core_param,
		       resolve_fs_retries),
	CONF_ITEM_UI32("resolve_fs_delay", 1, 1000, 100, nfs_core_param,
		       resolve_fs_delay),
	CONF_ITEM_BOOL("mount_path_pseudo", false, nfs_core_param,
		       mount_path_pseudo),
	CONF_ITEM_BOOL("Allow_Shared_Export_Root", false, nfs_core_param,
		       allow_shared_export_root),
	CONF_ITEM_LIST("Enable_UDP", UDP_LISTENER_MOUNT | UDP_LISTENER_RQUOTA,
		       udp_listener_type, nfs_core_param, enable_UDP),
	CONF_ITEM_STR("Dbus_Name_Prefix", 1, 255, NULL, nfs_core_param,
		      dbus_name_prefix),
	CONF_ITEM_UI32("Max_Uid_To_Group_Reqs", 0, INT32_MAX, 0, nfs_core_param,
		       max_uid_to_grp_reqs),
	CONF_ITEM_BOOL("Enable_V3fh_Validation_For_V4", false, nfs_core_param,
		       enable_v3_fh_for_v4),
	CONF_ITEM_UI32("Readdir_Res_Size", 4096, FSAL_MAXIOSIZE, 32 * 1024,
		       nfs_core_param, readdir_res_size),
	CONF_ITEM_UI32("Readdir_Max_Count", 32, 1024 * 1024, 1024 * 1024,
		       nfs_core_param, readdir_max_count),
	CONF_ITEM_BOOL("Getattrs_In_Complete_Read", true, nfs_core_param,
		       getattrs_in_complete_read),
	CONF_ITEM_BOOL("Enable_malloc_trim", false, nfs_core_param,
		       malloc_trim),
	CONF_ITEM_UI32("Malloc_trim_MinThreshold", 1, INT32_MAX, 15 * 1024,
		       nfs_core_param, malloc_trim_minthreshold),
#ifdef USE_MONITORING
	CONF_ITEM_BOOL("Enable_Metrics", false, nfs_core_param, enable_metrics),
	CONF_ITEM_IP_ADDR("Monitoring_Addr", "0.0.0.0", nfs_core_param,
			  monitoring_addr),
	CONF_ITEM_UI16("Monitoring_Port", 0, UINT16_MAX, MONITORING_PORT,
		       nfs_core_param, monitoring_port),
	CONF_ITEM_STR("Monitoring_Labels", 0, 4096, NULL, nfs_core_param,
		      monitoring_labels),
	CONF_ITEM_BOOL("Enable_Dynamic_Metrics", true, nfs_core_param,
		       enable_dynamic_metrics),
#endif
	CONF_ITEM_BOOL("enable_rpc_cred_fallback", false, nfs_core_param,
		       enable_rpc_cred_fallback),
	CONF_ITEM_UI32("Unique_Server_Id", 0, UINT32_MAX, 0, nfs_core_param,
		       unique_server_id),
	CONF_ITEM_BOOL("Enable_Connection_Manager", false, nfs_core_param,
		       enable_connection_manager),
	CONF_ITEM_UI32("Connection_Manager_Timeout_sec", 0, UINT32_MAX, 2 * 60,
		       nfs_core_param, connection_manager_timeout_sec),
	CONF_ITEM_BOOL("Allow_Set_Io_Flusher_Fail", false, nfs_core_param,
		       allow_set_io_flusher_fail),
	CONF_ITEM_UI32("Client_Activity_Timeout_Sec", 60, 3600, 900,
		       nfs_core_param, client_activity_timeout_sec),
	CONFIG_EOL
};

struct config_block nfs_core = {
	.dbus_interface_name = "org.ganesha.nfsd.config.core",
	.blk_desc.name = "NFS_Core_Param",
	.blk_desc.type = CONFIG_BLOCK,
	.blk_desc.flags = CONFIG_UNIQUE, /* too risky to have more */
	.blk_desc.u.blk.init = core_param_init,
	.blk_desc.u.blk.params = core_params,
	.blk_desc.u.blk.commit = core_commit,
	.mem_comp = MEM_COMP_CONFIG
};

struct config_block nfs_core_update = {
	.dbus_interface_name = "org.ganesha.nfsd.config.core",
	.blk_desc.name = "NFS_Core_Param",
	.blk_desc.type = CONFIG_BLOCK,
	.blk_desc.flags = CONFIG_UNIQUE, /* too risky to have more */
	.blk_desc.u.blk.init = core_param_init,
	.blk_desc.u.blk.params = core_params,
	.blk_desc.u.blk.commit = core_update,
	.mem_comp = MEM_COMP_CONFIG
};

#ifdef ENABLE_QOS
static struct config_item_list qos_types_supported[] = {
	CONFIG_LIST_TOK("Per_Export", QOS_PER_EXPORT_ENABLED),
	CONFIG_LIST_TOK("Per_Client", QOS_PER_CLIENT_ENABLED),
	CONFIG_LIST_TOK("Per_Export_Per_Client",
			QOS_PEREXPORT_PERCLIENT_ENABLED),
	CONFIG_LIST_EOL
};

static int qos_core_commit(void *node, void *link_mem, void *self_struct,
			   struct config_error_type *err_type)
{
	struct qos_block_config *qos_block_config = self_struct;
	int rc;

	LogDebug(COMPONENT_CONFIG, "QOS_DEFAULT_CONFIG commit");

	PTHREAD_RWLOCK_wrlock(&nfs_core_lock);

	/* Test if we have not enabled qos but enabled cluster qos */
	if (!qos_block_config->enable_qos &&
	    qos_block_config->enable_cluster_qos) {
		LogCrit(COMPONENT_CONFIG,
			"Cannot enable Cluster QOS without QOS enabled");
		err_type->invalid = true;
		/* Not fatal if Ganesha not started with -x option, so disable
		 * cluster qos.
		 */
		qos_block_config->enable_cluster_qos = false;
		rc = 1;
		goto exit;
	}

	/* If we have enabled qos but not explicitly set enable_cluster_qos,
	 * we want to change the default setting to true IF and only IF
	 * Cluster_Members is not empty.
	 *
	 * If cluster qos is explicitly enabled but Cluster_Members is empty we
	 * want to report an error.
	 */
	if (qos_block_config->enable_qos &&
	    (qos_block_config->qos_options_set &
	     QOS_OPTION_ENABLE_CLUSTER_QOS) == 0 &&
	    (!glist_empty(&NFS_pcp.cluster_members) ||
	     !glist_empty(&NFS_pcp.cluster_self))) {
		/* Override default */
		qos_block_config->enable_cluster_qos = true;
	} else if (qos_block_config->enable_cluster_qos &&
		   glist_empty(&NFS_pcp.cluster_members) &&
		   glist_empty(&NFS_pcp.cluster_self)) {
		LogCrit(COMPONENT_CONFIG,
			"Cannot enable Cluster QOS without configuring Cluster_Members list in NFS_CORE_PAREAM");
		err_type->invalid = true;
		/* Not fatal if Ganesha not started with -x option, so disable
		 * cluster qos.
		 */
		qos_block_config->enable_cluster_qos = false;
		rc = 1;
		goto exit;
	}

#ifdef ENABLE_CLUSTER_QOS
	/*
	 * Cluster QoS global structures needs to be initialized
	 * with cluster_members details
	 */
	if (qos_block_config->enable_cluster_qos)
		populate_cqos_hosts();
#endif

	rc = 0;

exit:

	PTHREAD_RWLOCK_unlock(&nfs_core_lock);

	return rc;
}

static struct config_item qos_global_params[] = {
	CONF_ITEM_BOOL("enable_qos", false, qos_block_config, enable_qos),

#if ENABLE_CLUSTER_QOS
	CONF_ITEM_BOOL_SET("enable_cluster_qos", false, qos_block_config,
			   enable_cluster_qos, QOS_OPTION_ENABLE_CLUSTER_QOS,
			   qos_options_set),
	CONF_ITEM_UI32("cqos_msg_interval", CQOS_MIN_MSGTIME, CQOS_MAX_MSGTIME,
		       CQOS_DEF_MSGTIME, qos_block_config, cqos_msg_interval),
#endif
	CONF_ITEM_BOOL("enable_tokens", false, qos_block_config, enable_tokens),
	CONF_ITEM_BOOL("enable_bw_control", false, qos_block_config,
		       enable_bw_control),
	CONF_ITEM_BOOL("enable_iops_control", false, qos_block_config,
		       enable_iops_control),
	CONF_ITEM_BOOL("enable_ds_control", false, qos_block_config,
		       enable_ds_control),

	CONF_ITEM_BOOL("combined_rw_bw_control", false, qos_block_config,
		       combined_rw_bw_control),
	CONF_ITEM_BOOL("combined_rw_token_control", true, qos_block_config,
		       combined_rw_token_control),
	CONF_ITEM_BOOL("combined_rw_iops_control", true, qos_block_config,
		       combined_rw_iops_control),

	CONF_ITEM_TOKEN("qos_type", QOS_PEREXPORT_PERCLIENT_ENABLED,
			qos_types_supported, qos_block_config, qos_type),

	CONF_ITEM_UI64("max_export_combined_bw", QOS_MIN_BW, QOS_MAX_BW,
		       QOS_DEFAULT_EXPORT_BW, qos_block_config,
		       max_export_combined_bw),
	CONF_ITEM_UI64("max_client_combined_bw", QOS_MIN_BW, QOS_MAX_BW,
		       QOS_DEFAULT_CLIENT_BW, qos_block_config,
		       max_client_combined_bw),
	CONF_ITEM_UI64("max_export_write_bw", QOS_MIN_BW, QOS_MAX_BW,
		       QOS_DEFAULT_EXPORT_BW, qos_block_config,
		       max_export_write_bw),
	CONF_ITEM_UI64("max_export_read_bw", QOS_MIN_BW, QOS_MAX_BW,
		       QOS_DEFAULT_EXPORT_BW, qos_block_config,
		       max_export_read_bw),
	CONF_ITEM_UI64("max_client_write_bw", QOS_MIN_BW, QOS_MAX_BW,
		       QOS_DEFAULT_CLIENT_BW, qos_block_config,
		       max_client_write_bw),
	CONF_ITEM_UI64("max_client_read_bw", QOS_MIN_BW, QOS_MAX_BW,
		       QOS_DEFAULT_CLIENT_BW, qos_block_config,
		       max_client_read_bw),

	CONF_ITEM_UI64("max_export_iops", QOS_MIN_IOPS, QOS_MAX_IOPS,
		       QOS_DEFAULT_EXPORT_IOPS, qos_block_config,
		       max_export_combined_iops),
	CONF_ITEM_UI64("max_client_iops", QOS_MIN_IOPS, QOS_MAX_IOPS,
		       QOS_DEFAULT_CLIENT_IOPS, qos_block_config,
		       max_client_combined_iops),
	CONF_ITEM_UI64("max_export_write_iops", QOS_MIN_IOPS, QOS_MAX_IOPS,
		       QOS_DEFAULT_EXPORT_IOPS, qos_block_config,
		       max_export_write_iops),
	CONF_ITEM_UI64("max_export_read_iops", QOS_MIN_IOPS, QOS_MAX_IOPS,
		       QOS_DEFAULT_EXPORT_IOPS, qos_block_config,
		       max_export_read_iops),
	CONF_ITEM_UI64("max_client_write_iops", QOS_MIN_IOPS, QOS_MAX_IOPS,
		       QOS_DEFAULT_CLIENT_IOPS, qos_block_config,
		       max_client_write_iops),
	CONF_ITEM_UI64("max_client_read_iops", QOS_MIN_IOPS, QOS_MAX_IOPS,
		       QOS_DEFAULT_CLIENT_IOPS, qos_block_config,
		       max_client_read_iops),

	CONF_ITEM_UI64("max_export_write_tokens", QOS_MIN_TOKENS,
		       QOS_MAX_TOKENS, QOS_DEFAULT_TOKENS, qos_block_config,
		       max_export_write_tokens),
	CONF_ITEM_UI64("max_export_read_tokens", QOS_MIN_TOKENS, QOS_MAX_TOKENS,
		       QOS_DEFAULT_TOKENS, qos_block_config,
		       max_export_read_tokens),
	CONF_ITEM_UI64("max_client_write_tokens", QOS_MIN_TOKENS,
		       QOS_MAX_TOKENS, QOS_DEFAULT_TOKENS, qos_block_config,
		       max_client_write_tokens),
	CONF_ITEM_UI64("max_client_read_tokens", QOS_MIN_TOKENS, QOS_MAX_TOKENS,
		       QOS_DEFAULT_TOKENS, qos_block_config,
		       max_client_read_tokens),
	CONF_ITEM_UI64("export_write_tokens_renew_time",
		       QOS_MIN_TOKENS_REFRESH_TIME, QOS_MAX_REFRESH_TIME,
		       QOS_DEF_TOKEN_REFRESH_TIME, qos_block_config,
		       export_write_tokens_renew_time),
	CONF_ITEM_UI64("export_read_tokens_renew_time",
		       QOS_MIN_TOKENS_REFRESH_TIME, QOS_MAX_REFRESH_TIME,
		       QOS_DEF_TOKEN_REFRESH_TIME, qos_block_config,
		       export_read_tokens_renew_time),
	CONF_ITEM_UI64("client_write_tokens_renew_time",
		       QOS_MIN_TOKENS_REFRESH_TIME, QOS_MAX_REFRESH_TIME,
		       QOS_DEF_TOKEN_REFRESH_TIME, qos_block_config,
		       client_write_tokens_renew_time),
	CONF_ITEM_UI64("client_read_tokens_renew_time",
		       QOS_MIN_TOKENS_REFRESH_TIME, QOS_MAX_REFRESH_TIME,
		       QOS_DEF_TOKEN_REFRESH_TIME, qos_block_config,
		       client_read_tokens_renew_time),
	CONFIG_EOL
};

struct config_block qos_core = {
	.dbus_interface_name = "org.ganesha.nfsd.config.qos",
	.blk_desc.name = "QOS_DEFAULT_CONFIG",
	.blk_desc.type = CONFIG_BLOCK,
	.blk_desc.flags = CONFIG_UNIQUE, /* too risky to have more */
	.blk_desc.u.blk.init = noop_conf_init,
	.blk_desc.u.blk.params = qos_global_params,
	.blk_desc.u.blk.commit = qos_core_commit,
	.mem_comp = MEM_COMP_CONFIG
};

#endif

/**
 * @brief Kerberos/GSSAPI parameters
 */
#ifdef _HAVE_GSSAPI
static struct config_item krb5_params[] = {
	CONF_ITEM_STR("PrincipalName", 1, MAXPATHLEN, DEFAULT_NFS_PRINCIPAL,
		      nfs_krb5_param, svc.principal),
	CONF_ITEM_PATH("KeytabPath", 1, MAXPATHLEN, DEFAULT_NFS_KEYTAB,
		       nfs_krb5_param, keytab),
	CONF_ITEM_PATH("CCacheDir", 1, MAXPATHLEN, DEFAULT_NFS_CCACHE_DIR,
		       nfs_krb5_param, ccache_dir),
	CONF_ITEM_BOOL("Active_krb5", true, nfs_krb5_param, active_krb5),
	CONFIG_EOL
};

struct config_block krb5_param = {
	.dbus_interface_name = "org.ganesha.nfsd.config.krb5",
	.blk_desc.name = "NFS_KRB5",
	.blk_desc.type = CONFIG_BLOCK,
	.blk_desc.flags = CONFIG_UNIQUE, /* too risky to have more */
	.blk_desc.u.blk.init = noop_conf_init,
	.blk_desc.u.blk.params = krb5_params,
	.blk_desc.u.blk.commit = noop_conf_commit,
	.mem_comp = MEM_COMP_CONFIG
};
#endif

static struct config_item directory_services_params[] = {
	CONF_ITEM_STR("DomainName", 1, MAXPATHLEN, NULL,
		      directory_services_param, domainname),
	CONF_ITEM_BOOL("Idmapping_Active", true, directory_services_param,
		       idmapping_active),
	CONF_ITEM_I64("Idmapped_User_Time_Validity", UNSET_TIME_VALIDITY,
		      INT64_MAX, UNSET_TIME_VALIDITY, directory_services_param,
		      idmapped_user_time_validity),
	CONF_ITEM_I64("Idmapped_Group_Time_Validity", UNSET_TIME_VALIDITY,
		      INT64_MAX, UNSET_TIME_VALIDITY, directory_services_param,
		      idmapped_group_time_validity),
	CONF_ITEM_LIST("Root_Kerberos_Principal",
		       ROOT_KERBEROS_PRINCIPAL_DEFAULT,
		       root_kerberos_principal_options,
		       directory_services_param, root_kerberos_principal),
	CONF_ITEM_UI32("Cache_Users_Max_Count", 0, INT32_MAX, INT32_MAX,
		       directory_services_param, cache_users_max_count),
	CONF_ITEM_UI32("Cache_Groups_Max_Count", 0, INT32_MAX, INT32_MAX,
		       directory_services_param, cache_groups_max_count),
	CONF_ITEM_UI32("Cache_User_Groups_Max_Count", 0, INT32_MAX, INT32_MAX,
		       directory_services_param, cache_user_groups_max_count),
	CONF_ITEM_I64("Negative_Cache_Time_Validity", 0, INT64_MAX, 5 * 60,
		      directory_services_param, negative_cache_time_validity),
	CONF_ITEM_UI32("Negative_Cache_Users_Max_Count", 0, INT32_MAX, 50000,
		       directory_services_param,
		       negative_cache_users_max_count),
	CONF_ITEM_UI32("Negative_Cache_Groups_Max_Count", 0, INT32_MAX, 50000,
		       directory_services_param,
		       negative_cache_groups_max_count),
	CONF_ITEM_I64("Cache_Reaping_Interval", 0, 3650 * 86400, 0,
		      directory_services_param, cache_reaping_interval),
	CONF_ITEM_UI32("Max_Groups_Membership", 0, INT32_MAX, 2000,
		       directory_services_param, max_groups_membership),
	CONF_ITEM_BOOL("Pwutils_Use_Fully_Qualified_Names", false,
		       directory_services_param,
		       pwutils_use_fully_qualified_names),
	CONF_ITEM_TOKEN("Pwnam_Implementation", PWNAM_IMPLEMENTATION__NSSWITCH,
			pwnam_implementation_options, directory_services_param,
			pwnam_implementation),
	CONF_ITEM_UI32("Sssd_Implementation_Timeout", 0, INT32_MAX, 30,
		       directory_services_param, sssd_implementation_timeout),
	CONF_ITEM_BOOL("Sssd_Implementation_Skip_Cache", false,
		       directory_services_param,
		       sssd_implementation_skip_cache),
	CONFIG_EOL
};

struct config_block directory_services_param = {
	.dbus_interface_name = "org.ganesha.nfsd.config.directory_services",
	.blk_desc.name = "DIRECTORY_SERVICES",
	.blk_desc.type = CONFIG_BLOCK,
	.blk_desc.flags = CONFIG_UNIQUE, /* too risky to have more */
	.blk_desc.u.blk.init = noop_conf_init,
	.blk_desc.u.blk.params = directory_services_params,
	.blk_desc.u.blk.commit = noop_conf_commit,
	.mem_comp = MEM_COMP_CONFIG
};

#ifdef USE_NFSIDMAP
#define GETPWNAMDEF false
#else
#define GETPWNAMDEF true
#endif

/**
 * @brief NFSv4 specific parameters
 */

static struct config_item_list minor_versions[] = {
	CONFIG_LIST_TOK("0", NFSV4_MINOR_VERSION_ZERO),
	CONFIG_LIST_TOK("1", NFSV4_MINOR_VERSION_ONE),
	CONFIG_LIST_TOK("2", NFSV4_MINOR_VERSION_TWO), CONFIG_LIST_EOL
};

static struct config_item_list recovery_backend_types[] = {
	CONFIG_LIST_TOK("fs", RECOVERY_BACKEND_FS),
	CONFIG_LIST_TOK("fs_ng", RECOVERY_BACKEND_FS_NG),
	CONFIG_LIST_TOK("rados_kv", RECOVERY_BACKEND_RADOS_KV),
	CONFIG_LIST_TOK("rados_ng", RECOVERY_BACKEND_RADOS_NG),
	CONFIG_LIST_TOK("rados_cluster", RECOVERY_BACKEND_RADOS_CLUSTER),
	CONFIG_LIST_TOK("none", RECOVERY_BACKEND_NONE),
	CONFIG_LIST_EOL
};

static struct config_item version4_params[] = {
	CONF_ITEM_BOOL("Sticky_Grace", false, nfs_version4_parameter,
		       sticky_grace),
	CONF_ITEM_BOOL("Graceless", false, nfs_version4_parameter, graceless),
	CONF_ITEM_UI32("Lease_Lifetime", 1, 180, LEASE_LIFETIME_DEFAULT,
		       nfs_version4_parameter, lease_lifetime),
	CONF_ITEM_UI32("Grace_Period", 0, 270, GRACE_PERIOD_DEFAULT,
		       nfs_version4_parameter, grace_period),
	CONF_ITEM_STR("Server_Scope", 1, MAXNAMLEN, NULL,
		      nfs_version4_parameter, server_scope),
	CONF_ITEM_STR("Server_Owner", 1, MAXNAMLEN, NULL,
		      nfs_version4_parameter, server_owner),
	CONF_ITEM_BOOL("Virtual_Server", false, nfs_version4_parameter,
		       virtual_server),
	CONF_ITEM_BOOL("Ip_Based_Client_Owner_Separation", false,
		       nfs_version4_parameter,
		       ip_based_client_owner_separation),
	CONF_ITEM_STR("DomainName", 1, MAXPATHLEN, DOMAINNAME_DEFAULT,
		      nfs_version4_parameter, domainname),
	CONF_ITEM_PATH("IdmapConf", 1, MAXPATHLEN, IDMAPCONF_DEFAULT,
		       nfs_version4_parameter, idmapconf),
	CONF_ITEM_BOOL("UseGetpwnam", GETPWNAMDEF, nfs_version4_parameter,
		       use_getpwnam),
	CONF_ITEM_BOOL("Allow_Numeric_Owners", true, nfs_version4_parameter,
		       allow_numeric_owners),
	CONF_ITEM_BOOL("Only_Numeric_Owners", false, nfs_version4_parameter,
		       only_numeric_owners),
#ifdef USE_MACOS_QUIRKS
	/* @todo Remove with the last macOS quirk. */
	CONF_ITEM_BOOL("macOS_quirks_only_for_macOS_clients", true,
		       nfs_version4_parameter,
		       macos_quirks_only_for_macos_clients),
	/* @todo Remove once macOS is fixed. */
	CONF_ITEM_BOOL("macOS_quirk_pad_handles", false, nfs_version4_parameter,
		       macos_quirk_pad_handles),
	/* @todo Remove once macOS is fixed. */
	CONF_ITEM_BOOL("macOS_quirk_rebind_backchannel", false,
		       nfs_version4_parameter, macos_quirk_rebind_backchannel),
	/* @todo Remove once macOS is fixed. */
	CONF_ITEM_BOOL("macOS_quirk_late_reclaim", false,
		       nfs_version4_parameter, macos_quirk_late_reclaim),
	/* @todo Remove once macOS is fixed. */
	CONF_ITEM_BOOL("macOS_quirk_free_anonymous_stateid", false,
		       nfs_version4_parameter,
		       macos_quirk_free_anonymous_stateid),
#endif
	CONF_ITEM_BOOL("Delegations", false, nfs_version4_parameter,
		       allow_delegations),
	CONF_ITEM_BOOL("Allow_Write_Lock_On_Read_Open", false,
		       nfs_version4_parameter, allow_write_lock_on_read_open),
	CONF_ITEM_UI32("Deleg_Recall_Retry_Delay", 0, 10,
		       DELEG_RECALL_RETRY_DELAY_DEFAULT, nfs_version4_parameter,
		       deleg_recall_retry_delay),
	CONF_ITEM_BOOL("Preserve_Unlinked", false, nfs_version4_parameter,
		       preserve_unlinked),
	CONF_ITEM_BOOL("PNFS_MDS", false, nfs_version4_parameter, pnfs_mds),
	CONF_ITEM_BOOL("PNFS_DS", false, nfs_version4_parameter, pnfs_ds),
	CONF_ITEM_TOKEN("RecoveryBackend", RECOVERY_BACKEND_DEFAULT,
			recovery_backend_types, nfs_version4_parameter,
			recovery_backend),
	CONF_ITEM_BOOL("RecoveryBackendIPBased", false, nfs_version4_parameter,
		       recovery_backend_ipbased),
	CONF_ITEM_BOOL("RecoverySkipIp", false, nfs_version4_parameter,
		       recovery_skip_ip),
	CONF_ITEM_PATH("RecoveryRoot", 1, MAXPATHLEN, NFS_V4_RECOV_ROOT,
		       nfs_version4_parameter, recov_root),
	CONF_ITEM_PATH("RecoveryDir", 1, MAXNAMLEN, NFS_V4_RECOV_DIR,
		       nfs_version4_parameter, recov_dir),
	CONF_ITEM_PATH("RecoveryOldDir", 1, MAXNAMLEN, NFS_V4_OLD_DIR,
		       nfs_version4_parameter, recov_old_dir),
	CONF_ITEM_LIST("minor_versions", NFSV4_MINOR_VERSION_ALL,
		       minor_versions, nfs_version4_parameter, minor_versions),
	CONF_ITEM_UI32("slot_table_size", 1, 1024, NFS41_NB_SLOTS_DEF,
		       nfs_version4_parameter, nb_slots),
	CONF_ITEM_BOOL("Enforce_UTF8_Validation", false, nfs_version4_parameter,
		       enforce_utf8_vld),
	CONF_ITEM_UI32("Max_Client_Ids", 0, UINT32_MAX, 0,
		       nfs_version4_parameter, max_client_ids),
	CONF_ITEM_UI32("Max_Open_States_Per_Client", 0, UINT32_MAX, 0,
		       nfs_version4_parameter, max_open_states_per_client),
	CONF_ITEM_UI32("Expired_Client_Threshold", 0, 256, 16,
		       nfs_version4_parameter, expired_client_threshold),
	CONF_ITEM_UI32("Max_Open_Files_For_Expired_Client", 0, UINT32_MAX, 4000,
		       nfs_version4_parameter,
		       max_open_files_for_expired_client),
	CONF_ITEM_UI64("Max_Alive_Time_For_Expired_Client", 0, UINT64_MAX,
		       86400, nfs_version4_parameter,
		       max_alive_time_for_expired_client),
	CONF_ITEM_BOOL("Blocking_Locks", true, nfs_version4_parameter,
		       allow_blocking_locks),
	CONF_ITEM_BOOL("Copy_Offload", true, nfs_version4_parameter,
		       allow_copy_offload),
	CONF_ITEM_BOOL("Short_Copy", false, nfs_version4_parameter, short_copy),
	CONF_ITEM_UI64("Copy_Offload_Chunk_Size", 1ULL * 1024 * 1024,
		       UINT64_MAX, 64ULL * 1024 * 1024, nfs_version4_parameter,
		       copy_offload_chunk_size),
	CONF_ITEM_UI32("Max_Copy_Workers", 1, 256, 8, nfs_version4_parameter,
		       max_copy_workers),
	CONFIG_EOL
};

struct config_block version4_param = {
	.dbus_interface_name = "org.ganesha.nfsd.config.nfsv4",
	.blk_desc.name = "NFSv4",
	.blk_desc.type = CONFIG_BLOCK,
	.blk_desc.flags = CONFIG_UNIQUE, /* too risky to have more */
	.blk_desc.u.blk.init = noop_conf_init,
	.blk_desc.u.blk.params = version4_params,
	.blk_desc.u.blk.commit = noop_conf_commit,
	.mem_comp = MEM_COMP_CONFIG
};

#ifdef USE_TLS
/**
 * @brief Validate TLS configuratione
 */
static int tls_config_commit(void *node, void *link_mem, void *self_struct,
			     struct config_error_type *err_type)
{
	/* Validate TLS configuration parameters */
	if (tls_config.enabled) {
		/* Validate required TLS files are specified */
		if (!tls_config.cert_file) {
			LogCrit(COMPONENT_CONFIG,
				"TLS_Cert_File required when TLS is enabled");
			err_type->invalid = true;
			return 1;
		}

		if (!tls_config.key_file) {
			LogCrit(COMPONENT_CONFIG,
				"TLS_Key_File required when TLS is enabled");
			err_type->invalid = true;
			return 1;
		}

		if (!tls_config.ca_file) {
			LogCrit(COMPONENT_CONFIG,
				"TLS_CA_File required when TLS is enabled");
			err_type->invalid = true;
			return 1;
		}
	} else {
		LogInfo(COMPONENT_CONFIG, "TLS disabled");
	}

	return 0;
}

struct config_item tls_config_items[] = {
	CONF_ITEM_BOOL("Enable_TLS", false, tls_config, enabled),
	CONF_ITEM_PATH("TLS_CA_File", 1, MAXPATHLEN, TLS_CA_FILE, tls_config,
		       ca_file),
	CONF_ITEM_PATH("TLS_Cert_File", 1, MAXPATHLEN, TLS_CERT_FILE,
		       tls_config, cert_file),
	CONF_ITEM_PATH("TLS_Key_File", 1, MAXPATHLEN, TLS_KEY_FILE, tls_config,
		       key_file),
	CONF_ITEM_STR("TLS_Ciphers", 1, MAXPATHLEN, NULL, tls_config, ciphers),
	CONF_ITEM_STR("TLS_Min_Version", 1, MAXPATHLEN, "TLSv1.3", tls_config,
		      min_version),
	CONF_ITEM_UI32("TLS_Session_Timeout", 1, 86400, 300, tls_config,
		       session_timeout),
	CONF_ITEM_BOOL("Enable_KTLS", false, tls_config, ktls),
	CONF_ITEM_BOOL("Enable_debug", false, tls_config, debug),
	CONFIG_EOL
};

struct config_block tls_core = {
	.blk_desc.name = "TLS_CONFIG",
	.blk_desc.type = CONFIG_BLOCK,
	.blk_desc.flags = CONFIG_UNIQUE, /* too risky to have more */
	.blk_desc.u.blk.init = noop_conf_init,
	.blk_desc.u.blk.params = tls_config_items,
	.blk_desc.u.blk.commit = tls_config_commit,
	.mem_comp = MEM_COMP_CONFIG
};
#endif

#ifdef USE_GRPC
static struct config_item_list grpc_cred_types[] = {
	CONFIG_LIST_TOK("local", GRPC_CRED_LOCAL),
	CONFIG_LIST_TOK("ssl", GRPC_CRED_SSL), CONFIG_LIST_EOL
};

/**
 * @brief Validate the GRPC block
 *
 * gRPC local credentials only accept connections to 127.0.0.1 or ::1. With
 * Grpc_Credentials = local, listen there instead of on the default wildcard
 * Grpc_Addr, and reject any other Grpc_Addr.
 */
static int grpc_conf_commit(void *node, void *link_mem, void *self_struct,
			    struct config_error_type *err_type)
{
	struct grpc_parameter *params = self_struct;
	sockaddr_t *addr = &params->grpc_addr;
	char ipstring[SOCK_NAME_MAX] = "\0";
	struct display_buffer dspbuf = { sizeof(ipstring), ipstring, ipstring };

	if (params->grpc_cred_type != GRPC_CRED_LOCAL ||
	    is_loopback(addr, /*strict=*/true))
		return 0;

	if (is_inaddrany(addr)) {
		struct sockaddr_in *sin = (struct sockaddr_in *)addr;
		struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)addr;

		if (addr->ss_family == AF_INET6)
			sin6->sin6_addr = in6addr_loopback;
		else
			sin->sin_addr.s_addr = htonl(INADDR_LOOPBACK);

		display_sockip(&dspbuf, addr);
		LogInfo(COMPONENT_CONFIG,
			"Grpc_Credentials = local, listening on %s instead of the wildcard address",
			ipstring);
		return 0;
	}

	display_sockip(&dspbuf, addr);
	LogCrit(COMPONENT_CONFIG,
		"Grpc_Credentials = local requires Grpc_Addr 127.0.0.1 or ::1, got %s",
		ipstring);
	err_type->invalid = true;
	return 1;
}

static struct config_item grpc_params[] = {

	CONF_ITEM_BOOL("Grpc_Enable", GRPC_ENABLE, grpc_parameter, grpc_enable),
	CONF_ITEM_TOKEN("Grpc_Credentials", GRPC_CRED_TYPE_DEFAULT,
			grpc_cred_types, grpc_parameter, grpc_cred_type),
	CONF_ITEM_IP_ADDR("Grpc_Addr", "0.0.0.0", grpc_parameter, grpc_addr),
	CONF_ITEM_UI16("Grpc_Port", 0, UINT16_MAX, GRPC_PORT, grpc_parameter,
		       grpc_port),
	CONF_ITEM_PATH("Grpc_Server_Certificate", 1, MAXPATHLEN,
		       GRPC_SERVER_CERTIFICATE, grpc_parameter,
		       grpc_server_cert),
	CONF_ITEM_PATH("Grpc_Server_Key", 1, MAXPATHLEN, GRPC_SERVER_KEY,
		       grpc_parameter, grpc_server_key),
	CONF_ITEM_PATH("Grpc_Client_Certificate", 1, MAXPATHLEN,
		       GRPC_CLIENT_CERTIFICATE, grpc_parameter,
		       grpc_client_cert),
	CONF_ITEM_PATH("Grpc_Client_Key", 1, MAXPATHLEN, GRPC_CLIENT_KEY,
		       grpc_parameter, grpc_client_key),
	CONF_ITEM_PATH("Grpc_Ca_Certificate", 1, MAXPATHLEN,
		       GRPC_CA_CERTIFICATE, grpc_parameter, grpc_ca_cert),
	CONFIG_EOL
};

struct config_block grpc_param = {
	.dbus_interface_name = "org.ganesha.nfsd.config.grpc",
	.blk_desc.name = "GRPC",
	.blk_desc.type = CONFIG_BLOCK,
	.blk_desc.flags = CONFIG_UNIQUE, /* too risky to have more */
	.blk_desc.u.blk.init = noop_conf_init,
	.blk_desc.u.blk.params = grpc_params,
	.blk_desc.u.blk.commit = grpc_conf_commit,
	.mem_comp = MEM_COMP_CONFIG
};
#endif
