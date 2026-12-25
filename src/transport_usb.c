#include "transport.h"
#include <linux/usb/functionfs.h>

#define USB_FFS_ADB_EP0 "/dev/usb-ffs/adb/ep0"
#define USB_FFS_ADB_OUT "/dev/usb-ffs/adb/ep1"
#define USB_FFS_ADB_IN  "/dev/usb-ffs/adb/ep2"

#define ADB_CLASS    0xff
#define ADB_SUBCLASS 0x42
#define ADB_PROTOCOL 0x01

#define MAX_PACKET_SIZE_FS 64
#define MAX_PACKET_SIZE_HS 512
#define MAX_PACKET_SIZE_SS 1024
#define USB_FFS_BULK_SIZE  16384
#define USB_RX_DEPTH       16
#define USB_TX_SIZE        (256U * 1024U)

#ifdef __riscv
#define ADB_SS_MAX_BURST 2
#else
#define ADB_SS_MAX_BURST 4
#endif

#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define LE16(x) ((uint16_t)(x))
#define LE32(x) ((uint32_t)(x))
#else
#define LE16(x) __builtin_bswap16((uint16_t)(x))
#define LE32(x) __builtin_bswap32((uint32_t)(x))
#endif

struct __attribute__((packed)) func_desc {
	struct usb_interface_descriptor intf;
	struct usb_endpoint_descriptor_no_audio source;
	struct usb_endpoint_descriptor_no_audio sink;
};

struct __attribute__((packed)) ss_func_desc {
	struct usb_interface_descriptor intf;
	struct usb_endpoint_descriptor_no_audio source;
	struct usb_ss_ep_comp_descriptor source_comp;
	struct usb_endpoint_descriptor_no_audio sink;
	struct usb_ss_ep_comp_descriptor sink_comp;
};

struct __attribute__((packed)) desc_v1 {
	struct usb_functionfs_descs_head_v1 {
		uint32_t magic;
		uint32_t length;
		uint32_t fs_count;
		uint32_t hs_count;
	} header;
	struct func_desc fs_descs;
	struct func_desc hs_descs;
};

struct __attribute__((packed)) desc_v2 {
	struct usb_functionfs_descs_head_v2 header;
	uint32_t fs_count;
	uint32_t hs_count;
	uint32_t ss_count;
	struct func_desc fs_descs;
	struct func_desc hs_descs;
	struct ss_func_desc ss_descs;
};

#define STR_INTERFACE "ADB Interface"

static const struct __attribute__((packed)) {
	struct usb_functionfs_strings_head header;
	struct __attribute__((packed)) {
		uint16_t code;
		char str1[sizeof(STR_INTERFACE)];
	} lang0;
} ffs_strings = {
	.header = {
		.magic = LE32(FUNCTIONFS_STRINGS_MAGIC),
		.length = LE32(sizeof(ffs_strings)),
		.str_count = LE32(1),
		.lang_count = LE32(1),
	},
	.lang0 = {
		.code = LE16(0x0409),
		.str1 = STR_INTERFACE,
	},
};

static void fill_descs(struct desc_v2 *v2)
{
	memset(v2, 0, sizeof(*v2));
	v2->header.magic = LE32(FUNCTIONFS_DESCRIPTORS_MAGIC_V2);
	v2->header.length = LE32(sizeof(*v2));
	v2->header.flags = LE32(FUNCTIONFS_HAS_FS_DESC | FUNCTIONFS_HAS_HS_DESC |
				FUNCTIONFS_HAS_SS_DESC);
	v2->fs_count = LE32(3);
	v2->hs_count = LE32(3);
	v2->ss_count = LE32(5);

	/* Full-speed */
	v2->fs_descs.intf.bLength = sizeof(v2->fs_descs.intf);
	v2->fs_descs.intf.bDescriptorType = USB_DT_INTERFACE;
	v2->fs_descs.intf.bNumEndpoints = 2;
	v2->fs_descs.intf.bInterfaceClass = ADB_CLASS;
	v2->fs_descs.intf.bInterfaceSubClass = ADB_SUBCLASS;
	v2->fs_descs.intf.bInterfaceProtocol = ADB_PROTOCOL;
	v2->fs_descs.intf.iInterface = 1;

	v2->fs_descs.source.bLength = sizeof(v2->fs_descs.source);
	v2->fs_descs.source.bDescriptorType = USB_DT_ENDPOINT;
	v2->fs_descs.source.bEndpointAddress = 1 | USB_DIR_OUT;
	v2->fs_descs.source.bmAttributes = USB_ENDPOINT_XFER_BULK;
	v2->fs_descs.source.wMaxPacketSize = LE16(MAX_PACKET_SIZE_FS);

	v2->fs_descs.sink.bLength = sizeof(v2->fs_descs.sink);
	v2->fs_descs.sink.bDescriptorType = USB_DT_ENDPOINT;
	v2->fs_descs.sink.bEndpointAddress = 2 | USB_DIR_IN;
	v2->fs_descs.sink.bmAttributes = USB_ENDPOINT_XFER_BULK;
	v2->fs_descs.sink.wMaxPacketSize = LE16(MAX_PACKET_SIZE_FS);

	/* High-speed */
	v2->hs_descs = v2->fs_descs;
	v2->hs_descs.source.wMaxPacketSize = LE16(MAX_PACKET_SIZE_HS);
	v2->hs_descs.sink.wMaxPacketSize = LE16(MAX_PACKET_SIZE_HS);

	/* SuperSpeed */
	v2->ss_descs.intf = v2->fs_descs.intf;
	v2->ss_descs.source = v2->fs_descs.source;
	v2->ss_descs.source.wMaxPacketSize = LE16(MAX_PACKET_SIZE_SS);
	v2->ss_descs.source_comp.bLength = sizeof(v2->ss_descs.source_comp);
	v2->ss_descs.source_comp.bDescriptorType = USB_DT_SS_ENDPOINT_COMP;
	v2->ss_descs.source_comp.bMaxBurst = ADB_SS_MAX_BURST;

	v2->ss_descs.sink = v2->fs_descs.sink;
	v2->ss_descs.sink.wMaxPacketSize = LE16(MAX_PACKET_SIZE_SS);
	v2->ss_descs.sink_comp.bLength = sizeof(v2->ss_descs.sink_comp);
	v2->ss_descs.sink_comp.bDescriptorType = USB_DT_SS_ENDPOINT_COMP;
	v2->ss_descs.sink_comp.bMaxBurst = ADB_SS_MAX_BURST;
}

