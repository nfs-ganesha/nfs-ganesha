.. SPDX-License-Identifier: LGPL-3.0-or-later

===================================================================
ganesha-gluster-config -- NFS Ganesha Gluster Configuration File
===================================================================

.. program:: ganesha-gluster-config


SYNOPSIS
==========================================================

| /etc/ganesha/gluster.conf

DESCRIPTION
==========================================================

NFS-Ganesha installs the following sample config file for Gluster FSAL:
| /etc/ganesha/gluster.conf

This file lists Gluster specific config options.

EXPORT { FSAL {} }
--------------------------------------------------------------------------------
Name(string, "GLUSTER")
    Name of FSAL should always be GLUSTER.

**volume(string, no default, required)**

**hostname(string, no default, required)**

**volpath(path, default "/")**

**glfs_log(path, default "/var/log/ganesha/ganesha-gfapi.log")**

**up_poll_usec(uint64, range 1 to 60*1000*1000, default 10)**

**enable_upcall(bool, default true)**

**transport(enum, values [tcp, rdma], default tcp)**

**sec_label_xattr(char, default "security.selinux xattr of the file")**

GLUSTER {}
--------------------------------------------------------------------------------

**PNFS_MDS(bool, default FALSE)**
  Set this parameter to true to select this node as MDS

DELEGATIONS
--------------------------------------------------------------------------------

Ganesha takes a Gluster lease for each delegation it grants, and grants no
delegation when Gluster refuses the lease. Delegations on a Gluster export
need these volume options:

features.leases on
    Without leases, Gluster refuses every lease and no delegation is granted.

performance.write-behind off
    Write-behind sends writes to the bricks without the lease id. Gluster
    then takes the delegation holder's own writes for a conflicting writer,
    recalls the lease, and holds the writes until the recall times out.
    (https://github.com/gluster/glusterfs/issues/4944, fixed by
    https://github.com/gluster/glusterfs/pull/4947)

Turning on delegations on a Gluster export is not advisable until Gluster
fixes a bug in gfapi (https://github.com/gluster/glusterfs/issues/4942, fixed
by https://github.com/gluster/glusterfs/pull/4943). After Ganesha takes a
lease on a file, the brick keeps the file open until Ganesha restarts, even
after the file is closed. When such a file is deleted, its space is not freed.

NFSv4.2 delegated timestamps (RFC 9754) are not offered on Gluster. gfapi
sends setattr without the lease id, so the holder's timestamp updates would
conflict with its own lease. Clients that ask for them get ordinary
delegations. (https://github.com/gluster/glusterfs/issues/4945, fixed by
https://github.com/gluster/glusterfs/pull/4948)

See also
==============================
:doc:`ganesha-log-config <ganesha-log-config>`\(8)
:doc:`ganesha-core-config <ganesha-core-config>`\(8)
:doc:`ganesha-export-config <ganesha-export-config>`\(8)
