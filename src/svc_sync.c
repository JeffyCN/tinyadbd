#include "adb_proto.h"

#define SYNC_OUT_INIT_CAP (128U * 1024U)

static int sync_out_reserve(struct sync_state *sy, size_t extra)
{
	if (sy->out_len + extra <= sy->out_cap)
		return 0;
	size_t new_cap = sy->out_cap ? sy->out_cap * 2 : SYNC_OUT_INIT_CAP;
	while (new_cap < sy->out_len + extra)
		new_cap *= 2;
	uint8_t *nb = (uint8_t *)ta_alloc(new_cap);
	if (!nb)
		return -1;
	if (sy->out_buf) {
		size_t rem = sy->out_len - sy->out_off;
		if (rem > 0)
			memcpy(nb, sy->out_buf + sy->out_off, rem);
		ta_free(sy->out_buf, sy->out_cap);
		sy->out_len = rem;
		sy->out_off = 0;
	}
	sy->out_buf = nb;
	sy->out_cap = new_cap;
	return 0;
}

static int sync_out_append(struct sync_state *sy, const void *data, size_t len)
{
	if (len == 0)
		return 0;
	if (sync_out_reserve(sy, len) < 0)
		return -1;
	memcpy(sy->out_buf + sy->out_len, data, len);
	sy->out_len += len;
	return 0;
}

static void sync_send_fail(struct sync_state *sy, const char *msg)
{
	size_t mlen = ta_strlen(msg);
	struct sync_data_hdr h;
	h.id = ID_FAIL;
	h.size = (uint32_t)mlen;
	(void)sync_out_append(sy, &h, sizeof(h));
	(void)sync_out_append(sy, msg, mlen);
}

static void sync_send_okay(struct sync_state *sy)
{
	struct sync_data_hdr h;
	h.id = ID_OKAY;
	h.size = 0;
	(void)sync_out_append(sy, &h, sizeof(h));
}

/* Report a failed SEND with the recorded errno so the host can tell why */
static void sync_send_write_fail(struct sync_state *sy)
{
	if (sy->write_errno == 0) {
		sync_send_fail(sy, "write failed");
		return;
	}
	if (sy->write_errno == ENOSPC) {
		sync_send_fail(sy, "write failed: no space");
		return;
	}
	char num[16];
	size_t nlen = ta_u32_to_str((uint32_t)sy->write_errno, num);
	static const char pfx[] = "write failed: errno=";
	char msg[sizeof(pfx) - 1 + sizeof(num)];
	memcpy(msg, pfx, sizeof(pfx) - 1);
	memcpy(msg + sizeof(pfx) - 1, num, nlen + 1);
	sync_send_fail(sy, msg);
}

static void mkdir_parents(const char *path)
{
	char tmp[1025];
	ta_strlcpy(tmp, path, sizeof(tmp));
	for (char *p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			(void)ta_mkdir(tmp, 0755);
			*p = '/';
		}
	}
}

struct list_ctx {
	struct sync_state *sy;
	bool v2;
};

static int list_entry_cb(int dirfd, const char *name, void *opaque)
{
	struct list_ctx *ctx = (struct list_ctx *)opaque;
	size_t nlen = ta_strlen(name);

	struct ta_stat st;
	int sr = ta_stat_at(dirfd, name, &st, false);

	if (ctx->v2) {
		struct sync_dent_v2 d2;
		memset(&d2, 0, sizeof(d2));
		d2.id = ID_DENT_V2;
		if (sr == 0) {
			d2.dev = st.dev;
			d2.ino = st.ino;
			d2.mode = st.mode;
			d2.nlink = st.nlink;
			d2.uid = st.uid;
			d2.gid = st.gid;
			d2.size = st.size;
			d2.atime = st.atime;
			d2.mtime = st.mtime;
			d2.ctime = st.ctime;
		} else {
			d2.error = (uint32_t)ta_errno();
		}
		d2.namelen = (uint32_t)nlen;
		if (sync_out_append(ctx->sy, &d2, sizeof(d2)) < 0 ||
		    sync_out_append(ctx->sy, name, nlen) < 0)
			return -1;
	} else {
		struct sync_dent_v1 d1;
		memset(&d1, 0, sizeof(d1));
		d1.id = ID_DENT_V1;
		if (sr == 0) {
			d1.mode = st.mode;
			d1.size = (uint32_t)st.size;
			d1.mtime = (uint32_t)st.mtime;
		}
		d1.namelen = (uint32_t)nlen;
		if (sync_out_append(ctx->sy, &d1, sizeof(d1)) < 0 ||
		    sync_out_append(ctx->sy, name, nlen) < 0)
			return -1;
	}
	return 0;
}