static int open_ep0(void)
{
	int fd = ta_open(USB_FFS_ADB_EP0, O_RDWR | O_CLOEXEC, 0);
	if (fd < 0)
		return -1;

	struct desc_v2 v2;
	fill_descs(&v2);
	if (ta_write(fd, &v2, sizeof(v2)) < 0) {
		struct desc_v1 v1;
		memset(&v1, 0, sizeof(v1));
		v1.header.magic = LE32(FUNCTIONFS_DESCRIPTORS_MAGIC);
		v1.header.length = LE32(sizeof(v1));
		v1.header.fs_count = LE32(3);
		v1.header.hs_count = LE32(3);
		v1.fs_descs = v2.fs_descs;
		v1.hs_descs = v2.hs_descs;
		if (ta_write(fd, &v1, sizeof(v1)) < 0) {
			ta_close(fd);
			return -1;
		}
	}

	if (ta_write(fd, &ffs_strings, sizeof(ffs_strings)) < 0) {
		ta_close(fd);
		return -1;
	}
	return fd;
}

int transport_usb_init(struct adb_transport *t)
{
	t->is_usb = true;
	t->ep0 = -1;
	t->ep1 = -1;
	t->ep2 = -1;
	t->usb_reader_pid = -1;
	t->rx_fd = -1;
	t->tx_fd = -1;
	return 0;
}

#ifdef TINYADBD_USB_AIO
/*
 * Keep OUT requests in flight while the reader copies completed bytes to
 * the pipe. Keep the original request size: an exact multiple of 16 KiB
 * must not require an extra short packet to wake a larger blocking read.
 * Only the reader child owns this context. On disconnect it exits, so no
 * request or buffer can be shared with a subsequent connection.
 */
static void usb_queue_reads(int ep, int pipe_fd)
{
	struct iocb cb[USB_RX_DEPTH] = {0};
	int ready[USB_RX_DEPTH];
	aio_context_t ctx = 0;
	unsigned head = 0, count = 0;
	bool drain = false;
	const size_t bytes = USB_RX_DEPTH * USB_FFS_BULK_SIZE;
	uint8_t *buf = ta_alloc(bytes);
	if (!buf)
		return;
	if (ta_io_setup(USB_RX_DEPTH, &ctx) < 0) {
		ta_free(buf, bytes);
		return;
	}

	for (;;) {
		while (!drain && count < USB_RX_DEPTH) {
			unsigned i = (head + count) % USB_RX_DEPTH;
			cb[i].aio_data = i;
			cb[i].aio_lio_opcode = IOCB_CMD_PREAD;
			cb[i].aio_fildes = ep;
			cb[i].aio_buf = (uintptr_t)(buf + i * USB_FFS_BULK_SIZE);
			cb[i].aio_nbytes = USB_FFS_BULK_SIZE;
			ready[i] = -1;
			int rc = ta_io_submit(ctx, &cb[i]);
			if (rc != 1) {
				if (rc < 0 && ta_errno() == EINTR)
					continue;
				break;
			}
			count++;
		}
		/* Fall back only when no submitted read can consume more bytes. */
		if (!count)
			break;

		/* FunctionFS completions can reach userspace out of order. */
		while (ready[head] < 0) {
			struct io_event ev;
			int rc = ta_io_wait(ctx, &ev);
			if (rc != 1) {
				if (!rc || ta_errno() == EINTR)
					continue;
				ta_exit(1);
			}
			/* A backend may reject AIO at completion rather than submit. */
			if (ev.res == -EINVAL || ev.res == -EOPNOTSUPP || ev.res == -ENOSYS) {
				drain = true;
				ev.res = 0;
			}
			if (ev.data >= USB_RX_DEPTH || ev.res < 0 || ev.res > USB_FFS_BULK_SIZE)
				ta_exit(1);
			ready[ev.data] = (int)ev.res;
		}
		if (ready[head] && ta_write_all(pipe_fd, buf + head * USB_FFS_BULK_SIZE,
					       (size_t)ready[head]) < 0)
			ta_exit(1);
		head = (head + 1) % USB_RX_DEPTH;
		count--;
	}

	ta_io_destroy(ctx);
	ta_free(buf, bytes);
}
#endif

