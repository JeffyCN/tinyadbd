#include "transport.h"

int transport_tcp_init(struct adb_transport *t, uint16_t port)
{
	t->is_usb = false;
	t->ep0 = t->ep1 = t->ep2 = -1;
	t->usb_reader_pid = -1;
	t->rx_fd = t->tx_fd = -1;
	t->listen_fd = ta_tcp_listen(port);
	return t->listen_fd < 0 ? -1 : 0;
}

int transport_tcp_wait_conn(struct adb_transport *t)
{
	for (;;) {
		int cfd = ta_accept(t->listen_fd);
		if (cfd < 0) {
			if (ta_errno() == EINTR)
				continue;
			ta_sleep_ms(200);
			continue;
		}
		ta_tcp_set_nodelay(cfd);
		t->rx_fd = cfd;
		t->tx_fd = cfd;
		return 0;
	}
}

void transport_tcp_drop_conn(struct adb_transport *t)
{
	if (t->rx_fd >= 0) {
		ta_close(t->rx_fd);
		t->rx_fd = -1;
		t->tx_fd = -1;
	}
}
