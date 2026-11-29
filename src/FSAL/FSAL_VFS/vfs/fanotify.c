// SPDX-License-Identifier: LGPL-3.0-or-later
/*
 * vim:noexpandtab:shiftwidth=8:tabstop=8:
 *
 * Copyright 2026 Evan Champion <evan.champion31@gmail.com>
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

/**
 * @file    FSAL_VFS/vfs/fanotify.c
 * @brief   Invalidate cached objects changed outside Ganesha
 *
 * When notify_local_changes is set in the VFS block, we watch every directory
 * that VFS has a handle for with fanotify. When a process other than Ganesha
 * changes the directory or a file in it, we turn the file handle in the event
 * into a VFS handle and send an invalidate upcall for it. MDCACHE then reads
 * the attributes and directory entries again, instead of serving the old ones
 * until they expire.
 *
 * This file is Linux only. Other platforms get the stubs at the end, which only
 * log that the option isn't supported.
 *
 * Privileges
 *
 * Without CAP_SYS_ADMIN, fanotify (Linux 5.13 and later) only allows marks on
 * individual inodes, a limited event queue and a limited number of marks
 * (fs.fanotify.max_user_marks), and events have to report file handles.
 * Watching a whole file system needs CAP_SYS_ADMIN, so we don't do that. Some
 * container runtimes' default seccomp profiles block fanotify_init() unless the
 * container has CAP_SYS_ADMIN, whatever flags are passed. At the time of
 * writing Docker's and containerd's do and CRI-O's doesn't. With those
 * runtimes the container needs a profile that allows it.
 *
 * Marks
 *
 * Each directory gets one inode mark with FAN_EVENT_ON_CHILD, so we hear about
 * changes to its entries and to the files in it. VFS can have more than one
 * handle for the same directory at a time (MDCACHE throws the extra one away),
 * so we count the handles for each directory in a tree keyed by the VFS handle.
 * The first handle adds the mark and the last one removes it. Each handle
 * records the id of the tree entry that counted it, and only that entry
 * uncounts it. Unclaiming a file system drops its entries, and if it is claimed
 * again, a new entry for the same directory counts the new handles. Without the
 * id, freeing a handle from before the unclaim would uncount the new entry, and
 * could remove a mark that the new handles still need. The directory is opened
 * without watch_mutex held, but the mark is added and removed under it, so the
 * tree and the marks agree. A mark keeps the directory's inode in the kernel's
 * inode cache. When a directory is deleted, the kernel removes its mark itself.
 * Handles are created and freed with Ganesha's own credentials, which can read
 * any directory, as adding a mark requires.
 *
 * File systems
 *
 * We record every file system that VFS claims under an export, such as a ZFS
 * dataset, together with the f_fsid of its root, because that is how events
 * identify the file system. When a file system is unclaimed, we remove its
 * remaining marks so they don't stop it from being unmounted.
 *
 * Handles
 *
 * The file handle in an event is the same one that name_to_handle_at() returns,
 * so vfs_kernel_to_handle() turns it into the same VFS handle, and the same
 * MDCACHE key, that a LOOKUP would give.
 *
 * What to invalidate
 *
 * With FAN_REPORT_DIR_FID, an event reports both the object and its directory.
 * We only invalidate the directory for events that change its entries (create,
 * delete and rename). For a write or an attribute change, only the object
 * itself is invalidated. An event on a directory itself, such as a chmod,
 * comes with only the directory's record, which we then invalidate.
 *
 * Ganesha's own changes
 *
 * An unprivileged listener only sees the process ID for events it caused
 * itself, and 0 for everyone else's. So we drop events that carry Ganesha's
 * process ID, because MDCACHE already knows about those changes.
 *
 * Which export
 *
 * As FSAL_GPFS does, we send the upcall to the first export of the file system.
 * A file system is freed once its last export unclaims it, so instead of
 * keeping a pointer to it, the thread looks it up by its Ganesha fsid under
 * fs_lock for each event (get_fsid_first_export_ref()).
 *
 * Thread
 *
 * One fanotify group and one thread handle all the marks. The thread starts
 * with the first claim and runs until the module is unloaded. If it stops on an
 * error, no new directories are watched. It isn't stopped when a file system is
 * unclaimed, because claims and unclaims run with fs_lock held and the thread
 * takes fs_lock, so waiting for the thread there could deadlock.
 *
 * Limits
 *
 * If a directory can't be marked because we have run out of marks, or the event
 * queue overflows, the changes we miss are served from the cache until it
 * expires, just as without notify_local_changes. The same goes for these:
 *
 * - a file whose directory isn't cached, which can happen when a client holds
 *   a file handle for it, or the file changes through a hard link in a
 *   directory that isn't cached;
 * - changes made on other machines to a network or cluster file system, which
 *   fanotify doesn't see;
 * - file systems that refuse marks for fanotify groups that report file
 *   handles, such as btrfs subvolumes on kernels before 6.8 (EXDEV). We log
 *   that once for each file system.
 */

