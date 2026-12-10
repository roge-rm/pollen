// SPDX-License-Identifier: GPL-3.0-or-later
// The Hayes modem on its own, with a fake line: AT commands and results as
// Frond's HayesModem gives them, dialling, the +++ escape and hang ups.
#include <stdbool.h>
#include <string.h>
#include "check.h"
#include "modem.h"

static struct {
    modem m;
    uint32_t t;
    int answers, hangups;
    bool carrier;
    modem_result route;
    char routed[64];
    uint8_t to_line[256];
    size_t to_line_len;
    uint8_t from_line[256];
    size_t from_line_len;
    char last_command[64];
    int results;
} f;

static void l_answer(void *u, uint32_t now) { (void)u; (void)now; f.answers++; f.carrier = true; }
static void l_hang_up(void *u) { (void)u; f.hangups++; }

static void l_from_modem(void *u, const uint8_t *d, size_t n, uint32_t now)
{
    (void)u; (void)now;
    if (f.to_line_len + n <= sizeof(f.to_line)) {
        memcpy(f.to_line + f.to_line_len, d, n);
        f.to_line_len += n;
    }
}

static size_t l_to_modem(void *u, uint8_t *d, size_t max, uint32_t now)
{
    (void)u; (void)now;
    size_t n = max < f.from_line_len ? max : f.from_line_len;
    memcpy(d, f.from_line, n);
    memmove(f.from_line, f.from_line + n, f.from_line_len - n);
    f.from_line_len -= n;
    return n;
}

static bool l_carrier(void *u, uint32_t now) { (void)u; (void)now; return f.carrier; }

static modem_result l_route(void *u, const char *digits)
{
    (void)u;
    snprintf(f.routed, sizeof(f.routed), "%s", digits);
    return f.route;
}

static void l_command(void *u, const char *line)
{
    (void)u;
    snprintf(f.last_command, sizeof(f.last_command), "%s", line);
}

static void l_result(void *u, modem_result r) { (void)u; (void)r; f.results++; }

static const modem_ops ops = {
    .answer = l_answer, .hang_up = l_hang_up, .from_modem = l_from_modem,
    .to_modem = l_to_modem, .carrier = l_carrier, .route = l_route,
    .command = l_command, .result = l_result,
};

static void setup(void)
{
    memset(&f, 0, sizeof(f));
    f.t = 1000;
    f.route = MODEM_CONNECT;
    modem_init(&f.m, NULL, &ops, NULL);
    modem_set_power(&f.m, true, f.t);
}

static void advance(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i++) {
        f.t++;
        modem_service(&f.m, f.t);
    }
}

static void type(const char *s)
{
    modem_write(&f.m, (const uint8_t *)s, strlen(s), f.t);
}

// What the modem sent back since the last call, as text.
static const char *reply(void)
{
    static char buf[1024];
    size_t n = modem_read(&f.m, (uint8_t *)buf, sizeof(buf) - 1);
    buf[n] = 0;
    return buf;
}

#define REPLY(want) do { \
    const char *got_ = reply(); \
    check_count++; \
    if (strcmp(got_, (want)) != 0) { \
        check_failures++; \
        fprintf(stderr, "%s:%d: reply \"%s\", want \"%s\"\n", __FILE__, __LINE__, got_, (want)); \
    } \
} while (0)

