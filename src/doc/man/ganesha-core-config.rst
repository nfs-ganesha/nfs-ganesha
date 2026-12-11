.. SPDX-License-Identifier: LGPL-3.0-or-later

===================================================================
ganesha-core-config -- NFS Ganesha Core Configuration File
===================================================================

.. program:: ganesha-core-config


SYNOPSIS
==========================================================

| /etc/ganesha/ganesha.conf

DESCRIPTION
==========================================================

NFS-Ganesha reads the configuration data from:
| /etc/ganesha/ganesha.conf

This file lists NFS related core config options.

NFS_CORE_PARAM {}
--------------------------------------------------------------------------------
Core parameters:

HAProxy_Hosts (host list, empty)
    This is the list of hosts that can serve as HAProxy load balancers/proxies
    that will use the HAProxy protocol to indicate to Ganesha the actual end
    client IP address. This parameter may be repeated to extend the list.

    Host list entries can take on one of the following forms:

        \*          Match any host
        @name       Netgroup name
        x.x.x.x/y   IPv4 network address, IPv6 addresses are also allowed
                    but the format is too complex to show here
        wildcarded  If the string contains at least one ? or *
                    character (and is not simply "*"), the string is
                    used to pattern match host names. Note that [] may
                    also be used, but the pattern MUST have at least one
                    ? or *
        hostname    Match a single host (match is by IP address, all
                    addresses returned by getaddrinfo will match, the
                    getaddrinfo call is made at config parsing time)
        IP address  Match a single host

    This parameter may be updated dynamically with a SIGHUP.

Cluster_Members (address list, empty)
    This is the list of IP addresses representing the nodes in a Ganesha
    cluster. Only individual IPv4 or IPv6 addresses are allowed.

    It may also be updated dynamically via the D-Bus methods SetClusterMembers /
    ShowClusterMembers on org.ganesha.nfsd.admin, or the gRPC ClusterMembers
    service. Runtime D-Bus/gRPC updates do not rewrite the config file.

NFS_Port (uint16, range 0 to UINT16_MAX, default 2049)
    Port number used by NFS Protocol.

MNT_Port (uint16, range 0 to UINT16_MAX, default 0)
    Port number used by MNT Protocol.

NLM_Port (uint16, range 0 to UINT16_MAX, default 0)
    Port number used by NLM Protocol.

NSM_Port (uint16, range 0 to UINT16_MAX, default 0)
    Port number used by NSM Protocol.

Rquota_Port (uint16, range 0 to UINT16_MAX, default 875)
    Port number used by Rquota Protocol.

NFS_RDMA_Port (uint16, range 0 to UINT16_MAX, default 20049)
    Port number used by NFS Over RDMA Protocol.

NFS_RDMA_Protocol_Versions(enum list, default [4.0])
    Possible values:
        (NONE, 3, v3, NFS3, NFSv3, 4.0, v4.0, NFS4.0, NFSv4.0, 4.1,
        v4.1, NFS4.1, NFSv4.1, 4.2, v4.2, NFS4.2, NFSv4.2, ALL)
    Supported NFS Version for NFS Over RDMA. By default, NFSv3,
    NFSv4.0, NFSv4.1 & NFSv4.2 are enabled.

Monitoring_Addr(IPv4 or IPv6 addr, default 0.0.0.0)
    The address to which to bind for listening the monitoring port. If not
    specified, then makes use of Bind_Addr config value.

Monitoring_Port (uint16, range 0 to UINT16_MAX, default 9587)
    Port number used to export monitoring metrics.

Monitoring_Labels (string, default empty)
    Optional labels attached to every metric sample exposed by the monitoring
    endpoint. Use a quoted, comma-separated list such as
    ``"site=edge,role=storage"``. Label names follow the Prometheus ASCII
    name syntax. The ``__`` prefix and the names ``le`` and ``quantile`` are
    reserved. Existing sample labels take precedence. An invalid list,
    including duplicate names, is ignored and logged at startup.

Enable_Dynamic_Metrics (bool, default true)
    Whether to create metrics labels on the fly based on client-ip,
    export name, etc. Provides more debugging information, but significantly
    reduces performance. Enabled by default for backward compatibility.

Enable_Metrics (bool, default false)
    Controls whether metrics collection is enabled, even when the
    USE_MONITORING macro is defined. This option provides additional
    flexibility to enable or disable the monitoring module based on
    configuration, regardless of the compile-time macro setting.

Bind_addr(IPv4 or IPv6 addr, default 0.0.0.0)
    The address to which to bind for our listening port.

Interface_Name(string, default NULL)
    If present, binds all TCP sockets to the specified interface. If not
    present, has no effect. On systems with mutliple NICs, this option
    will ensure all TCP traffic goes through a specified interface.

NFS_Program(uint32, range 1 to INT32_MAX, default 100003)
    RPC program number for NFS.

MNT_Program(uint32, range 1 to INT32_MAX, default 100005)
    RPC program number for MNT.

NLM_Program(uint32, range 1 to INT32_MAX, default 100021)
    RPC program number for NLM.

Drop_IO_Errors(bool, default false)
    For NFSv3, whether to drop rather than reply to requests yielding I/O
    errors. It results in client retry.

Drop_Inval_Errors(bool, default false)
    For NFSv3, whether to drop rather than reply to requests yielding invalid
    argument errors.  False by default and settable with Drop_Inval_Errors.

