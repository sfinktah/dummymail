CC_OPT =
LIBS = -lpth
MAIL_LIBS = -lresolv
CRYPTO ?= 2ton
VENDOR_2TON ?= vendor/2ton
HEAVYTHING = $(VENDOR_2TON)/heavything
FASM ?= fasm
ifeq ($(CRYPTO),2ton)
CRYPTO_OBJECTS = dkim_2ton.o heavything.o
MAIL_LDFLAGS = -no-pie
else ifeq ($(CRYPTO),openssl)
CRYPTO_OBJECTS = dkim_openssl.o
MAIL_LIBS += -lcrypto
else
$(error CRYPTO must be openssl or 2ton)
endif
PYTHON ?= python3
CFLAGS = $(CDEBUG) $(CC_OPT) -I. $(DEFS)

# Transport and session support are shared by the daemon and unit tests.
DAEMON_SUPPORT = error.o smtpd.o socket.o test_common.o deliver_message.o snprintf.o \
	mail_checks.o auth_headers.o mail_dns.o rbl.o spf.o dkim.o $(CRYPTO_OBJECTS) conf.o \
	$(patsubst %.c,%.o,$(wildcard smtp_transport.c smtp_session.c smtp_deadline.c))
DAEMON_OBJECTS = dummymail.o $(DAEMON_SUPPORT)
SAMPLE_OBJECTS = test_common.o sample.o geturl.o socket.o

TEST_BUILD_DIR = .test-build
TEST_SOURCES = $(sort $(wildcard tests/test_*.c))
TEST_PROGRAMS = $(patsubst tests/%.c,$(TEST_BUILD_DIR)/%,$(TEST_SOURCES))
TEST_SCRIPTS = $(sort $(wildcard tests/test_*.sh))
TEST_SUPPORT = $(TEST_BUILD_DIR)/libdummymail-test.a
TEST_SUPPORT_OBJECTS = $(DAEMON_SUPPORT) geturl.o
TEST_DAEMON = $(TEST_BUILD_DIR)/dummymail-smoke
TEST_DAEMON_FLAGS = -DSMTP_IDLE_SECONDS=2 -DSMTP_TRANSACTION_SECONDS=3 \
	-DSMTP_SESSION_SECONDS=15 -DSMTP_CONNECTION_LIMIT=3 -DSMTP_SOURCE_LIMIT=2 \
	-DSMTP_EVICTION_GRACE_SECONDS=1 -DSMTP_HANDLER_LIMIT=1 -DSMTP_LOAD_LIMIT=0

.DEFAULT_GOAL := all
.PHONY: all sample test install clean FORCE

all: dummymail

# A provider change must relink the daemon and replace the test archive,
# even when both sets of object files already exist.
PROVIDER = $(TEST_BUILD_DIR)/crypto-provider
$(PROVIDER): FORCE | $(TEST_BUILD_DIR)
	@echo "$(CRYPTO)" | cmp -s - $@ || echo "$(CRYPTO)" > $@

# Keep the pinned release pristine. Use only the allocator changes from
# sfink-security-patch1 and check the normalized result before assembly.
HEAP_SHA256 = 237651209b35f7a18d90ef02377902feeb66e6d4c8d5985e5fbadbabf9365591
$(HEAVYTHING)/heap.inc:
	@echo "HeavyThing is missing. Run git submodule update --init -- vendor/2ton/heavything or use make CRYPTO=openssl." >&2
	@exit 1

$(TEST_BUILD_DIR)/heap.inc: $(HEAVYTHING)/heap.inc $(VENDOR_2TON)/heap-1.24.patch Makefile | $(TEST_BUILD_DIR)
	tr -d '\r' < "$<" > "$@.tmp"
	tr -d '\r' < "$(VENDOR_2TON)/heap-1.24.patch" | patch -s -f -F0 -r - "$@.tmp"
	echo "$(HEAP_SHA256)  $@.tmp" | sha256sum --check
	mv "$@.tmp" "$@"

heavything.o: dkim_2ton.asm $(TEST_BUILD_DIR)/heap.inc $(wildcard $(HEAVYTHING)/*.inc)
	INCLUDE="$(abspath $(HEAVYTHING))/" $(FASM) -m 320000 $< $@

%.o: %.c $(DEPS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c -o $@ $<

dummymail: $(DAEMON_OBJECTS) $(PROVIDER)
	$(CC) $(LDFLAGS) $(MAIL_LDFLAGS) -o $@ $(DAEMON_OBJECTS) $(LIBS) $(MAIL_LIBS)

sample: stoxy

stoxy: $(SAMPLE_OBJECTS)
	$(CC) $(LDFLAGS) -o $@ $^ $(LIBS)

$(TEST_BUILD_DIR):
	mkdir -p $@

$(TEST_SUPPORT): $(TEST_SUPPORT_OBJECTS) Makefile $(PROVIDER) | $(TEST_BUILD_DIR)
	rm -f $@
	$(AR) rcs $@ $(TEST_SUPPORT_OBJECTS)

$(TEST_BUILD_DIR)/test_data: override LDFLAGS += -Wl,--wrap=realloc

$(TEST_BUILD_DIR)/%: tests/%.c $(TEST_SUPPORT) | $(TEST_BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -MF $@.d $(LDFLAGS) $(MAIL_LDFLAGS) -o $@ $< $(TEST_SUPPORT) $(LIBS) $(MAIL_LIBS)

$(TEST_BUILD_DIR)/deliver_message.o: deliver_message.c Makefile | $(TEST_BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(TEST_DAEMON_FLAGS) -MMD -MP -c -o $@ $<

TEST_DAEMON_SUPPORT = $(filter-out deliver_message.o,$(DAEMON_SUPPORT)) $(TEST_BUILD_DIR)/deliver_message.o
$(TEST_DAEMON): dummymail.c $(TEST_DAEMON_SUPPORT) Makefile $(PROVIDER) | $(TEST_BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(TEST_DAEMON_FLAGS) -MMD -MP -MF $@.d $(LDFLAGS) $(MAIL_LDFLAGS) -o $@ $< $(TEST_DAEMON_SUPPORT) $(LIBS) $(MAIL_LIBS)

test: dummymail $(TEST_PROGRAMS) $(TEST_DAEMON)
	@set -e; for suite in $(TEST_PROGRAMS); do echo "Running $$suite"; "$$suite"; done
	@set -e; for suite in $(TEST_SCRIPTS); do echo "Running $$suite"; sh "$$suite"; done
	$(PYTHON) tests/smtp_loopback.py $(TEST_DAEMON)
	$(PYTHON) tests/auth_loopback.py $(TEST_DAEMON)

install: dummymail
	install dummymail /usr/local/sbin/dummymail

clean:
	rm -f *.o *.d dummymail stoxy
	rm -rf $(TEST_BUILD_DIR)

socks4: test_common.o socket.o socks4.o geturl.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LIBS)

spamcop_tar: spamcop.tgz

spamcop.tgz: Makefile spamcop.c socket.c socket.h geturl.c geturl.h pth_compat.h
	tar zcvf $@ $^

wp: wp.o geturl.o socket.o wp_process.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LIBS) -lpcre

spamcop: spamcop.o geturl.o socket.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LIBS)

udns: error.o dns.o udns.o socket.o test_common.o lookup.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LIBS)

-include $(DAEMON_OBJECTS:.o=.d) $(SAMPLE_OBJECTS:.o=.d) $(TEST_PROGRAMS:%=%.d) $(TEST_DAEMON).d $(TEST_BUILD_DIR)/deliver_message.d
