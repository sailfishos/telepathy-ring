AM_CFLAGS = $(ERROR_CFLAGS) \
	@TP_CFLAGS@ @GLIB_CFLAGS@ @DBUS_CFLAGS@ @CHECK_CFLAGS@

INCLUDES = -I$(top_srcdir) -I$(top_srcdir)/tests -I$(top_srcdir)/modem -I..

TESTS = test-modem

test_PROGRAMS = $(TESTS)

test_modem_SOURCES = \
		test-modem.c test-modem.h \
		test-modem-call-service.c \
		test-modem-call.c \
		test-modem-tones.c \
		test-sim.c \
		test-modem-request.c \
		base.h base.c derived.h derived.c
#		test-modem-sms.c

test_modem_LDADD = \
	../libmodem-glib.la \
	../../tests/libtestcommon.la \
	@TP_LIBS@ @DBUS_LIBS@ @GLIB_LIBS@ \
	@CHECK_LIBS@
	-lpthread

# This regression suite uses a private bus and never contacts a real modem.
check_PROGRAMS = test-sms-receive
test_sms_receive_SOURCES = test-sms-receive.c
test_sms_receive_LDFLAGS = -Wl,--wrap=ring_connection_get_modem_interface
test_sms_receive_LDADD = ../../src/libtpring.la \
	../../ring-extensions/libtpextensions.a ../libmodem-glib.la \
	@TP_LIBS@ @DBUS_LIBS@ @GLIB_LIBS@

check-local: check-sms-receive
check-sms-receive: test-sms-receive
	$(SHELL) $(top_srcdir)/tests/twisted/tools/with-session-bus.sh \
		--session --also-for-system -- ./test-sms-receive

.PHONY: check-sms-receive