#include "config.h"

#include "fsal.h"
#include "fsal_up.h"
#include "../vfs_methods.h"

#ifdef LINUX
#include <sys/fanotify.h>
#endif

#if defined(LINUX) && defined(FAN_REPORT_DIR_FID)

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/statfs.h>
#include <urcu-bp.h>
#include "avltree.h"
#include "gsh_list.h"
#include "export_mgr.h"
#include "FSAL/fsal_init.h"

#define VFS_FANOTIFY_EVENTS                                                   \
	(FAN_MODIFY | FAN_ATTRIB | FAN_CREATE | FAN_DELETE | FAN_MOVED_FROM | \
	 FAN_MOVED_TO | FAN_DELETE_SELF | FAN_MOVE_SELF | FAN_ONDIR |         \
	 FAN_EVENT_ON_CHILD)

/* Events that change a directory's entries */
#define VFS_FANOTIFY_DIR_EVENTS \
	(FAN_CREATE | FAN_DELETE | FAN_MOVED_FROM | FAN_MOVED_TO)

/** @brief A claimed file system */
struct vfs_watched_fs {
	struct glist_head list;
	struct fsal_filesystem *fs;
	fsid_t fsid; /*< f_fsid of its root, which events report */
	bool mark_failed; /*< A mark on it has failed, and we logged it */
};

/** @brief A marked directory */
struct vfs_watched_dir {
	struct avltree_node node;
	struct fsal_filesystem *fs;
	uint32_t refcount; /*< Number of VFS handles for it */
	uint64_t id; /*< Recorded in the handles counted */
	vfs_file_handle_t fh;
};

static pthread_mutex_t watch_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct glist_head watched_fs = GLIST_HEAD_INIT(watched_fs);
static struct avltree watched_dirs;
static int fan_fd = -1;
static int stop_fd = -1;
static pthread_t watch_thread;
static bool thread_running; /*< Created and not yet joined */
static bool fanotify_failed;
static bool marks_exhausted;
static uint64_t next_dir_id = 1;
/** Nonzero while the thread runs and some file system is watched, so that
 *  vfs_fanotify_watch_handle() can skip watch_mutex otherwise.
 */
static uint32_t watching;

/**
 * @note The caller must hold watch_mutex.
 */
static void update_watching(void)
{
	atomic_store_uint32_t(&watching, thread_running && !fanotify_failed &&
						 !glist_empty(&watched_fs));
}

static int watched_dir_cmpf(const struct avltree_node *lhs,
			    const struct avltree_node *rhs)
{
	const struct vfs_watched_dir *l =
		avltree_container_of(lhs, struct vfs_watched_dir, node);
	const struct vfs_watched_dir *r =
		avltree_container_of(rhs, struct vfs_watched_dir, node);

	if (l->fh.handle_len != r->fh.handle_len)
		return l->fh.handle_len < r->fh.handle_len ? -1 : 1;

	return memcmp(l->fh.handle_data, r->fh.handle_data, l->fh.handle_len);
}

/**
 * @brief Find a claimed file system in the list
 *
 * @note The caller must hold watch_mutex.
 */
