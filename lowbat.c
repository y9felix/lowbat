#define _GNU_SOURCE

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "config.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#ifndef VERSION
#define VERSION "1.0.1"
#endif

#define LEVEL_NONE 101

struct client {
	struct wl_compositor *comp;
	struct wl_shm *shm;
	struct zwlr_layer_shell_v1 *shell;
	struct wl_seat *seat;
	struct wl_pointer *ptr;
	struct wl_keyboard *kbd;
	struct wl_surface *surf;
	struct wl_buffer *buf;
	int grab_kbd;
	int done;
};

const struct wl_interface xdg_popup_interface;

static const uint8_t glyphs[128][7] = {
	['0'] = { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E },
	['1'] = { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E },
	['2'] = { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F },
	['3'] = { 0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E },
	['4'] = { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 },
	['5'] = { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E },
	['6'] = { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E },
	['7'] = { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },
	['8'] = { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E },
	['9'] = { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C },
	['%'] = { 0x19, 0x1A, 0x02, 0x04, 0x08, 0x0B, 0x13 },
	['A'] = { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 },
	['B'] = { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E },
	['C'] = { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E },
	['E'] = { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F },
	['G'] = { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F },
	['H'] = { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 },
	['I'] = { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E },
	['L'] = { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F },
	['N'] = { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 },
	['O'] = { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E },
	['P'] = { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 },
	['R'] = { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 },
	['T'] = { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 },
	['U'] = { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E },
	['W'] = { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11 },
	['Y'] = { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 }
};

static void
fill_rect(uint32_t *px, int w, int h, int x, int y, int rw, int rh, uint32_t col)
{
	int i, j;
	int x0, x1, y0, y1;

	x0 = x < 0 ? 0 : x;
	y0 = y < 0 ? 0 : y;
	x1 = x + rw > w ? w : x + rw;
	y1 = y + rh > h ? h : y + rh;
	for (j = y0; j < y1; j++) {
		for (i = x0; i < x1; i++)
			px[j * w + i] = col;
	}
}

static void
draw_glyph(uint32_t *px, int w, int h, int x, int y, int sc, uint32_t col, const uint8_t *rows)
{
	int c, i, r;

	for (i = 0; i < 35; i++) {
		r = i / 5;
		c = i % 5;
		if (rows[r] & (0x10 >> c))
			fill_rect(px, w, h, x + c * sc, y + r * sc, sc, sc, col);
	}
}

static void
draw_text(uint32_t *px, int w, int h, int cx, int y, const char *s, int sc, uint32_t col)
{
	unsigned int ch;
	int x;

	x = cx - ((int)strlen(s) * 6 * sc - sc) / 2;
	for (; *s != '\0'; s++, x += 6 * sc) {
		ch = (unsigned char)*s;
		if (ch < sizeof(glyphs) / sizeof(*glyphs))
			draw_glyph(px, w, h, x, y, sc, col, glyphs[ch]);
	}
}

static void
render_popup(uint32_t *px, int w, int h, int cap, int scale)
{
	char pct[16];
	int b, cx;
	uint32_t col;

	b = BORDER_WIDTH * scale;
	cx = w / 2;
	col = cap <= LEVEL_CRIT ? COLOR_CRIT_ACCENT : COLOR_LOW_ACCENT;
	fill_rect(px, w, h, 0, 0, w, h, col);
	fill_rect(px, w, h, b, b, w - 2 * b, h - 2 * b, COLOR_BG);
	draw_text(px, w, h, cx, Y_TITLE * scale, cap <= LEVEL_CRIT ? MSG_CRITICAL : MSG_LOW, SCALE_TITLE * scale, COLOR_TEXT);
	snprintf(pct, sizeof(pct), "%d%%", cap);
	draw_text(px, w, h, cx, Y_PERCENT * scale, pct, SCALE_PERCENT * scale, col);
	draw_text(px, w, h, cx, Y_ACTION * scale, MSG_ACTION, SCALE_ACTION * scale, COLOR_TEXT);
}

static int
read_sysfs(const char *sub, char *buf, size_t sz)
{
	char path[PATH_MAX];
	int fd;
	ssize_t n;

	if (sz == 0 || snprintf(path, sizeof(path), "%s/%s", BAT_PATH, sub) >= (int)sizeof(path))
		return -1;
	if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0)
		return -1;
	while ((n = read(fd, buf, sz - 1)) < 0 && errno == EINTR)
		continue;
	close(fd);
	if (n <= 0)
		return -1;
	while (n > 0 && buf[n - 1] == '\n')
		n--;
	buf[n] = '\0';
	return 0;
}