int transport_usb_wait_conn(struct adb_transport *t)
{
	for (;;) {
		if (t->ep0 < 0) {
			t->ep0 = open_ep0();
			if (t->ep0 < 0) {
				ta_sleep_ms(500);
				continue;
			}
		}

		t->ep1 = ta_open(USB_FFS_ADB_OUT, O_RDONLY | O_CLOEXEC, 0);
		if (t->ep1 < 0) {
			ta_close(t->ep0);
			t->ep0 = -1;
			ta_sleep_ms(500);
			continue;
		}

		t->ep2 = ta_open(USB_FFS_ADB_IN, O_WRONLY | O_CLOEXEC, 0);
		if (t->ep2 < 0) {
			ta_close(t->ep1);
			t->ep1 = -1;
			ta_close(t->ep0);
			t->ep0 = -1;
			ta_sleep_ms(500);
			continue;
		}

		int pfd[2];
		if (ta_pipe(pfd) < 0) {
			ta_close(t->ep1);
			ta_close(t->ep2);
			t->ep1 = t->ep2 = -1;
			ta_sleep_ms(500);
			continue;
		}

		pid_t pid = ta_fork();
		if (pid < 0) {
			ta_close(pfd[0]);
			ta_close(pfd[1]);
			ta_close(t->ep1);
			ta_close(t->ep2);
			t->ep1 = t->ep2 = -1;
			ta_sleep_ms(500);
			continue;
		}

		if (pid == 0) {
			/* Helper child: bridge blocking FunctionFS ep1 reads to pipe */
			ta_close(pfd[0]);
			ta_close(t->ep0);
			ta_close(t->ep2);
#ifdef TINYADBD_USB_AIO
			usb_queue_reads(t->ep1, pfd[1]);
#endif
			uint8_t *buf = (uint8_t *)ta_alloc(USB_FFS_BULK_SIZE);
			if (!buf)
				ta_exit(1);
			for (;;) {
				ssize_t n = ta_read(t->ep1, buf, USB_FFS_BULK_SIZE);
				if (n == 0)
					continue; /* Skip USB ZLP */
				if (n < 0) {
					if (ta_errno() == EINTR)
						continue;
					break;
				}
				if (ta_write_all(pfd[1], buf, (size_t)n) < 0)
					break;
			}
			ta_exit(0);
		}

		ta_close(pfd[1]);
		ta_close(t->ep1);
		t->ep1 = -1;
		t->usb_reader_pid = pid;
		t->rx_fd = pfd[0];
		t->tx_fd = t->ep2;
		return 0;
	}
}

void transport_usb_drop_conn(struct adb_transport *t)
{
	if (t->rx_fd >= 0) {
		ta_close(t->rx_fd);
		t->rx_fd = -1;
	}
	if (t->ep2 >= 0) {
		ta_close(t->ep2);
		t->ep2 = -1;
	}
	t->tx_fd = -1;
	if (t->usb_reader_pid > 0) {
		ta_kill(t->usb_reader_pid, SIGKILL);
		int status = 0;
		ta_waitpid(t->usb_reader_pid, &status, 0);
		t->usb_reader_pid = -1;
	}
}

int transport_write_pkt(struct adb_transport *t, const struct adb_msg *hdr,
			const void *payload)
{
	if (t->tx_fd < 0)
		return -1;
	if (ta_write_all(t->tx_fd, hdr, sizeof(*hdr)) < 0)
		return -1;
	if (hdr->data_length == 0)
		return 0;

	const uint8_t *p = (const uint8_t *)payload;
	size_t rem = hdr->data_length;
	if (t->is_usb) {
		size_t limit = USB_TX_SIZE;
		while (rem > 0) {
			size_t chunk = rem > limit ? limit : rem;
			ssize_t n = ta_write(t->tx_fd, p, chunk);
			if (n < 0) {
				if (ta_errno() == EINTR)
					continue;
				/* Some controllers cannot allocate a large request. */
				if (chunk > USB_FFS_BULK_SIZE &&
				    (ta_errno() == ENOMEM || ta_errno() == EINVAL ||
				     ta_errno() == EMSGSIZE)) {
					limit = USB_FFS_BULK_SIZE;
					continue;
				}
				return -1;
			}
			if (!n)
				return -1;
			p += n;
			rem -= (size_t)n;
		}
		return 0;
	}
	return ta_write_all(t->tx_fd, p, rem);
}