Drop_Delay_Errors(bool, default false)
    For NFSv3, whether to drop rather than reply to requests yielding delay
    errors.  False by default and settable with Drop_Delay_Errors.

Plugins_Dir(path, default "/usr/lib64/ganesha")
    Path to the directory containing server specific modules

Enable_NFS_Stats(bool, default true)
    Whether to collect performance statistics. By default the performance
    counting is enabled. Enable_NFS_Stats can be enabled or disabled
    dynamically via ganesha_stats.

Enable_Fast_Stats(bool, default false)
    Whether to use fast stats. If enabled this will skip statistics counters
    collection for per client and per export.

Enable_FSAL_Stats(bool, default false)
    Whether to count and collect FSAL specific performance statistics.
    Enable_FSAL_Stats can be enabled or disabled dynamically via ganesha_stats

Enable_FULLV3_Stats(bool, default false)
    Whether to count and collect "detailed statistics" for NFSv3.
    Enable_FULLV3_Stats can be enabled or disabled dynamically via
    ganesha_stats.

Enable_FULLV4_Stats(bool, default false)
    Whether to count and collect "detailed statistics" for NFSv4.
    Enable_FULLV4_Stats can be enabled or disabled dynamically via
    ganesha_stats.

Enable_CLNT_AllOps_Stats(bool, default false)
    Whether to count and collect statistics for all NFS operations requested
    by NFS clients. Enable_CLNT_AllOps_Stats can be enabled or disabled
    dynamically via ganesha_stats.

Mem_Stats_Disable(bool, default false)
    Whether to collect per-component memory allocation statistics. When true,
    capture is disabled and ``ganesha_stats mem_stats show`` reports zero for
    every counter. Use ``ganesha_stats mem_stats status`` to see whether
    capture is active or inactive. Unlike most stat toggles in this section,
    this option is read at daemon startup only; changing it requires a restart
    (it is not applied on SIGHUP config reload).

Short_File_Handle(bool, default false)
    Whether to use short NFS file handle to accommodate VMware NFS client.
    Enable this if you have a VMware NFSv3 client. VMware NFSv3 client has a max
    limit of 56 byte file handles.

Manage_Gids_Expiration(int64, range 0 to 7*24*60*60, default 30*60)
    How long the server will trust information it got by calling getgroups()
    when "Manage_Gids = TRUE" is used in a export entry.

heartbeat_freq(uint32, range 0 to 5000 default 1000)
    Frequency of dbus health heartbeat in ms.

Enable_NLM(bool, default true)
    Whether to support the Network Lock Manager protocol.

Disable_NLM_SHARE(bool, default false)
    This option allows disabling support for the NLM4PROC_SHARE and
    NLM4PROC_UNSHARE RPC procedures that implement share reservations for
    NFSv3 via NLM. With this set to true, these procedures will fail.

Blocked_Lock_Poller_Interval(int64, range 0 to 180, default 10)
    Polling interval for blocked lock polling thread

Protocols(enum list, default [3,4])
    Possible values:
        3, 4, NFS3, NFS4, V3, V4, NFSv3, NFSv4
    Support for NFS Over RDMA: [3 or 4 or 3,4], nfsrdma, rpcrdma

    The protocols that Ganesha will listen for.  This is a hard limit, as this
    list determines which sockets are opened.  This list can be restricted per
    export, but cannot be expanded.

NSM_Use_Caller_Name(bool, default false)
    Whether to use the supplied name rather than the IP address in NSM
    operations.

Clustered(bool, default true)
    Whether this Ganesha is part of a cluster of Ganeshas. Its vendor specific
    option.

fsid_device(bool, default false)
    Whether to use device major/minor for fsid.

fsid_override(bool, default false)
    Whether to use the Filesytem_id specified in an export definition
    to override the filesystem ID provided by the underlying
    filesystem.  This enables the ability to export multiple directories from
    the same underlying filesystem.

resolve_fs_retries(uint32_t, range 1 to 1000, default 10)
    How many times to attempt stat while resolving POSIX filesystems for
    exports.

resolve_fs_delay(uint32_t, range 1 to 1000, default 100)
    How long to delay between stat attempts while resolving POSIX filesystems
    for exports.

mount_path_pseudo(bool, default false)
    Whether to use Pseudo (true) or Path (false) for NFS v3 mounts.

    This option defaults to false for backward compatibility, however, for
    new setups, it's strongly recommended to be set true since it then means
    the same server path for the mount is used for both v3 and v4.x.

    Note that as an export related option, it seems very desirable to be
    able to change this on config reload, unfortunately, at the moment it
    is NOT changeable on config reload. A restart is necessary to change this.

Allow_Shared_Export_Root(bool, default false)
    Whether exports with different Path values may resolve to the same
    root directory (for example, two paths that are bind mounts of the same
    directory). Such exports share the same cache entries, so client
    operations may be applied to the wrong export.

    By default such an export is rejected: it is not created at startup and
    add export, update export and config reload fail for it. Setting this
    option to true allows such exports, as older releases did, and only
    logs an informational message. It is intended as a temporary measure
    while fixing the export configuration.

    Exports with the same Path (for example, exported more than once with
    different Pseudo or Tag) are always allowed.

    This option is NOT changeable on config reload. A restart is necessary
    to change this.

Dbus_Name_Prefix
    DBus name prefix. Required if one wants to run multiple ganesha instances on
    single host. The prefix should be different for every ganesha instance. If
    this is set, the dbus name will be <prefix>.org.ganesha.nfsd