static struct vfs_watched_fs *find_fs(struct fsal_filesystem *fs)
{
	struct glist_head *glist;

	glist_for_each(glist, &watched_fs) {
		struct vfs_watched_fs *wfs =
			glist_entry(glist, struct vfs_watched_fs, list);

		if (wfs->fs == fs)
			return wfs;
	}

	return NULL;
}

/**
 * @brief Add or remove the fanotify mark on a directory
 *
 * @note The caller must hold watch_mutex.
 *
 * @return 0 on success, or an errno.
 */
static int mark_dir(struct fsal_filesystem *fs, vfs_file_handle_t *fh,
		    unsigned int flags)
{
	fsal_errors_t fsal_error;
	int fd, rc = 0;

	fd = vfs_open_by_handle(fs, fh, O_RDONLY | O_DIRECTORY, &fsal_error);

	if (fd < 0)
		return -fd;

	if (fanotify_mark(fan_fd, flags, VFS_FANOTIFY_EVENTS, fd, NULL) != 0)
		rc = errno;

	close(fd);
	return rc;
}

/**
 * @brief Count a handle against its directory's mark, if there is one
 *
 * @note The caller must hold watch_mutex.
 *
 * @return true if the directory was already marked.
 */
static bool count_handle(struct vfs_watched_dir *key,
			 struct vfs_fsal_obj_handle *hdl)
{
	struct avltree_node *node = avltree_lookup(&key->node, &watched_dirs);
	struct vfs_watched_dir *dir;

	if (node == NULL)
		return false;

	dir = avltree_container_of(node, struct vfs_watched_dir, node);
	dir->refcount++;
	hdl->fanotify_dir_id = dir->id;
	return true;
}

/**
 * @brief Find the tree entry that counts a handle
 *
 * @note The caller must hold watch_mutex.
 *
 * @return The entry, or NULL if the one that counted the handle is gone.
 */
static struct vfs_watched_dir *find_counted(struct vfs_watched_dir *key,
					    struct vfs_fsal_obj_handle *hdl)
{
	struct avltree_node *node = avltree_lookup(&key->node, &watched_dirs);
	struct vfs_watched_dir *dir;

	if (node == NULL)
		return NULL;

	dir = avltree_container_of(node, struct vfs_watched_dir, node);
	return dir->id == hdl->fanotify_dir_id ? dir : NULL;
}

/**
 * @brief Log a failure to mark a directory
 *
 * @note The caller must hold watch_mutex.
 */
static void log_mark_failure(struct vfs_watched_fs *wfs, int rc)
{
	if (rc == ENOSPC) {
		if (!marks_exhausted)
			LogWarn(COMPONENT_FSAL_UP,
				"Out of fanotify marks (fs.fanotify.max_user_marks), changes made outside Ganesha in directories not watched are served from cache until it expires");
		marks_exhausted = true;
	} else if (rc == ENOENT || rc == ESTALE || wfs->mark_failed) {
		/* The directory is gone, or we have said so already */
		LogDebug(COMPONENT_FSAL_UP,
			 "Could not watch a directory on %s: %s", wfs->fs->path,
			 strerror(rc));
	} else {
		LogWarn(COMPONENT_FSAL_UP,
			"Could not watch a directory on %s for changes: %s",
			wfs->fs->path, strerror(rc));
		wfs->mark_failed = true;
	}
}

/**
 * @brief Invalidate the cache entry of the object an event names
 *
 * @param[in] fsid       The f_fsid the event reports
 * @param[in] kernel_fh  The object's file handle
 */