static void sync_pump_out(struct adb_daemon *d, struct adb_stream *s)
{
	struct sync_state *sy = &s->u.sy;
	if (!s->remote_ready)
		return;

	if (sy->out_off < sy->out_len) {
		size_t avail = sy->out_len - sy->out_off;
		ssize_t sent = daemon_send_wrte(d, s, sy->out_buf + sy->out_off, avail);
		if (sent > 0) {
			sy->out_off += (size_t)sent;
			if (sy->out_off == sy->out_len) {
				sy->out_off = 0;
				sy->out_len = 0;
			}
		}
		return;
	}

	if (sy->phase == SYNC_RECV_STREAM && sy->fd >= 0) {
		if (sync_out_reserve(sy, sy->recv_batch ? sy->recv_batch : SYNC_OUT_INIT_CAP) < 0) {
			ta_close(sy->fd);
			sy->fd = -1;
			sy->phase = SYNC_IDLE;
			sync_send_fail(sy, "out of memory");
			sync_pump_out(d, s);
			return;
		}
		/* A 64 KiB record including its sync header keeps a full batch
		 * aligned. One ADB WRTE and OKAY cover the entire batch. */
		const size_t chunk = sy->recv_batch
			? SYNC_DATA_MAX - sizeof(struct sync_data_hdr)
			: SYNC_DATA_MAX;
		for (;;) {
			struct sync_data_hdr h;
			uint8_t *dst = sy->out_buf + sy->out_len;
			ssize_t n;
			do {
				n = ta_read(sy->fd, dst + sizeof(h), chunk);
			} while (n < 0 && ta_errno() == EINTR);

			if (n <= 0) {
				ta_close(sy->fd);
				sy->fd = -1;
				sy->phase = SYNC_IDLE;
				if (n == 0) {
					h.id = ID_DONE;
					h.size = 0;
					(void)sync_out_append(sy, &h, sizeof(h));
				} else {
					sync_send_fail(sy, "read failed");
				}
				break;
			}
			h.id = ID_DATA;
			h.size = (uint32_t)n;
			memcpy(dst, &h, sizeof(h));
			sy->out_len += sizeof(h) + (size_t)n;
			if (!sy->recv_batch || (size_t)n < chunk ||
			    sy->out_len >= sy->recv_batch)
				break;
		}
		sync_pump_out(d, s);
		return;
	}

	if (sy->close_after_flush)
		daemon_close_stream(d, s);
}

