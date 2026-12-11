// SPDX-License-Identifier: GPL-3.0-or-later
// Ported from Frond's core/src/common/modem/HayesModem.cpp (C++ to C).
// Data moves as fast as both ends take it, with no line speed pacing.
#include "modem.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define DEFAULT_SPEED 115200u
#define DEFAULT_HANDSHAKE_MS 1000u
// Line bytes pulled for the PDA at a time.
#define PULL_CHUNK 128

static bool reached(uint32_t now, uint32_t at) { return (int32_t)(now - at) >= 0; }

const char *modem_result_text(modem_result r)
{
    switch (r) {
    case MODEM_OK: return "OK";
    case MODEM_CONNECT: return "CONNECT";
    case MODEM_RING: return "RING";
    case MODEM_NO_CARRIER: return "NO CARRIER";
    case MODEM_ERROR: return "ERROR";
    case MODEM_NO_DIALTONE: return "NO DIALTONE";
    case MODEM_BUSY: return "BUSY";
    case MODEM_NO_ANSWER: return "NO ANSWER";
    case MODEM_WAIT: break;
    }
    return "ERROR";
}

// Reads a decimal argument at *i, if there is one.
static unsigned number(const char *text, size_t *i, bool *found)
{
    unsigned value = 0;
    bool any = false;
    while (isdigit((unsigned char)text[*i])) {
        value = value * 10 + (unsigned)(text[(*i)++] - '0');
        if (value > 100000) {
            value = 100000;
        }
        any = true;
    }
    if (found) {
        *found = any;
    }
    return value;
}

static void guest_push(modem *m, const char *text, size_t n)
{
    for (size_t i = 0; i < n && m->guest_len < MODEM_TO_GUEST; i++) {
        m->to_guest[(m->guest_head + m->guest_len++) % MODEM_TO_GUEST] = (uint8_t)text[i];
    }
}

static void put_text(modem *m, const char *text)
{
    guest_push(m, text, strlen(text));
}

// Factory settings, as after AT&F or ATZ.
static void reset(modem *m)
{
    memset(m->s, 0, sizeof(m->s));
    m->s[2] = '+';
    m->s[3] = '\r';
    m->s[4] = '\n';
    m->s[5] = 8;
    m->s[6] = 2;
    m->s[7] = 50;
    m->s[8] = 2;
    m->s[9] = 6;
    m->s[10] = 14;
    m->s[11] = 95;
    m->s[12] = 50;
    m->echo = true;
    m->quiet = false;
    m->verbose = true;
    m->x = 4;
    m->dtr_mode = 2;
    m->pulse = false;
    m->selected = 0;
}

static void respond(modem *m, modem_result r)
{
    if (m->ops->result) {
        m->ops->result(m->user, r);
    }
    if (m->quiet || m->state == MODEM_OFF) {
        return;
    }
    char text[40];
    if (m->verbose) {
        char cr = (char)m->s[3], lf = (char)m->s[4];
        if (r == MODEM_CONNECT && m->x > 0) {
            snprintf(text, sizeof(text), "%c%c%s %u%c%c", cr, lf, modem_result_text(r),
                     m->options.line_speed, cr, lf);
        } else {
            snprintf(text, sizeof(text), "%c%c%s%c%c", cr, lf, modem_result_text(r), cr, lf);
        }
    } else {
        snprintf(text, sizeof(text), "%d%c", (int)r, (char)m->s[3]);
    }
    put_text(m, text);
}

// Information text such as ATI and ATSn? answers; Q1 doesn't hide it.
static void info(modem *m, const char *body)
{
    char cr = (char)m->s[3], lf = (char)m->s[4];
    char text[48];
    if (m->verbose) {
        snprintf(text, sizeof(text), "%c%c%s%c%c", cr, lf, body, cr, lf);
    } else {
        snprintf(text, sizeof(text), "%s%c%c", body, cr, lf);
    }
    put_text(m, text);
}

// A held dial that won't connect now: the owner is told.
static void drop_held(modem *m)
{
    bool held = m->dial_held;
    m->dial_wait = false;
    m->dial_held = false;
    if (held && m->ops->dial_abort) {
        m->ops->dial_abort(m->user);
    }
}