static void invalidate_fid(const fsid_t *fsid,
			   const struct file_handle *kernel_fh)
{
	struct glist_head *glist;
	bool found = false;
	struct fsal_fsid__ fs_fsid;
	enum fsid_type fs_fsid_type;
	vfs_file_handle_t *fh;
	struct gsh_buffdesc key;
	struct gsh_export *gsh_export;
	struct fsal_export *fsal_export;
	fsal_status_t status;

	vfs_alloc_handle(fh);

	PTHREAD_MUTEX_lock(&watch_mutex);

	glist_for_each(glist, &watched_fs) {
		struct vfs_watched_fs *wfs =
			glist_entry(glist, struct vfs_watched_fs, list);

		if (memcmp(&wfs->fsid, fsid, sizeof(*fsid)) == 0) {
			found = vfs_kernel_to_handle(wfs->fs, kernel_fh, fh) ==
				0;
			fs_fsid = wfs->fs->fsid;
			fs_fsid_type = wfs->fs->fsid_type;
			break;
		}
	}

	PTHREAD_MUTEX_unlock(&watch_mutex);

	if (!found) {
		LogFullDebug(COMPONENT_FSAL_UP,
			     "Event on a file system not watched, fsid %x.%x",
			     fsid->__val[0], fsid->__val[1]);
		return;
	}

	/* Once we drop watch_mutex, the file system may be unclaimed and freed,
	 * so look up its export again by fsid.
	 */
	get_fsid_first_export_ref(&fs_fsid, fs_fsid_type, &gsh_export,
				  &fsal_export);

	if (gsh_export == NULL)
		return;

	key.addr = fh->handle_data;
	key.len = fh->handle_len;

	status = fsal_export->up_ops->invalidate(fsal_export->up_ops, &key,
						 FSAL_UP_INVALIDATE_CACHE);

	if (FSAL_IS_ERROR(status))
		LogDebug(COMPONENT_FSAL_UP, "Invalidate failed: %s",
			 fsal_err_txt(status));
	else
		LogFullDebug(COMPONENT_FSAL_UP, "Invalidated an object on %s",
			     fsal_export->root_fs->path);

	put_gsh_export(gsh_export);
}

/**
 * @brief Handle one fanotify event
 *
 * Drops events that Ganesha caused itself. Otherwise invalidates the object,
 * and its directory too if the event changed the directory's entries or was on
 * the directory itself.
 *
 * @param[in] meta  The event
 */
static void handle_event(const struct fanotify_event_metadata *meta)
{
	const char *info = (const char *)meta + meta->metadata_len;
	const char *end = (const char *)meta + meta->event_len;
	const struct fanotify_event_info_fid *obj = NULL, *dir = NULL;

	if (meta->mask & FAN_Q_OVERFLOW) {
		LogWarn(COMPONENT_FSAL_UP,
			"fanotify queue overflowed, changes made outside Ganesha may be served from cache until it expires");
		return;
	}

	LogFullDebug(COMPONENT_FSAL_UP, "Event mask 0x%llx pid %d",
		     (unsigned long long)meta->mask, (int)meta->pid);

	if (meta->pid == getpid())
		return;

	while (info + sizeof(struct fanotify_event_info_header) <= end) {
		const struct fanotify_event_info_fid *fid =
			(const struct fanotify_event_info_fid *)info;

		if (fid->hdr.len < sizeof(*fid) + sizeof(struct file_handle) ||
		    info + fid->hdr.len > end)
			break;

		if (fid->hdr.info_type == FAN_EVENT_INFO_TYPE_FID)
			obj = fid;
		else if (fid->hdr.info_type == FAN_EVENT_INFO_TYPE_DFID)
			dir = fid;

		info += fid->hdr.len;
	}

	if (obj != NULL)
		invalidate_fid((const fsid_t *)&obj->fsid,
			       (const struct file_handle *)obj->handle);

	/* With FAN_REPORT_DIR_FID, an event on a directory itself has only a
	 * DFID record, for the directory.
	 */
	if (dir != NULL &&
	    (obj == NULL || (meta->mask & VFS_FANOTIFY_DIR_EVENTS) != 0))
		invalidate_fid((const fsid_t *)&dir->fsid,
			       (const struct file_handle *)dir->handle);
}

/**
 * @brief Read and handle fanotify events until vfs_fanotify_fini() stops us
 *
 * @param[in] arg  Unused
 *
 * @return NULL.
 */