Enable_UDP(list, valid values [False, True, Mount, NLM, RQuota], default Mount,RQuota)
    Enable UDP listeners and portmapper registration. True enables all services.
    False disables all UDP listeners. Otherwise, enable only the specified service(s).
    Multiple values may be combined, e.g., Mount, RQuota.

Max_Uid_To_Group_Reqs(uint32, range 0 to INT32_MAX, default 0)
    Maximum number of concurrent uid2grp requests that can be made by ganesha.
    In environments with a slow Directory Service Provider, where users are
    part of large number of groups, and Manage_Gids is set to True, uid2grp
    queries made by ganesha can fail if a large number of them are made in
    parallel. This option throttles the number of concurrent uid2grp queries
    that ganesha makes.

Enable_V3fh_Validation_For_V4(bool, default false)
    Set true to enforce when v3 file handle used for v4

Readdir_Res_Size(uint32, range 4096 to 64*1024*1024, default 32*1024)
    Response size of readdir request.
    Suggested values are 4096,8192,16384 and 32768. Recommended 16384(16K) if
    readdir(ls command) operation performed on directory which has more files.

Readdir_Max_Count(uint32, range 32 to 1024*1024, default 1024*1024)
    Maximum number of directory entries returned for a readdir request.
    Suggested values are 4096,8192,16384 and 32768. Recommended 16384(16K) if
    readdir(ls command) operation performed on directory which has more files.

Getattrs_In_Complete_Read(bool, default true)
    Whether to call extra getattrs after read, in order to check file size and
    validate the EOF flag correctness. Needed for ESXi client compatibility
    when FSAL's don't set it correctly.

Enable_malloc_trim(bool, default false)
    Set true to enable dynamic malloc_trim support.

Malloc_trim_MinThreshold(uint32, range 1 to INT32_MAX, default 15*1024)
    Minimum threshold value to call malloc_trim. The malloc_trim will be called
    once memory allocation exceeds minimum value. Size in MB's.
    Note, this setting has no effect when Enable_malloc_trim is set to false.

enable_rpc_cred_fallback(bool,  default false)
    if  Manage_Gids=True and group resolution fails,
    then use gid data from rpc request.

Enable_Connection_Manager(bool, default false)
    When enabled, a client (from the same source IP address), is allowed to
    be connected to a single Ganesha server at a specific point in time.
    See details in connection_manager.h

Connection_Manager_Timeout_sec(uint32, range 0 to UINT32_MAX, default 2*60)
    Timeout for waiting until client is fully disconnected from other Ganesha
    servers.

Client_Activity_Timeout_Sec(uint32, range 60 to 3600, default 900)
    Timeout (in seconds) for considering a client as connected based on recent
    activity. Clients are considered connected if they have had any NFS
    operation within this timeout period when refcount is zero (no active
    operations or NFSv4 state). This helps distinguish active NFSv3 clients
    from truly disconnected ones.

Unique_Server_Id(uint32, range 0 to UINT32_MAX, default 0)
   Unique value to the ganesha node, to diffrintiate it for the rest of the
   node. will be used as prefix for the Client id, to make sure it is
   unique between ganesha nodes and file write verifier.
   if 0 is supplied server boot epoch time in seconds will be used

Allow_Set_Io_Flusher_Fail(bool, default false)
  In linux, we need to set PR_SET_IO_FLUSHER to avoid a potential
  deadlock when mounting ganesha locally in a system that nears out
  memory. This is not possible due to lacking permissions in some
  environments (specifically unprivileged containers). If you are
  running in an unprivileged environment and you are sure your use
  case doesn't require setting PR_SET_IO_FLUSHER, you can enable this
  option and Ganesha will not fail on startup if it can't set it.
  For more info, see:
  https://git.kernel.org/torvalds/p/8d19f1c8e1937baf74e1962aae9f90fa3aeab463

Unmonitor_On_Shutdown(bool, default true)
  If true, Ganesha will unmonitor NLM clients on shutdown. This is the
  historic default. Setting this false will prevent Ganesha from removing
  monitoring of NLM clients on shutdown, allowing for the possibility of
  sending SM_NOTIFY on restart (if internal statd is used, Ganesha will send
  SM_NOTIFY on restart for any NLM clients still monitored).

Internal_statd(bool, default false)
  If false, use external rpc.statd. If true, provide NSM protocol internally
  on NSM_Port.

Parameters controlling TCP DRC behavior:
----------------------------------------

DRC_Disabled(bool, default false)
    Whether to disable the DRC entirely.

DRC_Recycle_Hiwat(uint32, range 1 to 1000000, default 1024)
    High water mark for number of DRCs in recycle queue.

TCP_Npart(uint32, range 1 to 20, default 1)
    Number of partitions in the tree for the TCP DRC.

DRC_TCP_Size(uint32, range 1 to 32767, default 1024)
    Maximum number of requests in a transport's DRC.

DRC_TCP_Cachesz(uint32, range 1 to 255, default 127)
    Number of entries in the O(1) front-end cache to a TCP Duplicate Request
    Cache.

DRC_TCP_Hiwat(uint32, range 1 to 256, default 64)
    High water mark for a TCP connection's DRC at which to start retiring
    entries if we can.

DRC_TCP_Recycle_Npart(uint32, range 1 to 20, default 7)
    Number of partitions in the recycle tree that holds per-connection DRCs so
    they can be used on reconnection (or recycled.)