// Back to command mode on hook, with NO CARRIER if report is set.
static void end_call(modem *m, bool report)
{
    if (m->state == MODEM_DIALLING) {
        drop_held(m);
    }
    if (m->state == MODEM_ONLINE || m->state == MODEM_ONLINE_COMMAND) {
        m->ops->hang_up(m->user);
    }
    if (m->state != MODEM_OFF) {
        m->state = MODEM_COMMAND;
    }
    m->holding = false;
    m->escapes = 0;
    if (report) {
        respond(m, MODEM_NO_CARRIER);
    }
}

static void connect_call(modem *m, uint32_t now)
{
    m->state = MODEM_ONLINE;
    m->holding = false;
    m->last_byte = now;
    m->escapes = 0;
    m->dial_held = false;
    m->ops->answer(m->user, now);
    respond(m, MODEM_CONNECT);
}

static void dial(modem *m, const char *text, uint32_t now)
{
    if (m->state == MODEM_ONLINE_COMMAND) {
        respond(m, MODEM_ERROR);
        return;
    }
    const char *start = text;
    while (*start == ' ') {
        start++;
    }
    const char *num;
    // DL alone redials; an L that starts a host name doesn't.
    if (toupper((unsigned char)*start) == 'L' && start[1 + strspn(start + 1, " ")] == 0) {
        num = m->last_number;
    } else {
        snprintf(m->last_number, sizeof(m->last_number), "%s", text);
        num = text;
    }

    bool use_pulse = m->pulse;
    char digits[MODEM_COMMAND_MAX + 1];
    size_t nd = 0;
    uint32_t length = (uint32_t)m->s[6] * 1000;
    m->dial_stay = false;
    for (const char *p = num; *p; p++) {
        char c = (char)toupper((unsigned char)*p);
        if (isdigit((unsigned char)c) || c == '*' || c == '#' || (c >= 'A' && c <= 'D')) {
            if (nd < sizeof(digits) - 1) {
                digits[nd++] = c;
            }
            unsigned pulses = c == '0' ? 10 : isdigit((unsigned char)c) ? (unsigned)(c - '0') : 1;
            length += use_pulse ? pulses * 100 + 700 : 100;
        } else if (c == 'P') {
            use_pulse = true;
        } else if (c == 'T') {
            use_pulse = false;
        } else if (c == ',') {
            length += (uint32_t)m->s[8] * 1000;
        } else if (c == 'W' || c == '@') {
            length += 1000;
        } else if (c == '!') {
            length += 500;
        } else if (c == ';') {
            m->dial_stay = true;
            break;
        }
    }
    digits[nd] = 0;

    // The number as typed, up to any ';', for dial_text.
    modem_result asked = MODEM_CONNECT;
    if (m->ops->dial_text && !m->dial_stay) {
        char typed[MODEM_COMMAND_MAX + 1];
        const char *p = num + strspn(num, " ");
        size_t n = strcspn(p, ";");
        while (n && p[n - 1] == ' ') {
            n--;
        }
        memcpy(typed, p, n);
        typed[n] = 0;
        asked = m->ops->dial_text(m->user, typed);
    }
    if (asked == MODEM_WAIT) {
        m->dial_wait = true;
        m->dial_held = true;
        m->dial_end = now + m->options.handshake_ms;
        m->dial_timeout = now + (m->s[7] ? m->s[7] : 1) * 1000u;
        m->dial_result = MODEM_NO_CARRIER;
        m->holding = false;
        m->state = MODEM_DIALLING;
        return;
    }
    modem_result result = asked;
    if (asked == MODEM_CONNECT) {
        result = m->ops->route ? m->ops->route(m->user, digits) : MODEM_CONNECT;
        if (nd == 0 && !m->dial_stay) {
            result = MODEM_NO_CARRIER;
        }
    }
    // X0 and X1 dial blind and can't tell busy from no answer; X2 and up hear
    // the dial tone, X3 and up the busy tone.
    if (result == MODEM_NO_DIALTONE && (m->x == 0 || m->x == 1 || m->x == 3)) {
        result = MODEM_NO_CARRIER;
    }
    if (result == MODEM_BUSY && m->x < 3) {
        result = MODEM_NO_CARRIER;
    }
    if (result == MODEM_NO_ANSWER && m->x == 0) {
        result = MODEM_NO_CARRIER;
    }

    uint32_t wait = (uint32_t)m->s[7] * 1000;
    if (m->dial_stay) {
        m->dial_end = now + length;
    } else if (result == MODEM_NO_DIALTONE) {
        m->dial_end = now + (m->s[6] > 2 ? m->s[6] : 2) * 1000u;
    } else if (result == MODEM_BUSY) {
        m->dial_end = now + length + 2000;
    } else if (result == MODEM_CONNECT) {
        uint32_t total = length + m->options.handshake_ms;
        if (total > wait) {
            total = wait;
            result = MODEM_NO_CARRIER;
        }
        m->dial_end = now + total;
    } else {
        m->dial_end = now + (wait > length ? wait : length);
    }
    m->dial_result = result;
    m->holding = false;
    m->state = MODEM_DIALLING;
}