static void *watch_thread_func(void *arg)
{
	char buf[8192] __attribute__((
		aligned(__alignof__(struct fanotify_event_metadata))));
	struct pollfd fds[2] = { { .fd = fan_fd, .events = POLLIN },
				 { .fd = stop_fd, .events = POLLIN } };

	SetNameFunction("vfs_fanotify");
	rcu_register_thread();

	while (true) {
		const struct fanotify_event_metadata *meta;
		ssize_t len;

		if (poll(fds, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			LogCrit(COMPONENT_FSAL_UP, "poll failed: %s",
				strerror(errno));
			break;
		}

		if (fds[1].revents != 0) {
			rcu_unregister_thread();
			return NULL;
		}

		len = read(fan_fd, buf, sizeof(buf));

		if (len < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			LogCrit(COMPONENT_FSAL_UP,
				"Reading fanotify events failed: %s",
				strerror(errno));
			break;
		}

		for (meta = (const struct fanotify_event_metadata *)buf;
		     FAN_EVENT_OK(meta, len);
		     meta = FAN_EVENT_NEXT(meta, len)) {
			if (meta->vers == FANOTIFY_METADATA_VERSION)
				handle_event(meta);
		}
	}

	PTHREAD_MUTEX_lock(&watch_mutex);
	fanotify_failed = true;
	update_watching();
	PTHREAD_MUTEX_unlock(&watch_mutex);
	LogCrit(COMPONENT_FSAL_UP,
		"Stopped watching for changes made outside Ganesha");

	rcu_unregister_thread();
	return NULL;
}

/**
 * @brief Create the fanotify group and start the thread
 *
 * @note The caller must hold watch_mutex.
 *
 * @return 0 on success, or an errno.
 */
static int start_watching(void)
{
	int rc;

	fan_fd = fanotify_init(FAN_CLASS_NOTIF | FAN_CLOEXEC | FAN_NONBLOCK |
				       FAN_REPORT_FID | FAN_REPORT_DIR_FID,
			       O_RDONLY);

	if (fan_fd < 0)
		return errno;

	stop_fd = eventfd(0, EFD_CLOEXEC);

	if (stop_fd < 0) {
		rc = errno;
		goto close_fan;
	}

	avltree_init(&watched_dirs, watched_dir_cmpf, 0);

	rc = pthread_create(&watch_thread, NULL, watch_thread_func, NULL);

	if (rc != 0)
		goto close_stop;

	thread_running = true;
	return 0;

close_stop:
	close(stop_fd);
	stop_fd = -1;
close_fan:
	close(fan_fd);
	fan_fd = -1;
	return rc;
}

/**
 * @brief Start watching a file system that VFS has claimed
 *
 * Does nothing unless notify_local_changes is set. The first claim creates the
 * fanotify group and starts the thread. If that fails, nothing is watched, and
 * later claims do nothing.
 *
 * @param[in] fs       The file system
 * @param[in] exp      The export claiming it
 * @param[in] root_fd  An fd for its root, to get its f_fsid
 */
void vfs_fanotify_claim(struct fsal_filesystem *fs, struct fsal_export *exp,
			int root_fd)
{
	struct vfs_fsal_module *module =
		container_of(exp->fsal, struct vfs_fsal_module, module);
	struct vfs_watched_fs *wfs;
	struct statfs st;
	int rc;

	if (!module->notify_local_changes)
		return;

	if (fstatfs(root_fd, &st) != 0) {
		LogWarn(COMPONENT_FSAL_UP,
			"Not watching %s for changes: fstatfs failed: %s",
			fs->path, strerror(errno));
		return;
	}

	PTHREAD_MUTEX_lock(&watch_mutex);

	if (fanotify_failed)
		goto out;

	if (!thread_running) {
		rc = start_watching();

		if (rc == EPERM) {
			/* Some container runtimes' default seccomp profiles
			 * refuse fanotify_init() without CAP_SYS_ADMIN.
			 */
			LogWarn(COMPONENT_FSAL_UP,
				"Can not watch for changes made outside Ganesha: fanotify_init not permitted (a seccomp profile must allow it)");
			fanotify_failed = true;
			goto out;
		} else if (rc != 0) {
			LogWarn(COMPONENT_FSAL_UP,
				"Can not watch for changes made outside Ganesha (needs Linux 5.13): %s",
				strerror(rc));
			fanotify_failed = true;
			goto out;
		}
	}

	wfs = gsh_calloc(1, sizeof(*wfs), MEM_COMP_FSAL);
	wfs->fs = fs;
	wfs->fsid = st.f_fsid;
	glist_add_tail(&watched_fs, &wfs->list);

	update_watching();

	LogInfo(COMPONENT_FSAL_UP, "Watching %s (fsid %x.%x) for changes",
		fs->path, st.f_fsid.__val[0], st.f_fsid.__val[1]);

out:
	PTHREAD_MUTEX_unlock(&watch_mutex);
}

/**
 * @brief Stop watching a file system once its last export has unclaimed it
 *
 * @param[in] fs  The file system
 */
void vfs_fanotify_unclaim(struct fsal_filesystem *fs)
{
	struct vfs_watched_fs *wfs;
	struct avltree_node *node, *next;

	PTHREAD_MUTEX_lock(&watch_mutex);

	wfs = find_fs(fs);

	if (wfs == NULL)
		goto out;

	glist_del(&wfs->list);
	gsh_free(wfs, MEM_COMP_FSAL);
	update_watching();

	/* Remove the marks left on this file system now, while its root fd is
	 * still open, so they don't keep it busy and stop it from being
	 * unmounted.
	 */
	for (node = avltree_first(&watched_dirs); node != NULL; node = next) {
		struct vfs_watched_dir *dir =
			avltree_container_of(node, struct vfs_watched_dir,
					     node);

		next = avltree_next(node);

		if (dir->fs != fs)
			continue;

		(void)mark_dir(fs, &dir->fh, FAN_MARK_REMOVE);
		avltree_remove(node, &watched_dirs);
		gsh_free(dir, MEM_COMP_FSAL);
	}

	LogInfo(COMPONENT_FSAL_UP, "No longer watching %s for changes",
		fs->path);

out:
	PTHREAD_MUTEX_unlock(&watch_mutex);
}

/**
 * @brief Watch the directory of a new VFS handle
 *
 * Called for every new VFS handle. Does nothing if the handle isn't a directory
 * or its file system isn't watched. If the directory already has a mark, only
 * counts the handle.
 *
 * @param[in] hdl  The handle
 */
void vfs_fanotify_watch_handle(struct vfs_fsal_obj_handle *hdl)
{
	struct fsal_filesystem *fs = hdl->obj_handle.fs;
	struct vfs_watched_dir key, *dir;
	struct vfs_watched_fs *wfs;
	fsal_errors_t fsal_error;
	bool done;
	int fd, rc;

	if (hdl->obj_handle.type != DIRECTORY ||
	    atomic_fetch_uint32_t(&watching) == 0)
		return;

	memcpy(&key.fh, hdl->handle, sizeof(key.fh));

	PTHREAD_MUTEX_lock(&watch_mutex);
	done = find_fs(fs) == NULL || count_handle(&key, hdl);
	PTHREAD_MUTEX_unlock(&watch_mutex);

	if (done)
		return;

	/* Open the directory without watch_mutex held, since that can wait on
	 * the file system.
	 */
	fd = vfs_open_by_handle(fs, hdl->handle, O_RDONLY | O_DIRECTORY,
				&fsal_error);

	PTHREAD_MUTEX_lock(&watch_mutex);

	/* The file system may have been unclaimed, or another handle for the
	 * directory may have marked it, meanwhile.
	 */
	wfs = find_fs(fs);

	if (wfs == NULL || fanotify_failed || count_handle(&key, hdl))
		goto out;

	if (fd < 0)
		rc = -fd;
	else if (fanotify_mark(fan_fd, FAN_MARK_ADD, VFS_FANOTIFY_EVENTS, fd,
			       NULL) != 0)
		rc = errno;
	else
		rc = 0;

	if (rc != 0) {
		log_mark_failure(wfs, rc);
		goto out;
	}

	dir = gsh_malloc(sizeof(*dir), MEM_COMP_FSAL);
	dir->fs = fs;
	dir->refcount = 1;
	dir->id = next_dir_id++;
	memcpy(&dir->fh, hdl->handle, sizeof(dir->fh));
	avltree_insert(&dir->node, &watched_dirs);
	hdl->fanotify_dir_id = dir->id;

out:
	PTHREAD_MUTEX_unlock(&watch_mutex);

	if (fd >= 0)
		close(fd);
}

/**
 * @brief Stop counting a freed handle against its directory's mark
 *
 * When the last handle for a directory goes, the mark is removed.
 *
 * @param[in] hdl  The handle
 */
void vfs_fanotify_unwatch_handle(struct vfs_fsal_obj_handle *hdl)
{
	struct vfs_watched_dir key, *dir;
	fsal_errors_t fsal_error;
	int fd;

	if (hdl->fanotify_dir_id == 0)
		return;

	memcpy(&key.fh, hdl->handle, sizeof(key.fh));

	PTHREAD_MUTEX_lock(&watch_mutex);

	/* Not found if the file system has been unclaimed, which removed all
	 * its marks
	 */
	dir = find_counted(&key, hdl);

	if (dir != NULL && dir->refcount > 1) {
		dir->refcount--;
		dir = NULL;
	}

	PTHREAD_MUTEX_unlock(&watch_mutex);

	if (dir == NULL)
		return;

	/* If ours is the last handle, the mark must be removed, which needs the
	 * directory open. Open it now, without watch_mutex held. This fails if
	 * the directory has been deleted, but the kernel has already removed
	 * the mark then.
	 */
	fd = vfs_open_by_handle(hdl->obj_handle.fs, hdl->handle,
				O_RDONLY | O_DIRECTORY, &fsal_error);

	PTHREAD_MUTEX_lock(&watch_mutex);

	dir = find_counted(&key, hdl);

	if (dir != NULL && --dir->refcount == 0) {
		if (fd >= 0)
			(void)fanotify_mark(fan_fd, FAN_MARK_REMOVE,
					    VFS_FANOTIFY_EVENTS, fd, NULL);
		avltree_remove(&dir->node, &watched_dirs);
		gsh_free(dir, MEM_COMP_FSAL);
	}

	PTHREAD_MUTEX_unlock(&watch_mutex);

	if (fd >= 0)
		close(fd);
}

/**
 * @brief Stop the thread and close the fanotify group when VFS is unloaded
 */
MODULE_FINI void vfs_fanotify_fini(void)
{
	uint64_t one = 1;

	if (!thread_running)
		return;

	/* If the thread has stopped on its own, join it all the same */
	if (write(stop_fd, &one, sizeof(one)) != sizeof(one) &&
	    !fanotify_failed) {
		LogCrit(COMPONENT_FSAL_UP,
			"Could not stop the fanotify thread: %s",
			strerror(errno));
		return;
	}

	pthread_join(watch_thread, NULL);
	close(stop_fd);
	close(fan_fd);
	thread_running = false;
}

#else /* LINUX && FAN_REPORT_DIR_FID */

void vfs_fanotify_claim(struct fsal_filesystem *fs, struct fsal_export *exp,
			int root_fd)
{
	struct vfs_fsal_module *module =
		container_of(exp->fsal, struct vfs_fsal_module, module);

	if (module->notify_local_changes)
#ifdef LINUX
		LogWarn(COMPONENT_FSAL_UP,
			"notify_local_changes is not supported: Ganesha was built without fanotify support (FAN_REPORT_DIR_FID, Linux 5.9 headers)");
#else
		LogWarn(COMPONENT_FSAL_UP,
			"notify_local_changes is not supported on this platform");
#endif
}

void vfs_fanotify_unclaim(struct fsal_filesystem *fs)
{
}

void vfs_fanotify_watch_handle(struct vfs_fsal_obj_handle *hdl)
{
}

void vfs_fanotify_unwatch_handle(struct vfs_fsal_obj_handle *hdl)
{
}

#endif /* LINUX && FAN_REPORT_DIR_FID */