DRC_TCP_Recycle_Expire_S(uint32, range 0 to 60*60, default 600)
    How long to wait (in seconds) before freeing the DRC of a disconnected
    client.

DRC_TCP_Checksum(bool, default true)
    Whether to use a checksum to match requests as well as the XID


Parameters controlling UDP DRC behavior:
----------------------------------------

DRC_UDP_Npart(uint32, range 1 to 100, default 7)
    Number of partitions in the tree for the UDP DRC.

DRC_UDP_Size(uint32, range 512, to 32768, default 32768)
    Maximum number of requests in the UDP DRC.

DRC_UDP_Cachesz(uint32, range 1 to 2047, default 599)
    Number of entries in the O(1) front-end cache to the UDP Duplicate Request
    Cache.

DRC_UDP_Hiwat(uint32, range 1 to 32768, default 16384)
    High water mark for the UDP DRC at which to start retiring entries if we can

DRC_UDP_Checksum(bool, default true)
    Whether to use a checksum to match requests as well as the XID.


Parameters affecting the relation with TIRPC:
--------------------------------------------------------------------------------

RPC_Max_Connections(uint32, range 1 to 1000000, default 1024)
    Maximum number of connections for TIRPC.
    This parameter may be updated dynamically with a SIGHUP.

RPC_Idle_Timeout_S(uint32, range 0 to 60*60, default 300)
    Idle timeout (seconds). Default to 300 seconds.
    This parameter may be updated dynamically with a SIGHUP.

MaxRPCSendBufferSize(uint32, range 1 to 1048576*9, default 1048576)
    Size of RPC send buffer.

MaxRPCRecvBufferSize(uint32, range 1 to 1048576*9, default 1048576)
    Size of RPC receive buffer.

RPC_Max_RDMA_Connections(uint32, range 1 to 4096, default 256)
    Maximum number of RDMA connections for TIRPC. Limiting the number of RDMA
    connections to 256 by default to avoid memory exhaustion. The default
    leaves headroom for IP failover in clustered setups, e.g. 32 connections
    per node across 8 cluster nodes or 64 connections per node across 4 cluster nodes.
    This parameter may be updated dynamically with a SIGHUP.

MaxRPCRdmaCredits(uint32, range 1 to 4096, default 64)
    Max credits of RDMA channel, representing the max number of outstanding
    NFS operations on the channel.

RPC_Ioq_ThrdMax(uint32, range 1 to 1024*128 default 200)
    TIRPC ioq maximum simultaneous io threads
    This parameter may be updated dynamically with a SIGHUP.

RPC_Ioq_ThrdMin(uint32, range 2 to 1024*128 default 2)
    TIRPC ioq minimum simultaneous io threads
    This parameter may be updated dynamically with a SIGHUP.

RPC_GSS_Npart(uint32, range 1 to 1021, default 13)
    Partitions in GSS ctx cache table

RPC_GSS_Max_Ctx(uint32, range 1 to 1048576, default 16384)
    This parameter may be updated dynamically with a SIGHUP.
    Max GSS contexts in cache. Default 16k

RPC_GSS_Max_Gc(uint32, range 1 to 1048576, default 200)
    Max entries to expire in one idle check
    This parameter may be updated dynamically with a SIGHUP.

Tcp_Zerocopy_Enabled(bool, default true)
    Enable or disable TCP MSG_ZEROCOPY support for Tx only (Linux only).
    When enabled, zero-copy send is used for large buffers to avoid
    user-to-kernel data copies. Requires Linux kernel with MSG_ZEROCOPY support.

Tcp_Zerocopy_Min_Bytes(uint32, range 4096 to 1048576*9, default 32768)
    Minimum send size threshold for TCP MSG_ZEROCOPY usage (Linux only).
    Zero-copy is only used when the send size meets or exceeds this value.
    Below this threshold, normal copy-based sending is used to avoid the
    overhead of page-pinning and errqueue notification which costs more than
    the avoided memcpy. The value is rounded up to the next page-aligned size
    at startup if it is not already page-aligned.
    This parameter may be updated dynamically with a SIGHUP.


Parameters for TCP:
--------------------------------------------------------------------------------

Enable_TCP_keepalive(bool, default true)
    Whether tcp sockets should use SO_KEEPALIVE

TCP_KEEPCNT(UINT32, range 0 to 255, default 0 -> use system defaults)
    Maximum number of TCP probes before dropping the connection

TCP_KEEPIDLE(UINT32, range 0 to 65535, default 0 -> use system defaults)
    Idle time before TCP starts to send keepalive probes

TCP_KEEPINTVL(INT32, range 0 to 65535, default 0 -> use system defaults)
    Time between each keepalive probe


NFS_IP_NAME {}
--------------------------------------------------------------------------------

Index_Size(uint32, range 1 to 51, default 17)
    Configuration for hash table for NFS Name/IP map.

Expiration_Time(uint32, range 1 to 60*60*24, default 3600)
    Expiration time for ip-name mappings.


NFS_KRB5 {}
--------------------------------------------------------------------------------

**PrincipalName(string, default "nfs")**

KeytabPath(path, default "")
    Kerberos keytab.

CCacheDir(path, default "/var/run/ganesha")
    The ganesha credential cache.

Active_krb5(bool, default false)
    Whether to activate Kerberos 5. Defaults to true (if Kerberos support is
    compiled in)


TAILSCALE {}
--------------------------------------------------------------------------------