static void execute(modem *m, const char *body, uint32_t now)
{
    if (m->ops->command) {
        m->ops->command(m->user, body);
    }
    size_t i = 0;
    while (body[i]) {
        char c = (char)toupper((unsigned char)body[i++]);
        bool found = false;
        unsigned n;
        switch (c) {
        case ' ':
            break;
        case 'D':
            dial(m, body + i, now);
            return;
        case 'A':
            // There's never an incoming call to answer.
            respond(m, MODEM_NO_CARRIER);
            return;
        case 'E':
            m->echo = number(body, &i, NULL) != 0;
            break;
        case 'Q':
            m->quiet = number(body, &i, NULL) != 0;
            break;
        case 'V':
            m->verbose = number(body, &i, NULL) != 0;
            break;
        case 'X':
            n = number(body, &i, NULL);
            if (n > 4) {
                respond(m, MODEM_ERROR);
                return;
            }
            m->x = n;
            break;
        case 'P':
            m->pulse = true;
            break;
        case 'T':
            m->pulse = false;
            break;
        case 'H':
            if (number(body, &i, NULL) == 0 && (m->state == MODEM_ONLINE_COMMAND || m->holding)) {
                end_call(m, false);
            }
            break;
        case 'O':
            number(body, &i, NULL);
            if (m->state != MODEM_ONLINE_COMMAND) {
                respond(m, MODEM_NO_CARRIER);
                return;
            }
            m->state = MODEM_ONLINE;
            m->escapes = 0;
            m->last_byte = now;
            respond(m, MODEM_CONNECT);
            return;
        case 'Z':
            end_call(m, false);
            reset(m);
            respond(m, MODEM_OK);
            return;
        case 'I': {
            char text[16];
            n = number(body, &i, NULL);
            if (n == 0) {
                snprintf(text, sizeof(text), "%u", m->options.line_speed);
                info(m, text);
            } else {
                info(m, "Pollen");
            }
            break;
        }
        case 'S':
            n = number(body, &i, &found);
            if (!found || n > 255) {
                respond(m, MODEM_ERROR);
                return;
            }
            m->selected = n;
            break;
        case '=':
            n = number(body, &i, NULL);
            if (n > 255) {
                respond(m, MODEM_ERROR);
                return;
            }
            m->s[m->selected] = (uint8_t)n;
            break;
        case '?': {
            char text[8];
            snprintf(text, sizeof(text), "%03u", (unsigned)m->s[m->selected]);
            info(m, text);
            break;
        }
        case '&': {
            char what = body[i] ? (char)toupper((unsigned char)body[i++]) : 0;
            n = number(body, &i, NULL);
            if (what == 'D') {
                if (n > 3) {
                    respond(m, MODEM_ERROR);
                    return;
                }
                m->dtr_mode = n;
            } else if (what == 'F') {
                reset(m);
            } else if (!isalpha((unsigned char)what)) {
                respond(m, MODEM_ERROR);
                return;
            }
            break;
        }
        case '+':
            // Extended commands run to the next ';'.
            while (body[i] && body[i] != ';') {
                i++;
            }
            if (body[i]) {
                i++;
            }
            break;
        case '*':
        case '%':
        case '\\':
        case '#':
        case '-':
        case '$':
            // Vendor commands such as *NC22: a name and a number, taken and ignored.
            while (isalpha((unsigned char)body[i])) {
                i++;
            }
            number(body, &i, NULL);
            break;
        default:
            if (!isalpha((unsigned char)c)) {
                respond(m, MODEM_ERROR);
                return;
            }
            // Other letters (B, C, L, M, N, W and the rest) are taken and ignored.
            number(body, &i, NULL);
            break;
        }
    }
    respond(m, MODEM_OK);
}

