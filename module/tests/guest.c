// SPDX-License-Identifier: GPL-2.0
/* Guest init for tests/run-vm.sh. Exercises the real module against UHID. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/uhid.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/mount.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <time.h>

#include "sample.h"

static int uh;

#define CHECK(x)                                                    \
	do {                                                        \
		if (!(x)) {                                         \
			printf("VM FAIL %d %s: %s\n", __LINE__, #x, \
			       strerror(errno));                    \
			reboot(RB_POWER_OFF);                       \
			exit(1);                                    \
		}                                                   \
	} while (0)

static void load(const char *file)
{
	int fd = open(file, O_RDONLY);

	CHECK(fd >= 0);
	CHECK(syscall(SYS_finit_module, fd, "", 0) == 0);
	close(fd);
}

static void issue(struct uhid_event *ev)
{
	CHECK(write(uh, ev, sizeof(*ev)) == sizeof(*ev));
}

/* Replay the descriptor of the unnumbered 64-byte H115i interface. */
static void setup(void)
{
	const unsigned char desc[] = { 0x06, 0x00, 0xff, 0x09, 0x01, 0xa1, 0x01,
				       0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08,
				       0x95, 0x40, 0x09, 0x01, 0x81, 0x02, 0x95,
				       0x40, 0x09, 0x01, 0x91, 0x02, 0xc0 };
	struct uhid_event ev = { .type = UHID_CREATE2 };
	glob_t g;

	ev.u.create2.bus = BUS_USB;
	ev.u.create2.vendor = 0x1b1c;
	ev.u.create2.product = 0x0c21;
	strcpy((char *)ev.u.create2.name, "liquidrust regression test");
	memcpy(ev.u.create2.rd_data, desc, sizeof desc);
	ev.u.create2.rd_size = sizeof desc;
	uh = open("/dev/uhid", O_RDWR);
	CHECK(uh >= 0);
	issue(&ev);
	for (int i = 0; i < 100; i++) {
		if (!glob("/sys/bus/hid/devices/*1B1C:0C21*/hwmon/hwmon*/fan3_input",
			  0, NULL, &g)) {
			char *path = g.gl_pathv[0];
			*strrchr(path, '/') = 0;
			CHECK(chdir(path) == 0);
			globfree(&g);
			return;
		}
		globfree(&g);
		usleep(10000);
	}
	CHECK(0);
}

static void request(void)
{
	struct uhid_event ev;
	struct pollfd f = { .fd = uh, .events = POLLIN };
	const unsigned char want[65] = { [1] = 0x3f, [2] = 0xff, [64] = 0x87 };

	for (;;) {
		CHECK(poll(&f, 1, 2000) > 0);
		CHECK(read(uh, &ev, sizeof ev) > 0);
		if (ev.type == UHID_OUTPUT)
			break;
	}
	CHECK(ev.u.output.size == 65);
	CHECK(!memcmp(ev.u.output.data, want, sizeof want));
}

static void respond(int size, int prefix, int crc)
{
	struct uhid_event ev = { .type = UHID_INPUT2 };

	memcpy(ev.u.input2.data, sample, sizeof(sample));
	ev.u.input2.data[0] = prefix;
	ev.u.input2.data[63] = crc;
	ev.u.input2.size = size;
	issue(&ev);
}

struct sample {
	const char *path;
	int error;
	char data[4096];
	pthread_t t;
};

static void *read_one(void *ptr)
{
	struct sample *s = ptr;
	int fd = open(s->path, O_RDONLY);
	ssize_t n;

	CHECK(fd >= 0);
	n = read(fd, s->data, sizeof(s->data) - 1);
	s->error = n < 0 ? errno : 0;
	s->data[n < 0 ? 0 : n] = 0;
	close(fd);
	return NULL;
}

static void start(struct sample *s, const char *file)
{
	s->path = file;
	CHECK(!pthread_create(&s->t, NULL, read_one, s));
}