Only when Ganesha is built with USE_TAILSCALE_IDENTITY. Gives every call from
a tailnet peer the uid, gid and groups that an identity map assigns to who
owns the peer's node (or to its tags), as a kernel-mode tailscaled on the same
host reports it, whatever credentials the client sent. AUTH_SYS then needs no
trust in the client, as with Kerberos, but with the tailnet as the
authenticator.

With Tailscale identity on, Ganesha serves only the tailnet. Interface_Name in
NFS_CORE_PARAM must be set to the tailscale interface (usually tailscale0), or
Ganesha does not start: that binds its TCP listeners to the interface, so a
connection's address is that of the node at the other end, which WireGuard
vouches for. Before identifying its first peer, Ganesha checks that the
interface carries one of the addresses tailscaled gives this node, and refuses
every call until it does. Every call from anything but a tailnet peer is
refused with AUTH_TOOWEAK, whatever its credentials, and so are calls over UDP,
whose sender cannot be checked, and to programs other than NFS (MOUNT, NLM and
RQUOTA, so NFSv3 cannot be used). Connections through HAProxy are closed, since
tailscaled can vouch only for the address a connection comes from. NULL calls
are always answered.

When a TCP connection is accepted, tailscaled's LocalAPI is asked whois about
the peer's address, away from the worker threads; calls that come before it
answers wait for it. The answer holds for the life of the connection. Calls
from a peer whose identity is not in the map are refused with AUTH_TOOWEAK. If
tailscaled cannot be asked, the connection is closed so the client retries.

A peer is trusted only as a node of this tailnet whose own address it has.
Nodes shared in from other tailnets are refused, as their tags are their own
tailnet's, and so is an address that tailscaled knows only as one it proxied
for a node, as with userspace networking.

The tailnet is the only authenticator. Only AUTH_NONE and AUTH_SYS calls are
served, with their credentials replaced; every other flavor, RPCSEC_GSS among
them, is refused with AUTH_TOOWEAK before Ganesha looks at it, so no Kerberos
context is set up either. Exports should have SecType = sys (or none); any krb5
flavor in an export's SecType is never served.

NFSv4 state is bound to the node that made it, by the node's stable ID, which
stays the same when its addresses or keys change. A client ID, its sessions
and its stateids can be used only from that node: from any other they are
treated as if they did not exist (NFS4ERR_BADSESSION, NFS4ERR_STALE_CLIENTID,
NFS4ERR_BAD_STATEID), even when both nodes map to the same user. A node that
sends another's client owner gets NFS4ERR_CLID_INUSE until that client's lease
runs out, so two machines need distinct client owners (on Linux, distinct host
names or nfs4_unique_id). This is what SP4_MACH_CRED state protection gives,
with the node as the machine credential, but enforced without the client asking
for it. Only NFSv4.1 and later have sessions to tie state to, so Ganesha does
not start unless NFS_CORE_PARAM has Protocols = 4 and NFSV4 has
Minor_Versions = 1, 2 (or 1, or 2).

The identity map is a JSON file::

    {
      "users": [
        {"name": "alice", "uid": 1001, "gid": 1001,
         "identities": ["alice@example.com"]},
        {"name": "backup", "uid": 1100, "gid": 1100,
         "identities": ["tag:backup"]}
      ],
      "groups": [
        {"name": "backups", "gid": 2001, "members": ["alice", "backup"]}
      ]
    }

A node owned by a user is known by the owner's login name, a tagged node by
its tags, tried in order. uid 0 and gid 0 are refused, and a user can be in at
most 16 groups. A map that fails to load is reported and the previous one kept.

Enable(bool, default false)
    Map tailnet peers' identities to credentials.

Socket(path, default "/var/run/tailscale/tailscaled.sock")
    tailscaled's LocalAPI socket.

Identity_Map(path, default "/etc/ganesha/tailscale-users.json")
    The identity map. Reloaded on SIGHUP and when it changes; the rest of this
    block is read only at startup.

Reload_Interval(uint32, range 0 to 86400, default 30)
    Seconds between checks of the identity map for changes; 0 for none.

Whois_Timeout(uint32, range 1 to 60, default 5)
    Seconds to wait for tailscaled.


DIRECTORY_SERVICES {}
--------------------------------------------------------------------------------

DomainName(string, default "localdomain")
    Domain to use if we aren't using the nfsidmap.

Idmapping_Active(bool, default true)
    Whether to enable idmapping

Idmapped_User_Time_Validity(int64, range -1 to INT64_MAX, default -1)
    Cache validity in seconds for idmapped-user entries.
    The default value is -1, which indicates fallback to older config --
    "NFS_CORE_PARAM.Manage_Gids_Expiration", for backward compatibility.

Idmapped_Group_Time_Validity(int64, range -1 to INT64_MAX, default -1)
    Cache validity in seconds for idmapped-group entries.
    The default value is -1, which indicates fallback to older config --
    "NFS_CORE_PARAM.Manage_Gids_Expiration", for backward compatibility.

Root_Kerberos_Principal(enum list, values [none,nfs,root,host,all], default [all])
    List of primary users/service name parts of the principal that should
    be assigned root privilege.
    Setting "all" will assign root privilege to all the options.
    Setting "none" in the list will override the other options in the list.

Cache_Users_Max_Count(uint32, range 0 to INT32_MAX, default INT32_MAX)
    Max number of cached idmapped users