static void command_byte(modem *m, uint8_t byte, uint32_t now)
{
    if (m->echo) {
        guest_push(m, (const char *)&byte, 1);
    }
    uint8_t last = m->previous;
    m->previous = byte;
    if ((last == 'A' || last == 'a') && byte == '/' && m->command_len == 1) {
        m->command_len = 0;
        char again[sizeof(m->last_command)];
        memcpy(again, m->last_command, sizeof(again));
        execute(m, again, now);
        return;
    }
    if (byte == m->s[3]) {
        if (m->command_len >= 2) {
            bool too_long = m->command_len > MODEM_COMMAND_MAX;
            m->command[m->command_len] = 0;
            m->command_len = 0;
            if (too_long) {
                respond(m, MODEM_ERROR);
            } else {
                snprintf(m->last_command, sizeof(m->last_command), "%s", m->command + 2);
                execute(m, m->last_command, now);
            }
        } else {
            m->command_len = 0;
        }
        return;
    }
    if (byte == m->s[5]) {
        if (m->command_len) {
            m->command_len--;
        }
        return;
    }
    if (byte < 32 || byte >= 127) {
        return;
    }
    char c = (char)toupper(byte);
    if (m->command_len == 0) {
        if (c == 'A') {
            m->command[m->command_len++] = 'A';
        }
    } else if (m->command_len == 1) {
        if (c == 'T') {
            m->command[0] = 'A';
            m->command[1] = 'T';
            m->command_len = 2;
        } else {
            m->command_len = c == 'A' ? 1 : 0;
        }
    } else if (m->command_len <= MODEM_COMMAND_MAX) {
        m->command[m->command_len++] = (char)byte;
    }
}

static uint32_t guard_ms(const modem *m) { return (uint32_t)m->s[12] * 20; }

// Counts escape characters; they're passed on as data all the same.
static void online_byte(modem *m, uint8_t byte, uint32_t now)
{
    uint32_t gap = now - m->last_byte;
    m->last_byte = now;
    if (byte == m->s[2] && m->s[2] < 128 && m->s[12] > 0) {
        // The first needs the guard time before it, the others less than it
        // between them.
        if (m->escapes == 0 || m->escapes == 3 || gap >= guard_ms(m)) {
            m->escapes = gap >= guard_ms(m) ? 1 : 0;
        } else {
            m->escapes++;
        }
        if (m->escapes == 3) {
            m->escape_at = now;
        }
    } else {
        m->escapes = 0;
    }
}

void modem_init(modem *m, const modem_options *options, const modem_ops *ops, void *user)
{
    memset(m, 0, sizeof(*m));
    m->ops = ops;
    m->user = user;
    if (options) {
        m->options = *options;
    }
    if (!m->options.line_speed) {
        m->options.line_speed = DEFAULT_SPEED;
    }
    if (!options) {
        m->options.handshake_ms = DEFAULT_HANDSHAKE_MS;
    }
    m->dtr = true;
    m->state = MODEM_OFF;
    reset(m);
}

void modem_set_power(modem *m, bool on, uint32_t now)
{
    (void)now;
    if (on == (m->state != MODEM_OFF)) {
        return;
    }
    if (m->state == MODEM_ONLINE || m->state == MODEM_ONLINE_COMMAND) {
        m->ops->hang_up(m->user);
    }
    if (m->state == MODEM_DIALLING) {
        drop_held(m);
    }
    reset(m);
    m->state = on ? MODEM_COMMAND : MODEM_OFF;
    m->holding = false;
    m->command_len = 0;
    m->last_command[0] = 0;
    m->guest_len = 0;
    m->escapes = 0;
    m->previous = 0;
}

void modem_set_dtr(modem *m, bool on, uint32_t now)
{
    (void)now;
    bool dropped = m->dtr && !on;
    m->dtr = on;
    if (!dropped || m->state == MODEM_OFF) {
        return;
    }
    switch (m->dtr_mode) {
    case 1:
        if (m->state == MODEM_ONLINE) {
            m->state = MODEM_ONLINE_COMMAND;
            m->escapes = 0;
            respond(m, MODEM_OK);
        }
        break;
    case 2:
        if (m->state != MODEM_COMMAND || m->holding) {
            end_call(m, true);
        }
        break;
    case 3:
        end_call(m, false);
        reset(m);
        break;
    default:
        break;
    }
}