static void sync_exec_path_req(struct adb_daemon *d, struct adb_stream *s)
{
	struct sync_state *sy = &s->u.sy;
	sy->path[sy->path_len] = '\0';

	if (sy->req_id == ID_LSTAT_V1) {
		struct ta_stat st;
		struct sync_stat_v1 r;
		memset(&r, 0, sizeof(r));
		r.id = ID_LSTAT_V1;
		if (ta_stat(sy->path, &st, false) == 0) {
			r.mode = st.mode;
			r.size = (uint32_t)st.size;
			r.mtime = (uint32_t)st.mtime;
		}
		(void)sync_out_append(sy, &r, sizeof(r));
		sy->phase = SYNC_IDLE;
	} else if (sy->req_id == ID_STAT_V2 || sy->req_id == ID_LSTAT_V2) {
		struct ta_stat st;
		struct sync_stat_v2 r;
		memset(&r, 0, sizeof(r));
		r.id = sy->req_id;
		if (ta_stat(sy->path, &st, sy->req_id == ID_STAT_V2) == 0) {
			r.dev = st.dev;
			r.ino = st.ino;
			r.mode = st.mode;
			r.nlink = st.nlink;
			r.uid = st.uid;
			r.gid = st.gid;
			r.size = st.size;
			r.atime = st.atime;
			r.mtime = st.mtime;
			r.ctime = st.ctime;
		} else {
			r.error = (uint32_t)ta_errno();
		}
		(void)sync_out_append(sy, &r, sizeof(r));
		sy->phase = SYNC_IDLE;
	} else if (sy->req_id == ID_LIST_V1 || sy->req_id == ID_LIST_V2) {
		bool v2 = (sy->req_id == ID_LIST_V2);
		struct list_ctx lctx = {
			.sy = sy,
			.v2 = v2,
		};
		(void)ta_list_dir(sy->path, list_entry_cb, &lctx);
		if (v2) {
			struct sync_dent_v2 end;
			memset(&end, 0, sizeof(end));
			end.id = ID_DONE;
			(void)sync_out_append(sy, &end, sizeof(end));
		} else {
			struct sync_dent_v1 end;
			memset(&end, 0, sizeof(end));
			end.id = ID_DONE;
			(void)sync_out_append(sy, &end, sizeof(end));
		}
		sy->phase = SYNC_IDLE;
	} else if (sy->req_id == ID_RECV_V1) {
		sy->fd = ta_open(sy->path, O_RDONLY | O_CLOEXEC, 0);
		if (sy->fd < 0) {
			sync_send_fail(sy, "open failed");
			sy->phase = SYNC_IDLE;
		} else {
			struct ta_stat st;
			/* Never read ahead on streams. Grow only for larger files,
			 * respecting the negotiated limit and the allocator's size classes. */
			sy->recv_batch = 0;
			if (daemon_is_usb(d) && daemon_max_payload(d) >= SYNC_OUT_INIT_CAP &&
			    ta_stat_at(sy->fd, NULL, &st, true) == 0 &&
			    S_ISREG(st.mode) && st.size > SYNC_DATA_MAX) {
				sy->recv_batch = SYNC_OUT_INIT_CAP;
				while (sy->recv_batch < st.size &&
				       sy->recv_batch <= daemon_max_payload(d) / 2)
					sy->recv_batch *= 2;
			}
			sy->phase = SYNC_RECV_STREAM;
		}
	} else if (sy->req_id == ID_SEND_V1) {
		/* Format: "<path>,<decimal_mode>" */
		char *comma = (char *)ta_strrchr(sy->path, ',');
		sy->file_mode = 0644;
		if (comma) {
			*comma = '\0';
			sy->file_mode = (uint32_t)ta_atoi(comma + 1);
		}
		mkdir_parents(sy->path);
		sy->is_symlink = S_ISLNK(sy->file_mode);
		sy->link_len = 0;
		sy->fd = -1;
		sy->write_errno = 0;
		if (!sy->is_symlink) {
			(void)ta_unlink(sy->path);
			mode_t perm = (sy->file_mode & 0777) ? (sy->file_mode & 0777) : 0644;
			sy->fd = ta_open(sy->path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, perm);
			if (sy->fd < 0)
				sy->write_errno = ta_errno();
		}
		sy->hdr_have = 0;
		sy->data_rem = 0;
		sy->phase = SYNC_SEND_HDR;
	} else {
		sync_send_fail(sy, "unsupported sync command");
		sy->phase = SYNC_IDLE;
	}

	sync_pump_out(d, s);
}

int svc_sync_open(struct adb_daemon *d, struct adb_stream *s)
{
	(void)d;
	struct sync_state *sy = &s->u.sy;
	memset(sy, 0, sizeof(*sy));
	sy->fd = -1;
	sy->phase = SYNC_IDLE;
	return 0;
}