static int
read_battery(int *cap, int *dis)
{
	char buf[16];
	char *end;
	long val;

	if (read_sysfs("status", buf, sizeof(buf)) < 0)
		return -1;
	*dis = strcmp(buf, "Discharging") == 0;
	if (!*dis) {
		*cap = -1;
		return 0;
	}
	if (read_sysfs("capacity", buf, sizeof(buf)) < 0)
		return -1;
	errno = 0;
	val = strtol(buf, &end, 10);
	if (end == buf || *end != '\0' || errno != 0 || val < 0 || val > 100)
		return -1;
	*cap = (int)val;
	return 0;
}

static void
kb_keymap(void *data, struct wl_keyboard *kbd, uint32_t fmt, int32_t fd, uint32_t sz)
{
	(void)data;
	(void)kbd;
	(void)fmt;
	(void)sz;
	close(fd);
}

static void
kb_enter(void *data, struct wl_keyboard *kbd, uint32_t serial, struct wl_surface *surf, struct wl_array *keys)
{
	(void)data;
	(void)kbd;
	(void)serial;
	(void)surf;
	(void)keys;
}

static void
kb_leave(void *data, struct wl_keyboard *kbd, uint32_t serial, struct wl_surface *surf)
{
	(void)data;
	(void)kbd;
	(void)serial;
	(void)surf;
}

static void
kb_key(void *data, struct wl_keyboard *kbd, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
	struct client *c;

	(void)kbd;
	(void)serial;
	(void)time;
	(void)key;
	c = data;
	if (state)
		c->done = 1;
}

static void
kb_modifiers(void *data, struct wl_keyboard *kbd, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t grp)
{
	(void)data;
	(void)kbd;
	(void)serial;
	(void)dep;
	(void)lat;
	(void)lck;
	(void)grp;
}

static void
ptr_enter(void *data, struct wl_pointer *ptr, uint32_t serial, struct wl_surface *surf, wl_fixed_t sx, wl_fixed_t sy)
{
	(void)data;
	(void)ptr;
	(void)serial;
	(void)surf;
	(void)sx;
	(void)sy;
}

static void
ptr_leave(void *data, struct wl_pointer *ptr, uint32_t serial, struct wl_surface *surf)
{
	(void)data;
	(void)ptr;
	(void)serial;
	(void)surf;
}

static void
ptr_motion(void *data, struct wl_pointer *ptr, uint32_t time, wl_fixed_t sx, wl_fixed_t sy)
{
	(void)data;
	(void)ptr;
	(void)time;
	(void)sx;
	(void)sy;
}

static void
ptr_button(void *data, struct wl_pointer *ptr, uint32_t serial, uint32_t time, uint32_t btn, uint32_t state)
{
	struct client *c;

	(void)ptr;
	(void)serial;
	(void)time;
	(void)btn;
	c = data;
	if (state)
		c->done = 1;
}

static void
ptr_axis(void *data, struct wl_pointer *ptr, uint32_t time, uint32_t axis, wl_fixed_t val)
{
	(void)data;
	(void)ptr;
	(void)time;
	(void)axis;
	(void)val;
}

static void
seat_caps(void *data, struct wl_seat *seat, uint32_t caps)
{
	struct client *c;
	static const struct wl_pointer_listener ptr_listener = {
		.enter = ptr_enter,
		.leave = ptr_leave,
		.motion = ptr_motion,
		.button = ptr_button,
		.axis = ptr_axis
	};
	static const struct wl_keyboard_listener kb_listener = {
		.keymap = kb_keymap,
		.enter = kb_enter,
		.leave = kb_leave,
		.key = kb_key,
		.modifiers = kb_modifiers
	};

	c = data;
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !c->ptr) {
		if ((c->ptr = wl_seat_get_pointer(seat)))
			wl_pointer_add_listener(c->ptr, &ptr_listener, c);
	} else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && c->ptr) {
		wl_pointer_destroy(c->ptr);
		c->ptr = NULL;
	}
	if (!c->grab_kbd)
		return;
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !c->kbd) {
		if ((c->kbd = wl_seat_get_keyboard(seat)))
			wl_keyboard_add_listener(c->kbd, &kb_listener, c);
	} else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && c->kbd) {
		wl_keyboard_destroy(c->kbd);
		c->kbd = NULL;
	}
}

static void
seat_name(void *data, struct wl_seat *seat, const char *name)
{
	(void)data;
	(void)seat;
	(void)name;
}