Cache_Groups_Max_Count(uint32, range 0 to INT32_MAX, default INT32_MAX)
    Max number of cached idmapped groups

Cache_User_Groups_Max_Count(uint32, range 0 to INT32_MAX, default INT32_MAX)
    Max number of cached user-groups entries

Negative_Cache_Time_Validity(int64, range 0 to INT64_MAX, default 300)
    Cache validity in seconds for negative entries

Negative_Cache_Users_Max_Count(uint32, range 0 to INT32_MAX, default 50000)
    Max number of negative cache users (the ones that failed idmapping)

Negative_Cache_Groups_Max_Count(uint32, range 0 to INT32_MAX, default 50000)
    Max number of negative cache groups (the ones that failed idmapping)

Cache_Reaping_Interval(int64, range 0 to 3650*86400, default 0)
    Cache reaping interval in seconds for idmapped cached entites.
    Its default value is set to 0, which basically means that
    the cache-reaping is disabled.

Max_Groups_Membership (uint32, range 0 to INT32_MAX, default 2000)
    Max number of groups we allow a user to be a member of.

Pwutils_Use_Fully_Qualified_Names(bool, default false)
    Whether to use fully qualified names for idmapping with pw-utils

Pwnam_Implementation (enum, default "nsswitch")
    The implementation to use for pwnam idmapping

    - nsswitch : use the system's nsswitch for idmapping
    - sssd: use sssd directly for idmapping

Sssd_Implementation_Timeout(uint32, range 0 to INT32_MAX, default 30)
    The timeout to use for each direct to sssd idmapping operations, in seconds.
    This is effective only when using SSSD pwnam implementation.
    * A value of zero doesn't mean infinity.

Sssd_Implementation_Skip_Cache(bool, default false)
    Whether to skip SSSD cache when performing SSSD direct idmapping operations.
    This is effective only when using SSSD pwnam implementation.

NFSv4 {}
--------------------------------------------------------------------------------

This block is reloaded, however, only one parameter (Enforce_UTF8_Validation) is
updated.

Sticky_Grace(bool, default false)
    Whether to disable the sticky grace.

Graceless(bool, default false)
    Whether to disable the NFSv4 grace period.

Lease_Lifetime(uint32, range 1 to 120, default 60)
    The NFSv4 lease lifetime.

Grace_Period(uint32, range 0 to 180, default 90)
    The NFS grace period.

DomainName(string, default NULL)
    This config param is deprecated. Use `DomainName` in `DIRECTORY_SERVICES`
    config section.

IdmapConf(path, default "/etc/idmapd.conf")
    Path to the idmap configuration file.

UseGetpwnam(bool, default false if using idmap, true otherwise)
    Whether to use local password (PAM, on Linux) rather than nfsidmap.

Allow_Numeric_Owners(bool, default true)
    Whether to allow bare numeric IDs in NFSv4 owner and group identifiers.

Only_Numeric_Owners(bool, default false)
    Whether to ONLY use bare numeric IDs in NFSv4 owner and group identifiers.

macOS_quirks_only_for_macOS_clients(bool, default true)
    When true, the macOS quirks in CLIENT blocks apply only to clients that
    send apple.com in EXCHANGE_ID. Set it to false if all clients are Macs
    and some use NFS versions prior to NFSv4.1. This option and the macOS
    quirks exist only if Ganesha is built with the CMake option
    USE_MACOS_QUIRKS, which is off by default.

macOS_quirk_pad_handles(bool, default false)
    Works around a macOS bug: macOS cannot mount a file system nested inside
    a mirror mount unless the parent's file handle length is a multiple of
    4. When set, NFSv4 file handles are padded to a multiple of 4 bytes.
    This ignores macOS_quirks_only_for_macOS_clients and applies to every
    client, because callbacks send handles without knowing the client.

macOS_quirk_rebind_backchannel(bool, default false)
    Works around a macOS bug. macOS has no BIND_CONN_TO_SESSION, so after
    it reconnects, its session has no backchannel and SEQUENCE answers
    carry SEQ4_STATUS_CB_PATH_DOWN. macOS then creates a new session, and
    the replies to requests it resends on the old session fail with
    NFS4ERR_BADSESSION. That sends macOS into state recovery, which waits
    on those same requests, so the mount hangs. When set, a SEQUENCE for a
    session that has lost its backchannel binds the backchannel to the
    connection the SEQUENCE came on. Follows
    macOS_quirks_only_for_macOS_clients.

macOS_quirk_late_reclaim(bool, default false)
    Works around a macOS bug. After a server restart, macOS sends
    RECLAIM_COMPLETE before it reclaims its state, so its reclaims get
    NFS4ERR_NO_GRACE and it loses every file that held a byte-range lock or
    a deny-mode open. When set, the first RECLAIM_COMPLETE of a client in
    the recovery records is not counted toward ending grace early, and
    until the client sends another (macOS does when it has reclaimed),
    its NFSv4.1 OPEN with CLAIM_PREVIOUS is accepted while the server is
    in its grace period. Lock reclaims are already accepted in that case.
    The second RECLAIM_COMPLETE is counted, and still gets
    NFS4ERR_COMPLETE_ALREADY. A client that never sends the second keeps
    grace from ending early, so grace then lasts its full length. Follows
    macOS_quirks_only_for_macOS_clients.