void modem_write(modem *m, const uint8_t *data, size_t n, uint32_t now)
{
    size_t i = 0;
    while (i < n && m->state != MODEM_OFF) {
        if (m->state == MODEM_ONLINE) {
            // A run of online bytes goes to the line in one call.
            size_t start = i;
            while (i < n) {
                online_byte(m, data[i++], now);
            }
            m->ops->from_modem(m->user, data + start, n - start, now);
        } else if (m->state == MODEM_DIALLING) {
            // Any key while dialling gives up the call.
            i++;
            end_call(m, true);
        } else {
            command_byte(m, data[i++], now);
        }
    }
}

size_t modem_read(modem *m, uint8_t *data, size_t max)
{
    size_t n = max < m->guest_len ? max : m->guest_len;
    for (size_t i = 0; i < n; i++) {
        data[i] = m->to_guest[(m->guest_head + i) % MODEM_TO_GUEST];
    }
    m->guest_head = (m->guest_head + n) % MODEM_TO_GUEST;
    m->guest_len -= n;
    return n;
}

size_t modem_available(const modem *m)
{
    return m->guest_len;
}

void modem_service(modem *m, uint32_t now)
{
    switch (m->state) {
    case MODEM_DIALLING:
        if (m->dial_wait) {
            if (reached(now, m->dial_timeout)) {
                drop_held(m);
                m->state = MODEM_COMMAND;
                respond(m, MODEM_NO_CARRIER);
            }
            break;
        }
        if (!reached(now, m->dial_end)) {
            break;
        }
        if (m->dial_stay) {
            m->state = MODEM_COMMAND;
            m->holding = true;
            respond(m, MODEM_OK);
        } else if (m->dial_result == MODEM_CONNECT) {
            connect_call(m, now);
        } else {
            m->state = MODEM_COMMAND;
            m->holding = false;
            respond(m, m->dial_result);
        }
        break;
    case MODEM_ONLINE:
    case MODEM_ONLINE_COMMAND:
        if (m->ops->service) {
            m->ops->service(m->user, now);
        }
        if (!m->ops->carrier(m->user, now)) {
            end_call(m, true);
            break;
        }
        // Three escape characters followed by the guard time give command mode.
        if (m->state == MODEM_ONLINE && m->escapes == 3 && now - m->escape_at >= guard_ms(m)) {
            m->escapes = 0;
            m->state = MODEM_ONLINE_COMMAND;
            respond(m, MODEM_OK);
        }
        // Line data for the PDA, while there's room; none in online command mode.
        while (m->state == MODEM_ONLINE && m->guest_len < MODEM_TO_GUEST) {
            uint8_t in[PULL_CHUNK];
            size_t room = MODEM_TO_GUEST - m->guest_len;
            size_t got = m->ops->to_modem(m->user, in, room < sizeof(in) ? room : sizeof(in), now);
            if (!got) {
                break;
            }
            guest_push(m, (const char *)in, got);
        }
        break;
    default:
        break;
    }
}

// The X setting's limits on what can be told apart, as for a dial.
static modem_result heard(const modem *m, modem_result r)
{
    if (r == MODEM_NO_DIALTONE && (m->x == 0 || m->x == 1 || m->x == 3)) {
        return MODEM_NO_CARRIER;
    }
    if (r == MODEM_BUSY && m->x < 3) {
        return MODEM_NO_CARRIER;
    }
    if (r == MODEM_NO_ANSWER && m->x == 0) {
        return MODEM_NO_CARRIER;
    }
    return r;
}

void modem_dial_done(modem *m, modem_result r, uint32_t now)
{
    if (m->state != MODEM_DIALLING || !m->dial_wait) {
        return;
    }
    m->dial_wait = false;
    if (r == MODEM_CONNECT) {
        m->dial_result = MODEM_CONNECT;
        return;
    }
    // Not connecting: the owner already knows, so no dial_abort.
    m->dial_held = false;
    m->dial_result = r == MODEM_WAIT || r == MODEM_OK ? MODEM_NO_CARRIER : heard(m, r);
    m->dial_end = now;
}

bool modem_off_hook(const modem *m)
{
    return m->state != MODEM_OFF && (m->state != MODEM_COMMAND || m->holding);
}

bool modem_idle(const modem *m)
{
    return m->state == MODEM_COMMAND && !m->holding && m->command_len == 0;
}