static void test_commands(void)
{
    setup();
    CHECK_EQ(f.m.state, MODEM_COMMAND);
    type("AT\r");
    REPLY("AT\r\r\nOK\r\n");
    CHECK_EQ(f.last_command[0], 0);

    // Lower case, spaces and unknown letters are fine.
    type("at m1 l2\r");
    REPLY("at m1 l2\r\r\nOK\r\n");
    CHECK(strcmp(f.last_command, " m1 l2") == 0);

    type("ATE0\r");
    REPLY("ATE0\r\r\nOK\r\n");
    type("AT\r");
    REPLY("\r\nOK\r\n");

    // A line without AT is ignored, as are CR alone and LF.
    type("hello\r\r\n");
    REPLY("");

    type("ATI0\r");
    REPLY("\r\n115200\r\n\r\nOK\r\n");
    type("ATI3\r");
    REPLY("\r\nPollen\r\n\r\nOK\r\n");

    type("ATS7?\r");
    REPLY("\r\n050\r\n\r\nOK\r\n");
    type("ATS7=30S7?\r");
    REPLY("\r\n030\r\n\r\nOK\r\n");
    CHECK_EQ(f.m.s[7], 30);
    type("ATS\r");
    REPLY("\r\nERROR\r\n");
    type("ATS7=256\r");
    REPLY("\r\nERROR\r\n");
    type("ATS300=1\r");
    REPLY("\r\nERROR\r\n");

    type("ATX5\r");
    REPLY("\r\nERROR\r\n");
    type("AT&D4\r");
    REPLY("\r\nERROR\r\n");
    type("AT&C1&K3\r");
    REPLY("\r\nOK\r\n");
    type("AT&1\r");
    REPLY("\r\nERROR\r\n");
    type("AT+CGDCONT=1,\"IP\";+CBST=7\r");
    REPLY("\r\nOK\r\n");
    type("AT*NC22%C0\\N3\r");
    REPLY("\r\nOK\r\n");
    type("AT!\r");
    REPLY("\r\nERROR\r\n");

    // There's never a call to answer.
    type("ATA\r");
    REPLY("\r\nNO CARRIER\r\n");
    // ATO with no call.
    type("ATO\r");
    REPLY("\r\nNO CARRIER\r\n");

    // A/ repeats the last line, with no CR.
    type("ATS7?\r");
    REPLY("\r\n030\r\n\r\nOK\r\n");
    type("A/");
    REPLY("\r\n030\r\n\r\nOK\r\n");

    // Backspace (S5) edits the line.
    type("ATE9\b1\r");
    REPLY("\r\nOK\r\n");
    CHECK(f.m.echo);

    // Numeric results, then quiet.
    type("ATV0\r");
    REPLY("ATV0\r0\r");
    type("ATQ1\r");
    REPLY("ATQ1\r");
    int before = f.results;
    type("AT\r");
    REPLY("AT\r");
    CHECK_EQ(f.results, before + 1);   // still seen by the hook

    // ATZ gives factory settings back.
    type("ATZ\r");
    REPLY("ATZ\r\r\nOK\r\n");
    CHECK_EQ(f.m.s[7], 50);
    CHECK(f.m.verbose);
    CHECK(!f.m.quiet);

    // A line over 255 characters gives ERROR.
    char longline[300];
    memset(longline, 'B', sizeof(longline));
    memcpy(longline, "AT", 2);
    longline[298] = '\r';
    longline[299] = 0;
    type("ATE0\r");
    reply();
    type(longline);
    REPLY("\r\nERROR\r\n");

    // Power off forgets the settings.
    modem_set_power(&f.m, false, f.t);
    CHECK_EQ(f.m.state, MODEM_OFF);
    type("AT\r");
    REPLY("");
    modem_set_power(&f.m, true, f.t);
    CHECK(f.m.echo);
}