static void
reg_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
	struct client *c;
	static const struct wl_seat_listener seat_listener = {
		.capabilities = seat_caps,
		.name = seat_name
	};

	(void)ver;
	c = data;
	if (strcmp(iface, wl_compositor_interface.name) == 0) {
		c->comp = wl_registry_bind(reg, name, &wl_compositor_interface, 1);
	} else if (strcmp(iface, wl_shm_interface.name) == 0) {
		c->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
	} else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
		c->shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
	} else if (strcmp(iface, wl_seat_interface.name) == 0 && !c->seat) {
		if ((c->seat = wl_registry_bind(reg, name, &wl_seat_interface, 1)))
			wl_seat_add_listener(c->seat, &seat_listener, c);
	}
}

static void
reg_remove(void *data, struct wl_registry *reg, uint32_t name)
{
	(void)data;
	(void)reg;
	(void)name;
}

static void
ls_configure(void *data, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h)
{
	struct client *c;

	(void)w;
	(void)h;
	c = data;
	zwlr_layer_surface_v1_ack_configure(ls, serial);
	wl_surface_attach(c->surf, c->buf, 0, 0);
	wl_surface_commit(c->surf);
}

static void
ls_closed(void *data, struct zwlr_layer_surface_v1 *ls)
{
	struct client *c;

	(void)ls;
	c = data;
	c->done = 1;
}