macOS_quirk_free_anonymous_stateid(bool, default false)
    Works around a macOS bug. When a lock owner's first LOCK fails (for
    example with NFS4ERR_OPENMODE, when flock() or O_EXLOCK asks for an
    exclusive lock on a file opened read-only, as Microsoft Word does), the
    owner never gets a stateid from the server, and macOS still sends
    FREE_STATEID for it with the anonymous (all-zero) stateid when the file
    is closed. The
    NFS4ERR_BAD_STATEID reply sends macOS into state recovery, which waits on
    the close still in progress, so the mount hangs. When set, FREE_STATEID
    of the anonymous stateid succeeds, since it frees nothing. Follows
    macOS_quirks_only_for_macOS_clients.

Delegations(bool, default false)
    Whether to allow delegations.

Allow_Write_Lock_On_Read_Open(bool, default false)
    Lets a client take an exclusive lock on a file it has opened read-only.

    An exclusive lock (a "write lock" in NFS) only stops others from locking
    the file. It does not let the client write. Writes through a read-only
    open are still refused.

    NFS clients turn flock() into a lock on the whole file, so an exclusive
    flock() becomes a write lock. macOS allows an exclusive flock() on a file
    opened read-only, and Microsoft Word for Mac relies on that. When the
    lock is refused, Word opens the document read-only.

    By default Ganesha refuses the lock, as POSIX does for fcntl() locks.
    When this option is set, Ganesha grants the lock if the user has
    permission to write the file and the export gives the client write
    access.

    The permission check is needed because POSIX only lets a program hold an
    exclusive lock on a file it has opened for writing. To hold the lock,
    Ganesha opens the file again for each lock state, read-write,
    separately from the client's read-only open. That open only succeeds if
    the user has permission to write the file.

    The VFS, CEPH, GPFS, SaunaFS and LizardFS FSALs open the file this way.
    FSAL_GLUSTER instead locks through the client's read-only open, so
    Gluster may still refuse the lock. The MEM, RGW and PROXY_V4 FSALs
    don't support locks.

    RFC 8881 (section 18.10.4) leaves it to the server whether to grant
    this lock.

Deleg_Recall_Retry_Delay(uint32_t, range 0 to 10, default 1)
    Delay after which server will retry a recall in case of failures

Preserve_Unlinked(bool, default false)
    Whether to allow preserve unlinked. Refer to RFC5661, In traditional
    NFS, "silly rename" is used to handle open files deleted by another
    client by renaming them to hidden temporary names. With NFSv4.1,
    the OPEN4_RESULT_PRESERVE_UNLINKED flag allows the server to preserve
    unlinked files until all references are closed, eliminating the need
    for "silly rename" and simplifying client logic while ensuring efficient
    file lifecycle management. The support on NFS client is now generally
    available in RHEL8.7 and RHEL9.1.

pnfs_mds(bool, default false)
    Whether this a pNFS MDS server.
    For FSAL Gluster, if this is true, set pnfs_mds in gluster block as well.

pnfs_ds(bool, default false)
    Whether this a pNFS DS server.

RecoveryBackend(enum, default "fs")
    Use different backend for client info:

    - fs : filesystem
    - fs_ng: filesystem (better resiliency)
    - rados_kv : rados key-value
    - rados_ng : rados key-value (better resiliency)
    - rados_cluster: clustered rados backend (active/active)
    - none: Don't use any recovery backend

RecoveryBackendIPBased(bool, default false)
    Whether recovery backend to be used is based on the IP hosted by that
    Ganesha instance.
    By default the recovery backend is based on the node name / node id. The IP
    based recovery backend will help in assigning / removing IPs to Ganesha
    instances on the fly. Useful in case of virtual/floating IPs are in use and
    which need to be moved across for HA purpose.

RecoveryRoot(path, default "/var/lib/nfs/ganesha")
    Specify the root recovery directory for fs or fs_ng recovery backends.

RecoveryDir(path, default "v4recov")
    Specify the recovery directory name for fs or fs_ng recovery backends.

RecoveryOldDir(path, "v4old")
    Specify the recovery old directory name for fs recovery backend.

Minor_Versions(enum list, values [0, 1, 2], default [0, 1, 2])
    List of supported NFSV4 minor version numbers.

Slot_Table_Size(uint32, range 1 to 1024, default 64)
    Size of the NFSv4.1 slot table

Enforce_UTF8_Validation(bool, default false)
    Set true to enforce valid UTF-8 for path components and compound tags.
    Updates dynamically when a new configuration is loaded via SIGHUP.

Max_Client_Ids(uint32, range 0 to UINT32_MAX, default 0)
    Specify a max limit on number of NFS4 ClientIDs supported by the
    server. With filesystem recovery backend, each ClientID translates to
    one directory. With certain workloads, this could result in
    reaching inode limits of the filesystem that /var/lib/nfs/ganesha
    is part of. The above limit can be used as a guardrail to prevent
    getting into this situation.

Server_Scope(string, default "")
    Specify the value which is common for all cluster nodes.
    For e.g., Name of the cluster or cluster-id.

Server_Owner(string, default "")
    Connections to servers with the same server owner can be shared by
    the client. This is advertised to the client on EXCHANGE_ID.

Virtual_Server(bool, default false)
    When set true, Ganesha will make each IP address appear to NFSv4 clients
    as a separate server (trunking will not be allowed).

Ip_Based_Client_Owner_Separation(bool, default false)
    Whether to distinguish between clients based on their IP address in addition
    to the client owner identifier provided by them for NFS4.1 and above.