static void test_dial(void)
{
    setup();
    type("ATE0\r");
    reply();
    // S6 2 s, 7 tone digits at 100 ms, 1 s handshake: 3.7 s.
    type("ATDT555-1234\r");
    CHECK_EQ(f.m.state, MODEM_DIALLING);
    CHECK(strcmp(f.last_command, "DT555-1234") == 0);
    CHECK(strcmp(f.routed, "5551234") == 0);
    advance(3699);
    CHECK_EQ(f.m.state, MODEM_DIALLING);
    REPLY("");
    advance(1);
    CHECK_EQ(f.m.state, MODEM_ONLINE);
    CHECK_EQ(f.answers, 1);
    REPLY("\r\nCONNECT 115200\r\n");
    CHECK(modem_off_hook(&f.m));

    // Data both ways.
    type("\x7e\xff\x03");
    CHECK_EQ(f.to_line_len, 3);
    CHECK(memcmp(f.to_line, "\x7e\xff\x03", 3) == 0);
    memcpy(f.from_line, "hi there", 8);
    f.from_line_len = 8;
    advance(1);
    REPLY("hi there");

    // + + + with no guard time before it is data.
    f.to_line_len = 0;
    type("a+++");
    advance(1100);
    CHECK_EQ(f.m.state, MODEM_ONLINE);
    CHECK_EQ(f.to_line_len, 4);
    REPLY("");

    // With the guard time either side: command mode, OK.
    type("+++");
    advance(999);
    CHECK_EQ(f.m.state, MODEM_ONLINE);
    advance(1);
    CHECK_EQ(f.m.state, MODEM_ONLINE_COMMAND);
    REPLY("\r\nOK\r\n");
    // No line data while in command mode.
    memcpy(f.from_line, "x", 1);
    f.from_line_len = 1;
    advance(5);
    REPLY("");
    // Can't dial while a call is up.
    type("ATD123\r");
    REPLY("\r\nERROR\r\n");
    // ATO goes back online.
    type("ATO\r");
    REPLY("\r\nCONNECT 115200\r\n");
    CHECK_EQ(f.m.state, MODEM_ONLINE);
    advance(1);
    REPLY("x");

    // +++ then ATH hangs up with OK, as a Hayes modem does.
    advance(1000);
    type("+++");
    advance(1000);
    REPLY("\r\nOK\r\n");
    type("ATH\r");
    REPLY("\r\nOK\r\n");
    CHECK_EQ(f.hangups, 1);
    CHECK_EQ(f.m.state, MODEM_COMMAND);
    CHECK(!modem_off_hook(&f.m));

    // The far end hangs up: NO CARRIER.
    type("ATDL\r");
    CHECK(strcmp(f.routed, "5551234") == 0);
    advance(3700);
    REPLY("\r\nCONNECT 115200\r\n");
    f.carrier = false;
    advance(1);
    REPLY("\r\nNO CARRIER\r\n");
    CHECK_EQ(f.hangups, 2);
    CHECK_EQ(f.m.state, MODEM_COMMAND);

    // DTR drop with &D2 hangs up.
    type("ATD1\r");
    advance(3200);
    REPLY("\r\nCONNECT 115200\r\n");
    modem_set_dtr(&f.m, false, f.t);
    REPLY("\r\nNO CARRIER\r\n");
    CHECK_EQ(f.hangups, 3);
    modem_set_dtr(&f.m, true, f.t);

    // A key while dialling gives up.
    type("ATD5\r");
    advance(100);
    type(" ");
    REPLY("\r\nNO CARRIER\r\n");
    CHECK_EQ(f.m.state, MODEM_COMMAND);
    CHECK_EQ(f.answers, 3);

    // No digits: NO CARRIER after S7.
    type("ATD\r");
    advance(49999);
    REPLY("");
    advance(1);
    REPLY("\r\nNO CARRIER\r\n");

    // Busy, and X0 can't tell.
    f.route = MODEM_BUSY;
    type("ATD2\r");
    advance(4300);
    REPLY("\r\nBUSY\r\n");
    // X0 gives it after S7, as for no answer.
    type("ATX0D2\r");
    advance(49999);
    REPLY("");
    advance(1);
    REPLY("\r\nNO CARRIER\r\n");
    f.route = MODEM_CONNECT;

    // A dial ending in ';' holds the line; ATH puts it down.
    type("ATX4D12;\r");
    advance(2200);
    REPLY("\r\nOK\r\n");
    CHECK(modem_off_hook(&f.m));
    type("ATH0\r");
    REPLY("\r\nOK\r\n");
    CHECK(!modem_off_hook(&f.m));

    // Power off mid-call hangs up.
    type("ATD1\r");
    advance(3200);
    REPLY("\r\nCONNECT 115200\r\n");
    modem_set_power(&f.m, false, f.t);
    CHECK_EQ(f.hangups, 4);
}

void test_modem(void)
{
    test_commands();
    test_dial();
}