static void result(struct sample *s, int error, const char *expect)
{
	CHECK(!pthread_join(s->t, NULL));
	if (s->error != error || (expect && strcmp(s->data, expect)))
		printf("%s actual %d %s\n", s->path, s->error, s->data);
	CHECK(s->error == error);
	if (expect)
		CHECK(!strcmp(s->data, expect));
}

static void test_errors(void)
{
	struct sample s;
	int fd = open("/dev/hidraw0", O_RDWR);

	CHECK(fd >= 0);
	start(&s, "fan3_input");
	result(&s, EBUSY, NULL);
	close(fd);

	start(&s, "fan3_input");
	request();
	respond(64, 0xff, 0);
	result(&s, EBADMSG, NULL);
	start(&s, "fan3_input");
	request();
	result(&s, ETIMEDOUT, NULL);
	respond(64, 0xff, 0xc3);
	puts("hidraw exclusion, CRC error, timeout and late response passed");
}

static void test_readers(void)
{
	static const struct {
		const char *file;
		const char *value;
	} cases[] = {
		{ "fan3_input", "2299\n" },
		{ "fan3_label", "Pump\n" },
		{ "pwm1", "85\n" },
		{ "pwm2", "85\n" },
		{ "pwm3", "191\n" },
		{ "fan1_input", "0\n" },
		{ "fan2_input", "0\n" },
		{ "temp1_input", "29188\n" },
		{ "pump_mode", "Balanced\n" },
		{ "pump_duty_millipercent", "74901\n" },
		{ "pump_speed_millipercent", "74901\n" },
		{ "../../pump_speed_rpm", "2299\n" },
		{ "../../pump_mode_raw", "1\n" },
		{ "../../firmware", "1.1.32\n" },
	};
	enum { count = sizeof(cases) / sizeof(cases[0]) };
	struct sample readers[count], other;

	for (int i = 0; i < count; i++)
		start(&readers[i], cases[i].file);

	/* All readers should share one exchange, ignoring malformed packets. */
	request();
	respond(63, 0xff, 0xc3);
	respond(65, 0xff, 0xc3);
	respond(64, 0x00, 0xc3);
	respond(64, 0xff, 0xc3);
	for (int i = 0; i < count; i++)
		result(&readers[i], 0, cases[i].value);

	start(&other, "../../raw_report");
	result(&other, 0, NULL);
	CHECK(strlen(other.data) == 192);
	start(&other, "../../measurements");
	result(&other, 0, NULL);
	CHECK(strstr(other.data,
		     "Pump speed: 2299 RPM\nPump duty: 74.901 %\n"));
	CHECK(access("pwm3_enable", F_OK) < 0 && errno == ENOENT);
	puts("concurrent sysfs and hwmon reads, caching and malformed packets passed");
}

static void test_removal(void)
{
	struct timespec begin, end;
	struct sample s;
	long elapsed;

	usleep(1100000);
	start(&s, "fan3_input");
	request();
	CHECK(!chdir("/"));
	clock_gettime(CLOCK_MONOTONIC, &begin);
	issue(&(struct uhid_event){ .type = UHID_DESTROY });
	result(&s, ENODEV, NULL);
	clock_gettime(CLOCK_MONOTONIC, &end);
	elapsed = (end.tv_sec - begin.tv_sec) * 1000 +
		  (end.tv_nsec - begin.tv_nsec) / 1000000;
	printf("disconnected in %ldms\n", elapsed);
	CHECK(elapsed < 900);
	close(uh);

	setup();
	start(&s, "../../measurements");
	request();
	CHECK(!chdir("/"));
	CHECK(!syscall(SYS_delete_module, "liquidrust_hid", O_NONBLOCK));
	result(&s, ENODEV, NULL);
	close(uh);
}

int main(void)
{
	if (getpid() != 1)
		return 2;
	setbuf(stdout, NULL);
	CHECK(!mount("devtmpfs", "/dev", "devtmpfs", 0, NULL));
	CHECK(!mount("sysfs", "/sys", "sysfs", 0, NULL));
	load("/uhid.ko");
	load("/liquidrust_hid.ko");
	setup();
	test_errors();
	test_readers();
	test_removal();
	puts("liquidrust VM tests passed");
	reboot(RB_POWER_OFF);
}