Max_Open_States_Per_Client(uint32, range 0 to UINT32_MAX, default 0)
    Specify the maximum number of files that could be opened by a client. One
    misbehaving client could potentially open multiple files and exhaust the
    open FD limit allowed by ganesha's cgroup. Beyond this limit, client gets
    denied if it tries to open too many files. To disable set to ZERO.

Expired_Client_Threshold(uint32, range 0 to 256, default 16)
    Specify the threshold of number of expired clients to be kept in memory
    post lease period, unless the number of unresponsive clients go over this
    limit. Ganesha keeps track of all expired clients in LRU fashion and picks
    the oldest expired client when the number of clients exceeds the max limit.
    This allows Ganesha to retain the open & lock state and there by helping
    certain client workloads like MLPerf to run smoothly,
    even after a network partition.

Max_Open_Files_For_Expired_Client(uint32, range 0 to UINT32_MAX, default 4000)
    Specify the maximum number of open files that an unresponsive client could
    have, beyond which Ganesha won't keep client intact in memory and expire it.
    Comes to play if the config Expired_Client_Threshold is not set to ZERO.

Max_Alive_Time_For_Expired_Client(uint64, range 0 to UINT64_MAX, default 86400)
    Specify the max amount of time till which to keep the unresponsive client
    in memory, beyond which Ganesha would start reaping and expire it off.
    Comes to play if the config Expired_Client_Threshold is not set to ZERO.

Blocking_Locks(bool, default true)
    Whether to allow blocking locks (READW_LT/WRITEW_LT) for NFSv4. When set
    to false, blocking lock requests will be treated as non-blocking locks
    (READ_LT/WRITE_LT). This means that if a lock cannot be granted immediately
    due to a conflict, the server will return NFS4ERR_DENIED instead of
    blocking the request and waiting for the lock to become available.

Copy_Offload(bool, default true)
    Flag decides to allows server copy offload operation or not.

Short_Copy(bool, default false)
    Flag decides server follow short copy operation or not.
    Enabling this flag, make COPY completes back to the client with max
    Copy_Offload_Chunk_Size, so that client will send COPY with further offset.
    This will provide client fairness in some cases.

Copy_Offload_Chunk_Size(uint64, range 1048576 to UINT64_MAX, default 67108864)
    Chunk Size by which worker copies the data.

Max_Copy_Workers(uint32, range 1 to 256, default 8)
    Maximum number of worker threads in the xcopy fridge pool.
    Each thread handles one in-flight copy at a time.

RADOS_KV {}
--------------------------------------------------------------------------------

ceph_conf(string, no default)
    Connection to ceph cluster, should be file path for ceph configuration.

userid(path, no default)
    User ID to ceph cluster.

namespace(string, default NULL)
    RADOS Namespace in which to store objects

pool(string, default "nfs-ganesha")
    Pool for client info.

grace_oid(string, default "grace")
    Name of the object containing the rados_cluster grace DB

nodeid(string, default result of gethostname())
    Unique node identifier within rados_cluster.
    If nodeid is numeric string, then internally a string is formed like
    "node<nodeid>" to register membership within rados_cluster. If nodeid is
    non-numeric string, then it is used as is. If no nodeid present, then
    hostname (returned via gethostname()) is used for registering the membership

RADOS_URLS {}
--------------------------------------------------------------------------------
ceph_conf(string, no default)
    Connection to ceph cluster, should be file path for ceph configuration.

userid(path, no default)
    User ID to ceph cluster.

watch_url(url, no default)
    rados:// URL to watch for notifications of config changes. When a
    notification is received, the server will issue a SIGHUP to itself.

FSAL_LIST {}
--------------------------------------------------------------------------------
name(string, no default)
    This allows listing of the FSALs that will be used. This assures that the
    config blocks for those FSALs will not result in an error if no exports
    are configured using that FSAL. This parameter takes a list of FSAL names
    and the parameter may be listed multiple times.

GRPC {}
--------------------------------------------------------------------------------

Grpc_Port (uint16, range 0 to UINT16_MAX, default 50051)
    Port number used to communicate via gRPC.

Grpc_Credentials (enum, values [ssl, local], default ssl)
    Credentials used by the gRPC server and by Ganesha's gRPC clients.

    ssl
        Mutual TLS with Grpc_Server_Certificate, Grpc_Server_Key and
        Grpc_Ca_Certificate (clients use Grpc_Client_Certificate and
        Grpc_Client_Key).

    local
        gRPC local credentials, no certificates are needed. Any local user
        that can connect to the port can call every gRPC service. The server
        only listens on 127.0.0.1 or ::1

Grpc_Server_Certificate (path default /etc/ganesha/ganesha_grpc_tls_cert/server.crt)
    Path for Server Certificate.

Grpc_Server_Key (path default /etc/ganesha/ganesha_grpc_tls_cert/server.key)
    Path for Server Key.

Grpc_Client_Certificate (path default /etc/ganesha/ganesha_grpc_tls_cert/client.crt)
    Path for Client Certificate.

Grpc_Client_Key (path default /etc/ganesha/ganesha_grpc_tls_cert/client.key)
    Path for Client Key.

Grpc_Ca_Certificate (path default /etc/ganesha/ganesha_grpc_tls_cert/ca.crt)
    Path for CA Certificate.

Grpc_Addr (IPv4 or IPv6 addr, default 0.0.0.0)
    IP Address used to connect to gRPC

Grpc_Enable (bool, default true)
    To Enable gRPC or not
