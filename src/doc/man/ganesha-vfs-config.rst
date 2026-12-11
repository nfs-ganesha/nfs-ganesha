.. SPDX-License-Identifier: LGPL-3.0-or-later

===================================================================
ganesha-vfs-config -- NFS Ganesha VFS Configuration File
===================================================================

.. program:: ganesha-vfs-config


SYNOPSIS
==========================================================

| /etc/ganesha/vfs.conf

DESCRIPTION
==========================================================

NFS-Ganesha installs the config example for VFS FSAL:
| /etc/ganesha/vfs.conf

This file lists VFS specific config options.

EXPORT { FSAL {} }
--------------------------------------------------------------------------------

Name(string, "vfs")
    Name of FSAL should always be vfs.

**pnfs(bool, default false)**

fsid_type(enum)
	Possible values:
	None, One64, Major64, Two64, uuid, Two32, Dev,Device


VFS {}
--------------------------------------------------------------------------------

**ODirect(bool, default false)**
    Linux only. Require O_DIRECT for regular-file reads and writes in all VFS
    exports. Intended for controlled workloads using aligned file ranges.
    Misaligned transport buffers use a temporary aligned buffer in RAM;
    the file descriptor remains direct. Linux STATX_DIOALIGN must report the
    filesystem's alignment requirements (available since Linux 6.1).
    By default, misaligned offsets or lengths return EINVAL. Unknown alignment
    or a non-direct data descriptor returns EOPNOTSUPP. Direct-open errors
    propagate without a buffered retry. General byte-granular NFS applications
    may fail with this option enabled. Native VFS COPY is disabled in this mode.
    Generic COPY paths (including cross-export copies) use the FSAL READ/WRITE
    operations and remain subject to these alignment restrictions.
    Ganesha does not retry failed direct I/O with buffered I/O.
    Filesystem-internal direct I/O remains subject to the kernel and filesystem.
    It does not bypass metadata caches or a storage backend's cache (for example
    ZFS ARC), evict existing cached pages, or imply synchronous writes.
    It is read at module initialization; reload leaves it unchanged until restart.

**ODirectWriteFallback(bool, default false)**
    Linux only. When ODirect is enabled and alignment is known, use buffered I/O
    for writes with unaligned file offsets or lengths. Ganesha opens a separate
    buffered descriptor through /proc/self/fd before issuing the write.
    Aligned writes and all reads keep their current behavior. This option is
    read at module initialization.

**link_support(bool, default true)**

**symlink_support(bool, default true)**

**cansettime(bool, default true)**

**maxread(uint64, range 512 to 64*1024*1024, default 64*1024*1024)**

**maxwrite(uint64, range 512 to 64*1024*1024, default 64*1024*1024)**

**umask(mode, range 0 to 07777, default 0)**

**auth_xdev_export(bool, default false)**

**only_one_user(bool, default false)**

**named_attr(bool, default false)**
    Support NFSv4 named attributes (OPENATTR). Each one is stored as a
    "user." extended attribute: the named attribute "foo" is the extended
    attribute "user.foo". A value can be at most the file system's
    extended attribute size (64 KiB on Linux). Linux only: elsewhere
    OPENATTR returns NFS4ERR_NOTSUPP.

macOS clients also need macOS_quirk_named_attr_NVERIFY and
macOS_quirk_named_attr_truncate in CLIENT blocks: see
:doc:`ganesha-export-config <ganesha-export-config>`\(8).

**notify_local_changes(bool, default false)**
    Linux only. Watch each directory Ganesha has cached with fanotify, and
    drop cached attributes and directory entries of objects that processes
    other than Ganesha change in it, instead of serving them until they
    expire. Covers every file system under the export that Ganesha reaches,
    such as nested ZFS datasets.

    Set it when files in the export also change on the server outside
    Ganesha, for instance through Samba, a shell or a backup restore, and
    NFS clients should see those changes at once. Without it they see them
    only once Attr_Expiration_Time (or the directory's) has passed, and
    lowering those instead makes Ganesha read attributes and directories
    from the file system far more often. Leave it off when only NFS clients
    change the files, as fanotify then only adds work.

    Each directory in the cache takes one fanotify mark, counted against
    fs.fanotify.max_user_marks for Ganesha's user. Directories beyond that
    are not watched, and a warning is logged. A marked directory stays in
    the kernel's inode cache while Ganesha caches it. If the event queue
    overflows, the changes missed are served from the cache until it
    expires.

    Only directories in the cache are watched, so a change to a file whose
    directory isn't cached (a client can hold a file handle without its
    directory being cached, and a hard link can be changed through another
    directory) is served from the cache until it expires. fanotify only sees
    changes made on this machine, so changes made on other machines to a
    network or cluster file system are not seen. File systems that refuse
    fanotify marks reporting file handles, such as btrfs subvolumes before
    Linux 6.8, are not watched, and Ganesha logs that once for each file
    system. Delegations are not recalled, so a client holding a delegation
    keeps using its own cache (RFC 8881 10.3.1).

    It needs Linux 5.13 or later, and no capability beyond those Ganesha
    already needs. In a container, check the runtime's default seccomp
    profile. Docker's and containerd's default profiles, and so Kubernetes'
    RuntimeDefault on containerd, allow fanotify_init() only with
    CAP_SYS_ADMIN, which Ganesha doesn't otherwise need. CRI-O's allows it.
    With Docker or containerd, use a profile that is the default plus
    fanotify_init. Without CAP_SYS_ADMIN, the kernel still allows only
    unprivileged fanotify. If fanotify_init() is refused, Ganesha logs that
    it can not watch for changes, and serves from the cache as it does
    without this option. FSAL_XFS doesn't support this option.

See also
==============================
:doc:`ganesha-log-config <ganesha-log-config>`\(8)
:doc:`ganesha-core-config <ganesha-core-config>`\(8)
:doc:`ganesha-export-config <ganesha-export-config>`\(8)