void svc_sync_on_wrte(struct adb_daemon *d, struct adb_stream *s,
		      const uint8_t *data, size_t len)
{
	struct sync_state *sy = &s->u.sy;
	size_t off = 0;

	while (off < len) {
		if (sy->phase == SYNC_IDLE) {
			size_t need = 8 - sy->hdr_have;
			size_t take = (len - off) < need ? (len - off) : need;
			memcpy(sy->hdr_buf + sy->hdr_have, data + off, take);
			sy->hdr_have += take;
			off += take;
			if (sy->hdr_have < 8)
				break;
			struct sync_req req;
			memcpy(&req, sy->hdr_buf, 8);
			sy->hdr_have = 0;

			if (req.id == ID_QUIT) {
				sy->close_after_flush = true;
				sync_pump_out(d, s);
				return;
			}
			if (req.path_len > 1024) {
				sync_send_fail(sy, "path too long");
				sync_pump_out(d, s);
				return;
			}
			sy->req_id = req.id;
			sy->path_len = req.path_len;
			sy->path_have = 0;
			sy->phase = SYNC_READ_PATH;
			if (sy->path_len == 0)
				sync_exec_path_req(d, s);
		} else if (sy->phase == SYNC_READ_PATH) {
			size_t need = sy->path_len - sy->path_have;
			size_t take = (len - off) < need ? (len - off) : need;
			memcpy(sy->path + sy->path_have, data + off, take);
			sy->path_have += take;
			off += take;
			if (sy->path_have == sy->path_len)
				sync_exec_path_req(d, s);
		} else if (sy->phase == SYNC_SEND_HDR) {
			size_t need = 8 - sy->hdr_have;
			size_t take = (len - off) < need ? (len - off) : need;
			memcpy(sy->hdr_buf + sy->hdr_have, data + off, take);
			sy->hdr_have += take;
			off += take;
			if (sy->hdr_have < 8)
				break;
			struct sync_data_hdr h;
			memcpy(&h, sy->hdr_buf, 8);
			sy->hdr_have = 0;

			if (h.id == ID_DATA) {
				sy->data_rem = h.size;
				if (sy->data_rem > 0)
					sy->phase = SYNC_SEND_DATA;
			} else if (h.id == ID_DONE) {
				bool ok = true;
				if (sy->is_symlink) {
					if (sy->link_len >= sizeof(sy->link_target)) {
						ok = false;
					} else {
						sy->link_target[sy->link_len] = '\0';
						(void)ta_unlink(sy->path);
						if (ta_symlink(sy->link_target, sy->path) < 0) {
							sy->write_errno = ta_errno();
							ok = false;
						}
					}
				} else if (sy->fd >= 0) {
					mode_t perm = sy->file_mode & 0777;
					if (perm)
						(void)ta_fchmod(sy->fd, perm);
					if (ta_close(sy->fd) < 0) {
						sy->write_errno = ta_errno();
						sy->fd = -1;
						(void)ta_unlink(sy->path);
						ok = false;
					} else {
						sy->fd = -1;
						if (h.size > 0)
							(void)ta_utime_sec(sy->path, (int64_t)h.size);
					}
				} else {
					ok = false;
				}
				if (ok)
					sync_send_okay(sy);
				else
					sync_send_write_fail(sy);
				sy->phase = SYNC_IDLE;
				sync_pump_out(d, s);
			} else {
				if (sy->fd >= 0) {
					ta_close(sy->fd);
					sy->fd = -1;
					(void)ta_unlink(sy->path);
				}
				sync_send_fail(sy, "protocol error");
				sy->phase = SYNC_IDLE;
				sync_pump_out(d, s);
				return;
			}
		} else if (sy->phase == SYNC_SEND_DATA) {
			size_t take = (len - off) < sy->data_rem ? (len - off) : sy->data_rem;
			if (sy->is_symlink) {
				if (take >= sizeof(sy->link_target) - sy->link_len) {
					sy->link_len = sizeof(sy->link_target);
				} else if (take > 0) {
					memcpy(sy->link_target + sy->link_len, data + off, take);
					sy->link_len += take;
				}
			} else if (sy->fd >= 0) {
				if (ta_write_all(sy->fd, data + off, take) < 0) {
					sy->write_errno = ta_errno();
					ta_close(sy->fd);
					sy->fd = -1;
					(void)ta_unlink(sy->path);
				}
			}
			off += take;
			sy->data_rem -= (uint32_t)take;
			if (sy->data_rem == 0)
				sy->phase = SYNC_SEND_HDR;
		} else {
			/* Unexpected input during RECV; ignore */
			break;
		}
	}
}

void svc_sync_on_okay(struct adb_daemon *d, struct adb_stream *s)
{
	sync_pump_out(d, s);
}

void svc_sync_close(struct adb_stream *s)
{
	struct sync_state *sy = &s->u.sy;
	if (sy->fd >= 0) {
		bool partial = (sy->phase == SYNC_SEND_HDR ||
				sy->phase == SYNC_SEND_DATA);
		ta_close(sy->fd);
		sy->fd = -1;
		if (partial)
			(void)ta_unlink(sy->path);
	}
	if (sy->out_buf) {
		ta_free(sy->out_buf, sy->out_cap);
		sy->out_buf = NULL;
		sy->out_cap = 0;
		sy->out_len = 0;
		sy->out_off = 0;
	}
}