static struct wl_buffer *
create_buffer(struct wl_shm *shm, int cap, int scale)
{
	struct wl_shm_pool *pool;
	struct wl_buffer *buf;
	size_t sz;
	uint32_t *px;
	int fd, h, w;

	w = POPUP_WIDTH * scale;
	h = POPUP_HEIGHT * scale;
	if (w <= 0 || h <= 0 || (size_t)w > (size_t)INT32_MAX / (size_t)h / sizeof(*px)) {
		warnx("popup dimensions overflow");
		return NULL;
	}
	sz = (size_t)w * (size_t)h * sizeof(*px);
	if ((fd = memfd_create("lowbat", MFD_CLOEXEC)) < 0) {
		warn("memfd_create");
		return NULL;
	}
	buf = NULL;
	if (ftruncate(fd, (off_t)sz) < 0) {
		warn("ftruncate");
		goto close_fd;
	}
	if ((px = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED) {
		warn("mmap");
		goto close_fd;
	}
	render_popup(px, w, h, cap, scale);
	munmap(px, sz);
	if (!(pool = wl_shm_create_pool(shm, fd, (int32_t)sz))) {
		warnx("wl_shm_create_pool failed");
		goto close_fd;
	}
	if (!(buf = wl_shm_pool_create_buffer(pool, 0, w, h, w * (int)sizeof(*px), WL_SHM_FORMAT_ARGB8888)))
		warnx("wl_shm_pool_create_buffer failed");
	wl_shm_pool_destroy(pool);
close_fd:
	close(fd);
	return buf;
}

static int
dispatch_display(struct wl_display *dpy)
{
	struct pollfd pfd;

	while (wl_display_prepare_read(dpy) < 0) {
		if (wl_display_dispatch_pending(dpy) < 0)
			return -1;
	}
	if (wl_display_flush(dpy) < 0 && errno != EAGAIN) {
		wl_display_cancel_read(dpy);
		return -1;
	}
	pfd.fd = wl_display_get_fd(dpy);
	pfd.events = POLLIN;
	if (poll(&pfd, 1, POLL_TIMEOUT) > 0) {
		if (wl_display_read_events(dpy) < 0)
			return -1;
	} else {
		wl_display_cancel_read(dpy);
	}
	if (wl_display_dispatch_pending(dpy) < 0)
		return -1;
	return 0;
}

static void
destroy_globals(struct client *c, struct wl_registry *reg)
{
	if (c->kbd)
		wl_keyboard_destroy(c->kbd);
	if (c->ptr)
		wl_pointer_destroy(c->ptr);
	if (c->seat)
		wl_seat_destroy(c->seat);
	if (c->shell)
		wl_proxy_destroy((struct wl_proxy *)c->shell);
	if (c->shm)
		wl_shm_destroy(c->shm);
	if (c->comp)
		wl_compositor_destroy(c->comp);
	wl_registry_destroy(reg);
}

static int
init_display(struct client *c, struct wl_display **dpy_out, struct wl_registry **reg_out)
{
	struct wl_display *dpy;
	struct wl_registry *reg;
	static const struct wl_registry_listener reg_listener = {
		.global = reg_global,
		.global_remove = reg_remove
	};

	if (!(dpy = wl_display_connect(NULL))) {
		warnx("wl_display_connect failed");
		return -1;
	}
	if (!(reg = wl_display_get_registry(dpy))) {
		warnx("wl_display_get_registry failed");
		wl_display_disconnect(dpy);
		return -1;
	}
	wl_registry_add_listener(reg, &reg_listener, c);
	if (wl_display_roundtrip(dpy) < 0 || !c->comp || !c->shm || !c->shell) {
		warnx("missing required wayland globals");
		destroy_globals(c, reg);
		wl_display_disconnect(dpy);
		return -1;
	}
	*dpy_out = dpy;
	*reg_out = reg;
	return 0;
}

static int
show_popup(int cap, int is_test, int scale, int grab_kbd)
{
	char buf[16];
	struct client c;
	struct wl_display *dpy;
	struct wl_registry *reg;
	struct zwlr_layer_surface_v1 *ls;
	int ret;
	static const struct zwlr_layer_surface_v1_listener ls_listener = {
		.configure = ls_configure,
		.closed = ls_closed
	};

	memset(&c, 0, sizeof(c));
	c.grab_kbd = grab_kbd;
	if (init_display(&c, &dpy, &reg) < 0)
		return -1;
	ret = -1;
	if (!(c.buf = create_buffer(c.shm, cap, scale)))
		goto destroy_globals;
	if (!(c.surf = wl_compositor_create_surface(c.comp)))
		goto destroy_buf;
	if (!(ls = zwlr_layer_shell_v1_get_layer_surface(c.shell, c.surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "lowbat")))
		goto destroy_surf;
	zwlr_layer_surface_v1_add_listener(ls, &ls_listener, &c);
	zwlr_layer_surface_v1_set_size(ls, (uint32_t)(POPUP_WIDTH * scale), (uint32_t)(POPUP_HEIGHT * scale));
	zwlr_layer_surface_v1_set_exclusive_zone(ls, -1);
	if (c.grab_kbd)
		zwlr_layer_surface_v1_set_keyboard_interactivity(ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
	wl_surface_commit(c.surf);
	while (!c.done) {
		if (dispatch_display(dpy) < 0)
			goto destroy_ls;
		if (!is_test && read_sysfs("status", buf, sizeof(buf)) == 0 && strcmp(buf, "Discharging") != 0)
			break;
	}
	ret = 0;
destroy_ls:
	zwlr_layer_surface_v1_destroy(ls);
destroy_surf:
	wl_surface_destroy(c.surf);
destroy_buf:
	wl_buffer_destroy(c.buf);
destroy_globals:
	destroy_globals(&c, reg);
	wl_display_disconnect(dpy);
	return ret;
}

static void
usage(void)
{
	fprintf(stderr, "usage: %s [-hnv] [-s scale] [-t percent]\n", program_invocation_short_name);
	exit(1);
}

static int
parse_int(const char *s, int min, int max)
{
	char *end;
	long val;

	errno = 0;
	val = strtol(s, &end, 10);
	if (*s == '\0' || *end != '\0' || errno != 0 || val < min || val > max)
		usage();
	return (int)val;
}

static int
alert_level(int cap)
{
	if (cap <= LEVEL_CRIT)
		return LEVEL_CRIT;
	if (cap <= LEVEL_LOW)
		return LEVEL_LOW;
	return LEVEL_NONE;
}

static int
check_battery(int shown, int scale, int grab_kbd)
{
	int cap, dis, want;

	if (read_battery(&cap, &dis) < 0)
		return shown;
	if (!dis)
		return LEVEL_NONE;
	want = alert_level(cap);
	if (want < shown && show_popup(cap, 0, scale, grab_kbd) == 0)
		return want;
	return shown;
}

static void
watch_battery(int scale, int grab_kbd)
{
	int shown;

	shown = LEVEL_NONE;
	for (;;) {
		shown = check_battery(shown, scale, grab_kbd);
		sleep((unsigned int)POLL_INTERVAL);
	}
}

int
main(int argc, char *argv[])
{
	int grab_kbd, opt, scale, test_pct;

	grab_kbd = DEFAULT_GRAB;
	scale = DEFAULT_SCALE;
	test_pct = -1;
	while ((opt = getopt(argc, argv, "hns:t:v")) >= 0) {
		switch (opt) {
		case 'h':
			usage();
			break;
		case 'n':
			grab_kbd = 0;
			break;
		case 's':
			scale = parse_int(optarg, 1, 16);
			break;
		case 't':
			test_pct = parse_int(optarg, 0, 100);
			break;
		case 'v':
			puts("lowbat-" VERSION);
			return 0;
		default:
			usage();
			break;
		}
	}
	if (optind != argc)
		usage();
	if (test_pct >= 0)
		return show_popup(test_pct, 1, scale, grab_kbd) < 0 ? 1 : 0;
	watch_battery(scale, grab_kbd);
	return 0;
}
