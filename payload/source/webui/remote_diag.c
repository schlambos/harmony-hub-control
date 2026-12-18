#include <stdarg.h>

#include "config_paths.h"
#include "remote_diag.h"
#include "json.h"

/* ---------------------------------------------------------------------- */
/* Small helpers                                                           */
/* ---------------------------------------------------------------------- */

static int rd_is_word(int c) {
    return isalnum((unsigned char)c) || c == '_';
}

static int rd_is_hex(int c) {
    return isxdigit((unsigned char)c) != 0;
}

/* Case-insensitive search that never reads past the NUL. */
static const char *rd_ci_str(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    if (!n) return hay;
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == n) return hay;
    }
    return NULL;
}

static int rd_ci_prefix(const char *s, size_t avail, const char *prefix) {
    size_t n = strlen(prefix), i;
    if (avail < n) return 0;
    for (i = 0; i < n; i++) {
        if (tolower((unsigned char)s[i]) != tolower((unsigned char)prefix[i])) return 0;
    }
    return 1;
}

/* ---------------------------------------------------------------------- */
/* Redaction                                                               */
/* ---------------------------------------------------------------------- */

struct rd_rw {
    char *out;
    size_t cap;   /* bytes available, including the NUL */
    size_t len;
};

static void rd_rw_put(struct rd_rw *w, const char *s, size_t n) {
    size_t room;
    if (w->cap == 0) return;
    room = w->cap - 1 - w->len;
    if (n > room) n = room;
    if (n) memcpy(w->out + w->len, s, n);
    w->len += n;
    w->out[w->len] = 0;
}

static void rd_rw_puts(struct rd_rw *w, const char *s) {
    rd_rw_put(w, s, strlen(s));
}

struct rd_secret_key {
    const char *name;
    const char *tag;
    int ssid_like;    /* may follow the key with just a quote: SSID "My Net" */
    int spaces;       /* an unquoted value may hold spaces (a Wi-Fi name) */
};

static const struct rd_secret_key rd_SECRET_KEYS[] = {
    {"ssid", "<ssid>", 1, 1},
    {"essid", "<ssid>", 1, 1},
    {"psk", "<psk>", 1, 0},
    {"passphrase", "<psk>", 1, 0},
    {"password", "<secret>", 0, 0},
    {"passwd", "<secret>", 0, 0},
    {"pwd", "<secret>", 0, 0},
    {"authtoken", "<secret>", 0, 0},
    {"auth_token", "<secret>", 0, 0},
    {"token", "<secret>", 0, 0},
    {"secret", "<secret>", 0, 0},
    {"apikey", "<secret>", 0, 0},
    {"api_key", "<secret>", 0, 0},
    {"accountid", "<accountId>", 0, 0},
    {"account_id", "<accountId>", 0, 0},
    {"remoteid", "<remoteId>", 0, 0},
    {"remote_id", "<remoteId>", 0, 0},
    {"hubid", "<hubId>", 0, 0},
    {"hub_id", "<hubId>", 0, 0},
    {"webhook_id", "<webhook>", 0, 0},
    {"webhookid", "<webhook>", 0, 0},
    {"webhook", "<webhook>", 0, 0},
    {"email", "<email>", 0, 0},
    {NULL, NULL, 0, 0}
};

/* The hub's own labels for a value it will not print. */
static int rd_hub_label(const char *v, size_t n) {
    static const char *const words[] = {
        "present", "missing", "absent", "unset", "none", "null", "true", "false",
        "yes", "no", "invalid", NULL
    };
    int i;
    for (i = 0; words[i]; i++) {
        if (strlen(words[i]) == n && strncasecmp(v, words[i], n) == 0) return 1;
    }
    return 0;
}

/* key[:=]value forms. Returns the bytes consumed (0: not one). */
static size_t rd_try_key_value(struct rd_rw *w, const char *s, size_t n) {
    const struct rd_secret_key *k;
    size_t klen = 0, i, vstart, vend;
    char quote = 0;
    int have_sep = 0;
    for (k = rd_SECRET_KEYS; k->name; k++) {
        klen = strlen(k->name);
        if (n >= klen && rd_ci_prefix(s, n, k->name) && (n == klen || !rd_is_word(s[klen]))) break;
    }
    if (!k->name) return 0;
    i = klen;
    /* A closing quote of a JSON key, then spaces. */
    if (i < n && (s[i] == '"' || s[i] == '\'')) i++;
    while (i < n && s[i] == ' ') i++;
    if (i < n && (s[i] == '=' || s[i] == ':')) {
        have_sep = 1;
        i++;
        while (i < n && s[i] == ' ') i++;
    }
    if (!have_sep && !(k->ssid_like && i < n && (s[i] == '"' || s[i] == '\''))) return 0;
    if (i < n && (s[i] == '"' || s[i] == '\'')) quote = s[i++];
    vstart = i;
    if (quote) {
        while (i < n && s[i] != quote) i++;
        vend = i;
        if (i < n) i++;   /* the closing quote stays */
    } else if (k->spaces) {
        while (i < n && !strchr(",;}])", s[i])) i++;
        vend = i;
        while (vend > vstart && s[vend - 1] == ' ') vend--;
    } else {
        while (i < n && !isspace((unsigned char)s[i]) && !strchr(",;}])\"'", s[i])) i++;
        vend = i;
    }
    if (vend == vstart) return 0;
    if (s[vstart] == '<') return 0;                     /* already masked */
    if (rd_hub_label(s + vstart, vend - vstart)) return 0; /* the hub's own label */
    rd_rw_put(w, s, vstart);
    rd_rw_puts(w, k->tag);
    if (quote && vend < n && s[vend] == quote) rd_rw_put(w, s + vend, 1);
    /* An unquoted value ends at vend; whatever follows is copied by the caller. */
    return quote ? (vend < n ? vend + 1 : vend) : vend;
}

/* A URL that carries a webhook id: the whole URL goes. */
static size_t rd_try_webhook_url(struct rd_rw *w, const char *s, size_t n) {
    size_t i = 0, scheme;
    int has = 0;
    if (rd_ci_prefix(s, n, "https://")) scheme = 8;
    else if (rd_ci_prefix(s, n, "http://")) scheme = 7;
    else return 0;
    i = scheme;
    while (i < n && !isspace((unsigned char)s[i]) && !strchr("\"'<>)],", s[i])) i++;
    {
        size_t j;
        for (j = scheme; j + 7 <= i; j++) {
            if (rd_ci_prefix(s + j, i - j, "webhook")) { has = 1; break; }
        }
    }
    if (!has) return 0;
    rd_rw_puts(w, "<webhook>");
    return i;
}

/* /webhook/<id> outside a full URL. */
static size_t rd_try_webhook_path(struct rd_rw *w, const char *s, size_t n) {
    size_t i;
    if (!rd_ci_prefix(s, n, "webhook/")) return 0;
    i = 8;
    while (i < n && (rd_is_word(s[i]) || s[i] == '-' || s[i] == '.')) i++;
    if (i == 8) return 0;
    rd_rw_put(w, s, 8);
    rd_rw_puts(w, "<webhook>");
    return i;
}

/* aa:bb:cc:dd:ee:ff or aa-bb-cc-dd-ee-ff. */
static size_t rd_try_mac(struct rd_rw *w, const char *s, size_t n) {
    size_t i;
    char sep;
    if (n < 17 || !rd_is_hex(s[0]) || !rd_is_hex(s[1])) return 0;
    sep = s[2];
    if (sep != ':' && sep != '-') return 0;
    for (i = 0; i < 6; i++) {
        size_t at = i * 3;
        if (!rd_is_hex(s[at]) || !rd_is_hex(s[at + 1])) return 0;
        if (i < 5 && s[at + 2] != sep) return 0;
    }
    if (n > 17 && (rd_is_hex(s[17]) || s[17] == ':' || s[17] == '-')) return 0;
    rd_rw_puts(w, "<mac>");
    return 17;
}

static size_t rd_try_ipv4(struct rd_rw *w, const char *s, size_t n) {
    size_t i = 0;
    int octet, first = -1;
    for (octet = 0; octet < 4; octet++) {
        int val = 0, digits = 0;
        while (i < n && isdigit((unsigned char)s[i]) && digits < 3) {
            val = val * 10 + (s[i] - '0');
            i++;
            digits++;
        }
        if (!digits || val > 255) return 0;
        if (octet == 0) first = val;
        if (octet < 3) {
            if (i >= n || s[i] != '.') return 0;
            i++;
        }
    }
    if (i < n && isdigit((unsigned char)s[i])) return 0;                         /* 1.2.3.4567 */
    if (i + 1 < n && s[i] == '.' && isdigit((unsigned char)s[i + 1])) return 0;  /* 1.2.3.4.5: a version */
    if (first == 127) return 0;                                                  /* loopback stays */
    rd_rw_puts(w, "<ip>");
    return i;
}

static size_t rd_try_ipv6(struct rd_rw *w, const char *s, size_t n) {
    size_t i = 0, colons = 0;
    int double_colon = 0;
    while (i < n && (rd_is_hex(s[i]) || s[i] == ':')) {
        if (s[i] == ':') {
            colons++;
            if (i && s[i - 1] == ':') double_colon = 1;
        }
        i++;
    }
    if (i < 3 || (!double_colon && colons != 7)) return 0;
    if (i == 3 && s[0] == ':' && s[1] == ':' && s[2] == '1') return 0;   /* ::1 */
    if (i + 1 < n && s[i] == '.' && isdigit((unsigned char)s[i + 1])) return 0; /* 00:00:00.123 */
    rd_rw_puts(w, "<ip>");
    return i;
}

static int rd_is_local_char(int c) {
    return isalnum((unsigned char)c) || c == '.' || c == '_' || c == '%' || c == '+' || c == '-';
}

/* local@domain, with or without a dot in the domain (an id like hub2@local). */
static size_t rd_try_email(struct rd_rw *w, const char *s, size_t n) {
    size_t i = 0, d;
    int alnum = 0;
    while (i < n && rd_is_local_char(s[i])) i++;
    if (i == 0 || i >= n || s[i] != '@') return 0;
    d = i + 1;
    while (d < n && (isalnum((unsigned char)s[d]) || s[d] == '.' || s[d] == '-')) {
        if (isalnum((unsigned char)s[d])) alnum = 1;
        d++;
    }
    if (!alnum) return 0;
    while (d > i + 1 && (s[d - 1] == '.' || s[d - 1] == '-')) d--;
    rd_rw_puts(w, "<email>");
    return d;
}

/* unit/<serial>: a remote's serial number in a firmware check. */
static size_t rd_try_serial(struct rd_rw *w, const char *s, size_t n) {
    size_t i;
    if (!rd_ci_prefix(s, n, "unit/")) return 0;
    i = 5;
    while (i < n && s[i] != '/' && !isspace((unsigned char)s[i]) && !strchr("\"'&?", s[i])) i++;
    if (i == 5) return 0;
    rd_rw_put(w, s, 5);
    rd_rw_puts(w, "<serial>");
    return i;
}

static size_t rd_try_bearer(struct rd_rw *w, const char *s, size_t n) {
    size_t scheme, i;
    if (rd_ci_prefix(s, n, "basic ")) scheme = 6;
    else if (rd_ci_prefix(s, n, "bearer ")) scheme = 7;
    else return 0;
    i = scheme;
    while (i < n && (isalnum((unsigned char)s[i]) || strchr("+/=._~-", s[i]))) i++;
    if (i - scheme < 8) return 0;
    rd_rw_put(w, s, scheme);
    rd_rw_puts(w, "<secret>");
    return i;
}

/* <accountId>_<uuid>: the file name of a picture kept for an account. */
static size_t rd_try_account_file(struct rd_rw *w, const char *s, size_t n) {
    size_t i = 0, k;
    while (i < n && isdigit((unsigned char)s[i])) i++;
    if (i < 5 || i >= n || s[i] != '_') return 0;
    if (n < i + 1 + 9) return 0;
    for (k = 0; k < 8; k++) if (!rd_is_hex(s[i + 1 + k])) return 0;
    if (s[i + 9] != '-') return 0;
    rd_rw_puts(w, "<accountId>");
    return i;
}

size_t rdiag_redact(const char *in, char *out, size_t outlen) {
    struct rd_rw w;
    size_t n, i = 0;
    if (!out || outlen == 0) return 0;
    out[0] = 0;
    if (!in) return 0;
    w.out = out;
    w.cap = outlen;
    w.len = 0;
    n = strnlen(in, RDIAG_RAW_LINE);
    while (i < n && w.len + 1 < w.cap) {
        const char *s = in + i;
        size_t rest = n - i, used = 0;
        int at_word = i == 0 || !rd_is_word(in[i - 1]);
        int at_token = i == 0 || !(rd_is_word(in[i - 1]) || in[i - 1] == ':' || in[i - 1] == '.' || in[i - 1] == '-');
        if (at_word) {
            if (isalpha((unsigned char)s[0])) {
                used = rd_try_webhook_url(&w, s, rest);
                if (!used) used = rd_try_webhook_path(&w, s, rest);
                if (!used) used = rd_try_key_value(&w, s, rest);
                if (!used) used = rd_try_bearer(&w, s, rest);
                if (!used) used = rd_try_serial(&w, s, rest);
            }
        }
        if (!used && at_token) {
            if (rd_is_hex(s[0])) used = rd_try_mac(&w, s, rest);
            if (!used && isdigit((unsigned char)s[0])) used = rd_try_ipv4(&w, s, rest);
            if (!used && (rd_is_hex(s[0]) || s[0] == ':')) used = rd_try_ipv6(&w, s, rest);
        }
        if (!used && at_word && isdigit((unsigned char)s[0])) used = rd_try_account_file(&w, s, rest);
        if (!used && (i == 0 || !rd_is_local_char(in[i - 1])) && rd_is_local_char(s[0])) used = rd_try_email(&w, s, rest);
        if (used) {
            i += used;
        } else {
            rd_rw_put(&w, s, 1);
            i++;
        }
    }
    if (w.len > RDIAG_MAX_LINE) {
        w.len = RDIAG_MAX_LINE;
        out[w.len] = 0;
    }
    return w.len;
}

/* ---------------------------------------------------------------------- */
/* What a capture keeps                                                    */
/* ---------------------------------------------------------------------- */

int rdiag_line_wanted(const char *line) {
    static const char *const keep[] = {
        "getprovisioninfo", "statedigest ltcp", "updatesetupsession",
        "setup.account", "setup.firmware", "setup.sync", "proxy.resource",
        "harmony.resourcemanager", "resourcemanager", "offline guard",
        "blank hub", "syncstatus", "sync in progress", "sync failed",
        "pairing", "link established", "link loss",
        /* #525: why a hub restarted minutes ago, when it did. */
        "out of memory", "oom-kill", "killed process", NULL
    };
    int i;
    const char *p;
    if (!line || !line[0]) return 0;
    /* The status poll the web app and the apps send every few seconds, and
       the radio's slot table the Remotes page reads: routine noise. */
    if (rd_ci_str(line, "connect.statedigest?get") || rd_ci_str(line, "rf.info")) return 0;
    for (i = 0; keep[i]; i++) {
        if (rd_ci_str(line, keep[i])) return 1;
    }
    /* The radio's own commands: rf.pairing, rf.skinid, rf.unpair. */
    for (p = rd_ci_str(line, "rf."); p; p = rd_ci_str(p + 3, "rf.")) {
        if (p == line || !rd_is_word(p[-1])) return 1;
    }
    /* The remote's own requests: only the setup and sync ones, not every key press. */
    if (rd_ci_str(line, "transport: ltcp") &&
            (rd_ci_str(line, "cmd: setup.") || rd_ci_str(line, "cmd: proxy.") ||
             rd_ci_str(line, "cmd: connect.") || rd_ci_str(line, "cmd: harmony.resource"))) return 1;
    return 0;
}

/* ---------------------------------------------------------------------- */
/* Saved state                                                             */
/* ---------------------------------------------------------------------- */

void rdiag_static_init(struct rdiag_static *s) {
    memset(s, 0, sizeof(*s));
    s->mode = RDIAG_MODE_UNSEEN;
    s->mode_number = -1;
    s->remote_id = RDIAG_UNKNOWN;
    s->account_id = RDIAG_UNKNOWN;
    s->discovery = RDIAG_DISCOVERY_UNSEEN;
    s->setup_complete = RDIAG_UNKNOWN;
    s->digest_mode = RDIAG_MODE_UNSEEN;
    s->digest_account_id = RDIAG_UNKNOWN;
    s->digest_discovery = RDIAG_DISCOVERY_UNSEEN;
    s->setup_session_type0 = RDIAG_UNKNOWN;
    s->cloud_blocker = RDIAG_UNKNOWN;
}

int rdiag_discovery_kind(const char *uri) {
    size_t n;
    static const char tail[] = "/Discovery/Discovery.svc";
    if (!uri || !uri[0]) return RDIAG_DISCOVERY_MISSING;
    n = strlen(uri);
    if (n >= sizeof(tail) - 1 && strcmp(uri + n - (sizeof(tail) - 1), tail) == 0) return RDIAG_DISCOVERY_STOCK;
    return RDIAG_DISCOVERY_CUSTOM;
}

/* The value at a top-level key as text up to its end: a number, a bare word
   or the inside of a string. Returns the kind: 'n' number, 's' string, 'b'
   true/false, 'z' null, 'o' object or array, 0 absent. */
static int rd_top_value(const char *json, const char *key, char *out, size_t outlen) {
    const char *v = json_top_member(json, key);
    size_t n = 0;
    if (outlen) out[0] = 0;
    if (!v || !*v) return 0;
    if (*v == '"') {
        for (v++; *v && *v != '"' && n + 1 < outlen; v++) {
            if (*v == '\\' && v[1]) v++;
            out[n++] = *v;
        }
        out[n] = 0;
        return 's';
    }
    if (*v == '{' || *v == '[') return 'o';
    while (*v && !isspace((unsigned char)*v) && *v != ',' && *v != '}' && *v != ']' && n + 1 < outlen) {
        out[n++] = *v++;
    }
    out[n] = 0;
    if (strcmp(out, "null") == 0) return 'z';
    if (strcmp(out, "true") == 0 || strcmp(out, "false") == 0) return 'b';
    return 'n';
}

static int rd_mode_of(const char *json) {
    char text[32];
    int kind = rd_top_value(json, "mode", text, sizeof(text));
    if (kind == 0 || kind == 'z') return RDIAG_MODE_UNSET;
    if (kind == 'n' && strcmp(text, "3") == 0) return RDIAG_MODE_NUMERIC_3;
    if (kind == 'n' && strcmp(text, "2") == 0) return RDIAG_MODE_NUMERIC_2;
    if (kind == 's' && strcmp(text, "3") == 0) return RDIAG_MODE_STRING_3;
    return RDIAG_MODE_OTHER;
}

int rdiag_prefs_set_mode3(const char *text, char *out, size_t outlen) {
    const char *p, *v;
    size_t n;
    if (!out || outlen == 0) return -1;
    out[0] = 0;
    if (!text) return -1;
    for (p = text; *p && isspace((unsigned char)*p); p++) {}
    if (*p != '{') return -1;
    if (rd_mode_of(text) != RDIAG_MODE_NUMERIC_2) return -1;
    v = json_top_member(text, "mode");
    /* Exactly the number 2: not 2.0, 20 or 2e0, which stock reads differently. */
    if (!v || v[0] != '2') return -1;
    if (v[1] && !isspace((unsigned char)v[1]) && v[1] != ',' && v[1] != '}') return -1;
    n = strlen(text);
    if (n + 1 > outlen) return -1;
    memcpy(out, text, n + 1);
    out[v - text] = '3';
    if (rd_mode_of(out) != RDIAG_MODE_NUMERIC_3) {
        out[0] = 0;
        return -1;
    }
    return 0;
}

/* 1 present (a number or a non-empty string), 0 missing. */
static int rd_has_value(const char *json, const char *key) {
    char text[16];
    int kind = rd_top_value(json, key, text, sizeof(text));
    if (kind == 's') return text[0] != 0;
    return kind == 'n';
}

static int rd_discovery_of(const char *json) {
    char uri[320];
    int kind = rd_top_value(json, "discoveryServerUri", uri, sizeof(uri));
    if (kind != 's') kind = rd_top_value(json, "discoveryServer", uri, sizeof(uri));
    if (kind != 's') return RDIAG_DISCOVERY_MISSING;
    return rdiag_discovery_kind(uri);
}

void rdiag_prefs_parse(const char *text, struct rdiag_static *s) {
    if (!text) return;
    {
        const char *p = text;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p != '{') return;
    }
    s->prefs_read = 1;
    s->mode = rd_mode_of(text);
    {
        char v[32];
        s->mode_number = -1;
        if (rd_top_value(text, "mode", v, sizeof(v)) == 'n' && isdigit((unsigned char)v[0]) && v[1] == 0)
            s->mode_number = v[0] - '0';
    }
    s->account_id = rd_has_value(text, "accountId") ? RDIAG_YES : RDIAG_NO;
    s->discovery = rd_discovery_of(text);
    {
        /* The doctor's account rule needs a positive whole remoteId (a
           number, or its text, which the #172 rule turns into one). */
        char v[32];
        int kind = rd_top_value(text, "remoteId", v, sizeof(v));
        size_t i;
        int digits = (kind == 'n' || kind == 's') && v[0] && v[0] != '0';
        for (i = 0; digits && v[i]; i++)
            if (!isdigit((unsigned char)v[i])) digits = 0;
        s->remote_id = digits ? RDIAG_YES : RDIAG_NO;
    }
}

static int rd_top_long(const char *json, const char *key, long *out) {
    const char *v = json_top_member(json, key);
    char *end;
    long val;
    if (!v) return 0;
    if (*v != '-' && !isdigit((unsigned char)*v)) return 0;
    errno = 0;
    val = strtol(v, &end, 10);
    if (end == v || errno != 0) return 0;
    while (*end && isspace((unsigned char)*end)) end++;
    if (*end != ',' && *end != '}' && *end != 0) return 0;
    *out = val;
    return 1;
}

int rdiag_doctor_reboot_parse(const char *text, char *rule, size_t rulelen,
        long *last_epoch, long *last_uptime, int *skips) {
    const char *p;
    long t = 0, u = -1, s = 0;
    size_t i;
    if (rule && rulelen) rule[0] = 0;
    if (last_epoch) *last_epoch = 0;
    if (last_uptime) *last_uptime = -1;
    if (skips) *skips = 0;
    if (!text || !rule || rulelen < 2) return 0;
    p = text;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != '{') return 0;
    if (json_top_string(text, "rule", rule, rulelen) != 1) return 0;
    if (!rule[0] || strlen(rule) > 15) {
        rule[0] = 0;
        return 0;
    }
    for (i = 0; rule[i]; i++) {
        if (!isalnum((unsigned char)rule[i]) && rule[i] != '_' && rule[i] != '-') {
            rule[0] = 0;
            return 0;
        }
    }
    if (!rd_top_long(text, "time", &t) || !rd_top_long(text, "uptime", &u)) {
        rule[0] = 0;
        return 0;
    }
    if (json_top_member(text, "skips") != NULL) {
        if (!rd_top_long(text, "skips", &s) || s < 0 || s > 1000000) {
            rule[0] = 0;
            return 0;
        }
    }
    if (last_epoch) *last_epoch = t;
    if (last_uptime) *last_uptime = u;
    if (skips) *skips = (int)s;
    return 1;
}

int rdiag_doctor_reboot_capped(long now_epoch, long last_epoch, long last_uptime, int skips) {
    int now_valid = now_epoch >= RDIAG_DOCTOR_REBOOT_VALID_EPOCH_MIN;
    int last_valid = last_epoch >= RDIAG_DOCTOR_REBOOT_VALID_EPOCH_MIN;
    if (now_valid && last_valid) {
        long age = now_epoch - last_epoch;
        if (age >= 0) return age < RDIAG_DOCTOR_REBOOT_CAP_SECONDS;
    }
    if (last_uptime < RDIAG_DOCTOR_REBOOT_UNSET_UPTIME_MAX) {
        if (!last_valid && now_valid) return 1;
        return skips < RDIAG_DOCTOR_REBOOT_MAX_UNSET_SKIPS;
    }
    return 0;
}

int rdiag_doctor_rules(const struct rdiag_static *s) {
    int r = 0, account;
    if (!s || !s->prefs_read) return 0;
    account = s->account_id == RDIAG_YES;
    if (!account) {
        if (s->remote_id == RDIAG_YES) {
            r |= RDIAG_RULE_ACCOUNT;
            account = 1;
        } else {
            r |= RDIAG_RULE_UNFIXABLE;
        }
    }
    if (s->mode != RDIAG_MODE_NUMERIC_3) {
        int fixable = s->mode == RDIAG_MODE_NUMERIC_2 || s->mode == RDIAG_MODE_STRING_3 ||
            s->mode == RDIAG_MODE_UNSET ||
            (s->mode == RDIAG_MODE_OTHER && (s->mode_number == 0 || s->mode_number == 1 || s->mode_number == 4));
        r |= fixable && account ? RDIAG_RULE_MODE : RDIAG_RULE_UNFIXABLE;
    }
    if (s->context_present && s->setup_session_type0 == RDIAG_NO) r |= RDIAG_RULE_SESSION;
    if (!s->context_present || (s->digest_read && s->setup_complete != RDIAG_YES)) r |= RDIAG_RULE_SEED;
    if (s->context_present && !s->context_indexed) r |= RDIAG_RULE_UNFIXABLE;
    return r;
}

void rdiag_digest_parse(const char *text, struct rdiag_static *s) {
    char flag[16];
    int kind;
    if (!text) return;
    {
        const char *p = text;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p != '{') return;
    }
    s->digest_read = 1;
    kind = rd_top_value(text, "isSetupComplete", flag, sizeof(flag));
    if (kind == 'b') s->setup_complete = strcmp(flag, "true") == 0 ? RDIAG_YES : RDIAG_NO;
    else s->setup_complete = RDIAG_UNKNOWN;
    s->digest_mode = rd_mode_of(text);
    s->digest_account_id = rd_has_value(text, "accountId") ? RDIAG_YES : RDIAG_NO;
    s->digest_discovery = rd_discovery_of(text);
}

/* Context.json's SetupSession.Type. */
void rdiag_context_parse(const char *text, struct rdiag_static *s) {
    const char *obj, *end;
    s->context_present = text != NULL;
    s->setup_session_type0 = RDIAG_UNKNOWN;
    if (!text) return;
    obj = json_top_member(text, "SetupSession");
    if (!obj) {
        const char *p = text;
        while (*p && isspace((unsigned char)*p)) p++;
        s->setup_session_type0 = *p == '{' ? RDIAG_NO : RDIAG_UNKNOWN;
        return;
    }
    if (*obj != '{') {
        s->setup_session_type0 = RDIAG_NO;
        return;
    }
    end = find_matching_json(obj, '{', '}');
    if (!end) return;
    s->setup_session_type0 = json_long_range(obj, end + 1, "Type", -1) == 0 ? RDIAG_YES : RDIAG_NO;
}

int rdiag_index_has_context(const char *text) {
    if (!text) return 0;
    return json_top_member(text, "Context") != NULL;
}

int rdiag_rfinfo_screen_remotes(const char *reply) {
    const char *p, *json, *devices, *end;
    int count = 0;
    if (!reply) return -1;
    json = strchr(reply, '{');
    if (!json || json_int(json, "code", -1) != 200) return -1;
    devices = strstr(json, "\"Devices\"");
    if (!devices) return 0;
    devices = strchr(devices, '[');
    if (!devices) return 0;
    end = find_matching_json(devices, '[', ']');
    if (!end) return 0;
    for (p = devices; (p = strstr(p, "\"EquadID\"")) != NULL && p < end; p += 9) {
        const char *v = p + 9;
        while (v < end && (*v == ' ' || *v == ':' || *v == '"')) v++;
        if (strncmp(v, "16417", 5) == 0 && !isdigit((unsigned char)v[5])) count++;
    }
    return count;
}

/* ---------------------------------------------------------------------- */
/* The hub itself: uptime and memory (#525)                                */
/* ---------------------------------------------------------------------- */

void rdiag_hubinfo_init(struct rdiag_hubinfo *h) {
    memset(h, 0, sizeof(*h));
    h->uptime_seconds = -1;
    h->mem_total_kb = -1;
    h->mem_free_kb = -1;
    h->mem_available_kb = -1;
}

/* /proc/uptime: "12345.67 8901.23" — whole seconds of the first field. */
void rdiag_uptime_parse(const char *text, struct rdiag_hubinfo *h) {
    long sec = 0;
    int any = 0;
    if (!text || !h) return;
    while (*text && !isdigit((unsigned char)*text)) text++;
    while (isdigit((unsigned char)*text)) {
        any = 1;
        sec = sec * 10 + (*text - '0');
        text++;
    }
    if (any) h->uptime_seconds = sec;
}

static int rd_meminfo_value(const char *text, const char *key, long *out) {
    size_t klen = strlen(key);
    const char *p = text;
    if (!text) return 0;
    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == ':') {
            char *end = NULL;
            long v = strtol(p + klen + 1, &end, 10);
            if (end && end != p + klen + 1) {
                *out = v;
                return 1;
            }
            return 0;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    return 0;
}

/* /proc/meminfo: only the three numbers the report shows. */
void rdiag_meminfo_parse(const char *text, struct rdiag_hubinfo *h) {
    long v;
    if (!text || !h) return;
    if (rd_meminfo_value(text, "MemTotal", &v)) h->mem_total_kb = v;
    if (rd_meminfo_value(text, "MemFree", &v)) h->mem_free_kb = v;
    if (rd_meminfo_value(text, "MemAvailable", &v)) h->mem_available_kb = v;
}

int rdiag_hub_restarted_recently(const struct rdiag_hubinfo *h) {
    return h && h->uptime_seconds >= 0 && h->uptime_seconds < RDIAG_RESTART_RECENT_SECONDS;
}

/* ---------------------------------------------------------------------- */
/* What a capture shows                                                    */
/* ---------------------------------------------------------------------- */

void rdiag_events_init(struct rdiag_events *e) {
    memset(e, 0, sizeof(*e));
    e->digest_account_id = RDIAG_UNKNOWN;
    e->digest_complete = RDIAG_UNKNOWN;
    e->session_complete = RDIAG_UNKNOWN;
}

/* The text after "key=" up to a space or the end. */
static int rd_field(const char *line, const char *key, char *out, size_t outlen) {
    const char *p = rd_ci_str(line, key);
    size_t n = 0;
    if (outlen) out[0] = 0;
    while (p) {
        if (p[strlen(key)] == '=' && (p == line || !rd_is_word(p[-1]))) break;
        p = rd_ci_str(p + 1, key);
    }
    if (!p) return 0;
    p += strlen(key) + 1;
    while (*p && *p != ' ' && *p != ';' && n + 1 < outlen) out[n++] = *p++;
    out[n] = 0;
    return n > 0;
}

static int rd_mode_label(const char *v) {
    if (strcmp(v, "3") == 0) return RDIAG_MODE_NUMERIC_3;
    if (strcmp(v, "2") == 0) return RDIAG_MODE_NUMERIC_2;
    if (strcmp(v, "\"3\"") == 0) return RDIAG_MODE_STRING_3;
    if (strcmp(v, "unset") == 0) return RDIAG_MODE_UNSET;
    return RDIAG_MODE_OTHER;
}

static int rd_tri_label(const char *v) {
    if (strcmp(v, "true") == 0 || strcmp(v, "present") == 0) return RDIAG_YES;
    if (strcmp(v, "false") == 0 || strcmp(v, "missing") == 0 || strcmp(v, "unset") == 0) return RDIAG_NO;
    return RDIAG_UNKNOWN;
}

static int rd_reply_code(const char *line, const char *key) {
    char v[16];
    if (!rd_field(line, key, v, sizeof(v)) || !isdigit((unsigned char)v[0])) return 0;
    return atoi(v);
}

/* [ errorCode: 200 ] at the end of an engine answer. */
static int rd_error_code(const char *line) {
    const char *p = rd_ci_str(line, "errorCode:");
    if (!p) return 0;
    p += 10;
    while (*p == ' ') p++;
    return isdigit((unsigned char)*p) ? atoi(p) : 0;
}

static void rd_note_failure(struct rdiag_events *e, int lineno, const char *what, size_t what_len) {
    e->fetch_failed++;
    e->fail_at = lineno;
    if (!e->failed_what[0] && what_len) {
        if (what_len >= sizeof(e->failed_what)) what_len = sizeof(e->failed_what) - 1;
        memcpy(e->failed_what, what, what_len);
        e->failed_what[what_len] = 0;
    }
}

/* The command named in "[ cmd: X ]". */
static int rd_engine_cmd(const char *line, char *out, size_t outlen) {
    const char *p = rd_ci_str(line, "cmd:");
    size_t n = 0;
    if (outlen) out[0] = 0;
    if (!p) return 0;
    p += 4;
    while (*p == ' ') p++;
    while (*p && *p != ' ' && *p != ']' && n + 1 < outlen) out[n++] = *p++;
    out[n] = 0;
    return n > 0;
}

static void rd_scan_line(const char *line, int lineno, struct rdiag_events *e) {
    char v[64], cmd[96];
    int ltcp = rd_ci_str(line, "transport: ltcp") != NULL;
    int req = rd_ci_str(line, "processMessage(req)") != NULL;
    int res = rd_ci_str(line, "processMessage(res)") != NULL;

    if (rd_ci_str(line, "getProvisionInfo ltcp")) {
        /* The hub's own note when it answers the remote. */
        e->asked = 1;
        e->ask_at = lineno;
        e->provision_reply = rd_reply_code(line, "replyCode");
        /* The note is written after the engine produced its reply, so a reply
           with no code (replyCode=none) was still an answer; an error was not. */
        e->answered = e->provision_reply < 400;
        if (rd_field(line, "mode", v, sizeof(v))) e->provision_mode = rd_mode_label(v);
    } else if (rd_ci_str(line, "statedigest ltcp")) {
        e->digest_seen++;
        e->digest_at = lineno;
        e->digest_reply = rd_reply_code(line, "replyCode");
        /* A 304 has no body, so the note reads digest=absent (and the
           fields of an earlier digest, if any, stay as they were). 304
           only ever means "you already have this version": it carries no
           account record to disagree with (#525). */
        e->digest_unchanged = e->digest_reply == 304;
        if (e->digest_unchanged) e->digest_unchanged_at = lineno;
        if (rd_ci_str(line, "digest=absent")) {
            e->digest_absent = 1;
        } else {
            e->digest_absent = 0;
            e->digest_present = 1;
            if (rd_field(line, "mode", v, sizeof(v))) e->digest_mode = rd_mode_label(v);
            if (rd_field(line, "accountId", v, sizeof(v))) e->digest_account_id = rd_tri_label(v);
            if (rd_field(line, "discoveryServer", v, sizeof(v))) {
                e->digest_discovery = strcmp(v, "stock") == 0 ? RDIAG_DISCOVERY_STOCK
                    : strcmp(v, "custom") == 0 ? RDIAG_DISCOVERY_CUSTOM : RDIAG_DISCOVERY_MISSING;
            }
            if (rd_field(line, "isSetupComplete", v, sizeof(v))) e->digest_complete = rd_tri_label(v);
        }
    } else if (rd_ci_str(line, "updateSetUpSession")) {
        const char *reason;
        e->session_seen = 1;
        if (rd_field(line, "isSetupComplete", v, sizeof(v))) {
            char *semi;
            e->session_complete = rd_tri_label(v);
            semi = (char *)strchr(v, ';');
            if (semi) *semi = 0;
        }
        reason = strchr(line, ';');
        if (reason) {
            reason++;
            while (*reason == ' ') reason++;
            snprintf(e->session_reason, sizeof(e->session_reason), "%s", reason);
        } else {
            e->session_reason[0] = 0;
        }
    }

    /* hal passing the remote's request to the engine. The web app and the apps
       reach the engine directly, so this line is the remote's. */
    if (rd_ci_str(line, "libhal_hbus_command: > [cmd : setup.account?getProvisionInfo")) {
        e->asked = 1;
        e->ask_at = lineno;
    }

    /* The remote's own requests, as the engine logs them. */
    if (ltcp && (req || res) && rd_engine_cmd(line, cmd, sizeof(cmd))) {
        int code = res ? rd_error_code(line) : 0;
        if (rd_ci_str(cmd, "getprovisioninfo")) {
            if (req) {
                e->asked = 1;
                e->ask_at = lineno;
            } else if (code) {
                if (!e->provision_reply) e->provision_reply = code;
                if (code == 200) e->answered = 1;
            }
        } else if (rd_ci_str(cmd, "setup.sync?begin")) {
            if (req) {
                e->sync_started = 1;
                e->sync_at = lineno;
            } else if (code >= 400) {
                rd_note_failure(e, lineno, cmd, strlen(cmd));
            }
        } else if (rd_ci_str(cmd, "proxy.resource?get")) {
            /* The firmware check the remote makes first is also one of these:
               it is not the start of the sync. Only a failed answer counts. */
            if (res && code >= 400) rd_note_failure(e, lineno, cmd, strlen(cmd));
        } else if (rd_ci_str(cmd, "setup.sync?end")) {
            if (req) {
                e->sync_end = 1;
                e->end_at = lineno;
            } else if (code >= 400) {
                rd_note_failure(e, lineno, cmd, strlen(cmd));
            }
        } else if (rd_ci_str(cmd, "setup.firmware?") || rd_ci_str(cmd, "setup.sync")) {
            /* 506 on a firmware check is the hub's own answer (a screen
               remote has no Wi-Fi): it is not a failed fetch. */
            if (res && code >= 400 &&
                    !(code == 506 && rd_ci_str(cmd, "setup.firmware?check")))
                rd_note_failure(e, lineno, cmd, strlen(cmd));
        }
    }

    /* The hub's offline guard: what it served and what it could not. */
    if (rd_ci_str(line, "served local resource") ||
            rd_ci_str(line, "served empty user content") ||
            rd_ci_str(line, "served empty device content") ||
            rd_ci_str(line, "served empty service content")) {
        e->sync_started = 1;
        e->sync_at = lineno;
        if (rd_ci_str(line, "served local resource CapabilityList")) e->capability_at = lineno;
    }
    {
        const char *miss = rd_ci_str(line, "could not serve local resource");
        if (miss) {
            const char *name = miss + strlen("could not serve local resource");
            size_t n = 0;
            while (*name == ' ') name++;
            while (name[n] && name[n] != ' ' && name[n] != ']') n++;
            e->sync_started = 1;
            e->sync_at = lineno;
            rd_note_failure(e, lineno, name, n);
        }
    }
    if (rd_ci_str(line, "acknowledged local-only sync setup.sync?end")) {
        e->sync_end = 1;
        e->end_at = lineno;
    }
    if (rd_ci_str(line, "Link Established")) e->link_established++;
    /* A screen remote ends its sync on its own luaworks, so setup.sync?end
       never reaches the hub. getTime runs right after CapabilityList before
       ContentUser, CD_* and contentChanged, so only contentChanged,
       getbtsettings 200 or a later 304 after CapabilityList ends the pull. */
    if (e->capability_at && lineno > e->capability_at && !e->sync_end &&
            (rd_ci_str(line, "acknowledged local-only sync setup.sync?contentChanged") ||
             (ltcp && res &&
              (rd_ci_str(cmd, "setup.sync?contentChanged") ||
               rd_ci_str(cmd, "setup.content?getbtsettings")) &&
              rd_error_code(line) == 200) ||
             e->digest_unchanged_at == lineno)) {
        e->sync_end = 1;
        e->end_at = lineno;
    }
    /* One loss is logged twice over: the callback line and the hot_inc_stat
       dump after it. Count the callback only, and only once the sync has
       started; a loss while the remote sleeps is not the sync's. */
    if (rd_ci_str(line, "Link Loss") && !rd_ci_str(line, "hot_inc_stat")) {
        if (e->sync_started) e->link_loss++;
        else e->link_loss_before_sync++;
    }
    if (rd_ci_str(line, "Pairing Completed")) e->pairing_completed++;
    if (rd_ci_str(line, "Pairing Failed")) e->pairing_failed++;
}

void rdiag_scan_capture(const char *text, struct rdiag_events *e) {
    const char *p = text;
    char line[RDIAG_RAW_LINE];
    if (!text) return;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        size_t cp = n < sizeof(line) - 1 ? n : sizeof(line) - 1;
        if (cp && p[cp - 1] == '\r') cp--;
        memcpy(line, p, cp);
        line[cp] = 0;
        if (cp) {
            e->lines++;
            rd_scan_line(line, e->lines, e);
        }
        p += n;
        if (*p == '\n') p++;
    }
    /* Losses logged before any sync still explain a remote that never asked. */
    if (!e->sync_started) {
        e->link_loss += e->link_loss_before_sync;
        e->link_loss_before_sync = 0;
    }
}

/* ---------------------------------------------------------------------- */
/* The verdict                                                             */
/* ---------------------------------------------------------------------- */

struct rd_dwriter {
    char *buf;
    size_t cap;
    size_t len;
};

static void rd_dw_add(struct rd_dwriter *d, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void rd_dw_add(struct rd_dwriter *d, const char *fmt, ...) {
    va_list ap;
    int n;
    if (d->len + 1 >= d->cap) return;
    va_start(ap, fmt);
    n = vsnprintf(d->buf + d->len, d->cap - d->len, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= d->cap - d->len) d->len = d->cap - 1;
    else d->len += (size_t)n;
}

/* The detail is written first or after: setting the verdict never clears it. */
static void rd_set_verdict(struct rdiag_verdict *v, const char *code, const char *title) {
    v->code = code;
    v->title = title;
}

static const char *rd_mode_text(int mode) {
    switch (mode) {
    case RDIAG_MODE_NUMERIC_3: return "3";
    case RDIAG_MODE_NUMERIC_2: return "2 (a hub set up as an Extender)";
    case RDIAG_MODE_STRING_3: return "the text \"3\" instead of the number 3";
    case RDIAG_MODE_UNSET: return "not set";
    default: return "not 3";
    }
}

/* Problems with the hub's saved setup, as sentences. Returns how many. */
static int rd_static_problems(const struct rdiag_static *s, struct rd_dwriter *d) {
    int n = 0;
    if (s->prefs_read && s->mode != RDIAG_MODE_NUMERIC_3) {
        rd_dw_add(d, "%sThe hub's setup mode is %s, and a remote needs the number 3.", n ? " " : "", rd_mode_text(s->mode));
        n++;
    }
    if (s->digest_read && s->setup_complete == RDIAG_NO) {
        rd_dw_add(d, "%sThe hub says its setup is not complete, so a remote will not sync.", n ? " " : "");
        n++;
    }
    if (s->digest_read && s->setup_complete == RDIAG_UNKNOWN) {
        rd_dw_add(d, "%sThe hub has no setup complete flag, so a remote will not sync.", n ? " " : "");
        n++;
    }
    if (s->context_present == 0 && s->prefs_read) {
        rd_dw_add(d, "%sThe hub's Context file is missing.", n ? " " : "");
        n++;
    } else if (s->context_present && !s->context_indexed) {
        rd_dw_add(d, "%sThe hub's Context file is not listed in its resource index.", n ? " " : "");
        n++;
    } else if (s->context_present && s->setup_session_type0 == RDIAG_NO) {
        rd_dw_add(d, "%sThe hub's setup session is not the type a remote expects.", n ? " " : "");
        n++;
    }
    return n;
}

/* What the remote would find different from itself in a digest it was
   actually sent. A digest with no body (a 304, or any answer too broken to
   carry one) proves nothing about the account and is never counted here
   (#525). Returns how many. */
static int rd_account_problems(int mode, int account, int discovery, struct rd_dwriter *d) {
    int n = 0;
    if (mode != RDIAG_MODE_UNSEEN && mode != RDIAG_MODE_NUMERIC_3) {
        rd_dw_add(d, "The hub's mode is %s.", rd_mode_text(mode));
        n++;
    }
    if (account == RDIAG_NO) {
        rd_dw_add(d, "%sThe hub has no account id.", n ? " " : "");
        n++;
    }
    if (discovery == RDIAG_DISCOVERY_CUSTOM) {
        rd_dw_add(d, "%sThe hub's discovery server is not the stock address.", n ? " " : "");
        n++;
    } else if (discovery == RDIAG_DISCOVERY_MISSING) {
        rd_dw_add(d, "%sThe hub has no discovery server.", n ? " " : "");
        n++;
    }
    return n;
}

/* A remote compares the digest with the account and discovery server it was
   set up with. The explicit send uses the same stock provision handler as its
   charger pickup, but only after the person confirms that local setup data may
   be cleared. */
static void rd_finish_conflict(struct rdiag_verdict *v, struct rd_dwriter *d) {
    rd_set_verdict(v, RDIAG_V_ACCOUNT_CONFLICT, "The remote and the hub disagree about the account");
    rd_dw_add(d, " A remote with a screen that was set up with another hub or account shows \"An account conflict between your Harmony Remote and hub has been detected.\" Wake the remote and keep it near the hub, then press Send hub account to remote below; no cradle is needed. The hub sends its account to the chosen remote, which may clear its local setup data and sync again. If the conflict remains, restart the remote with a 15-second Off hold. Do not factory reset before trying the explicit send.");
}

void rdiag_classify(const struct rdiag_static *s, const struct rdiag_events *e,
        int capture_state, struct rdiag_verdict *v) {
    struct rd_dwriter d;
    int running = capture_state == RDIAG_CAP_RUNNING;
    int ran = capture_state != RDIAG_CAP_NONE;
    d.buf = v->detail;
    d.cap = sizeof(v->detail);
    d.len = 0;
    v->detail[0] = 0;
    v->repair = RDIAG_REPAIR_NONE;

    /* The sync finished: nothing about the saved state matters now. */
    if (ran && e->sync_end && e->end_at >= e->ask_at) {
        rd_set_verdict(v, RDIAG_V_COMPLETED, "Setup and sync completed");
        rd_dw_add(&d, "The remote asked the hub for its setup, received it and finished syncing.");
        if (e->fetch_failed) {
            rd_dw_add(&d, " The hub could not serve %s, which the remote skipped.",
                e->failed_what[0] ? e->failed_what : "one request");
        }
        rd_dw_add(&d, " If the remote's screen still shows the setup screen, hold Off for about 15 seconds to restart it.");
        return;
    }

    /* The hub's saved state first: nothing the remote does helps until it is right. */
    if (rd_static_problems(s, &d) || (s->prefs_read && s->account_id == RDIAG_NO)) {
        int rules = rdiag_doctor_rules(s);
        rd_set_verdict(v, RDIAG_V_HUB_STATE_INVALID, "The hub's saved setup is not valid");
        if (s->prefs_read && s->account_id == RDIAG_NO)
            rd_dw_add(&d, "%sThe hub has no account id, and a remote builds every sync request from it.", d.len ? " " : "");
        if (rules && !(rules & RDIAG_RULE_UNFIXABLE)) {
            /* The same rules the hub runs at every boot (the hub doctor). */
            if (s->cloud_blocker == RDIAG_NO) {
                v->repair = s->mode == RDIAG_MODE_NUMERIC_2 && (rules & ~RDIAG_RULE_SEED) == RDIAG_RULE_MODE
                    ? RDIAG_REPAIR_MODE2_BLOCKER_OFF : RDIAG_REPAIR_DOCTOR_BLOCKER_OFF;
                rd_dw_add(&d, " Turn the cloud blocker on in Settings, System first: with it off, mode 3 would make the hub try Logitech's servers. Then run this check again to repair the hub's setup.");
                return;
            }
            if (s->cloud_blocker == RDIAG_YES) {
                if (s->doctor_reboot_capped) {
                    v->repair = RDIAG_REPAIR_DOCTOR_CAPPED;
                    rd_dw_add(&d, " The hub tried to repair its setup (%s) and the repair didn't stick, so it stopped restarting. Restart the hub once by hand; if this message comes back, post the remote setup check's report on GitHub. Repair hub setup is hidden while the restart cap holds.",
                        s->doctor_reboot_rule[0] ? s->doctor_reboot_rule : "setup");
                    return;
                }
                /* #278: mode 2 alone keeps its own repair and wording. */
                if (s->mode == RDIAG_MODE_NUMERIC_2 && (rules & ~RDIAG_RULE_SEED) == RDIAG_RULE_MODE) {
                    v->repair = RDIAG_REPAIR_MODE2;
                    rd_dw_add(&d, " Repair hub setup saves a copy of the hub's setup file as preferences.mode2.bak, changes the mode from 2 to 3 and restarts the hub once. Your account, remotes, devices and activities are not changed.");
                    return;
                }
                v->repair = RDIAG_REPAIR_DOCTOR;
                rd_dw_add(&d, " Repair hub setup restarts the hub once, and as it starts the hub fixes this itself:");
                if (rules & RDIAG_RULE_ACCOUNT) rd_dw_add(&d, " it gives the hub its local account id (copy kept as preferences.account.bak);");
                if (rules & RDIAG_RULE_MODE) rd_dw_add(&d, " it sets the mode to the number 3 (copy kept as preferences.mode<old>.bak);");
                if (rules & RDIAG_RULE_SESSION) rd_dw_add(&d, " it closes the setup session (copy kept as Context.json.doctor.bak);");
                if (rules & RDIAG_RULE_SEED) rd_dw_add(&d, " it adds the setup records a remote needs;");
                rd_dw_add(&d, " Your remotes, devices and activities are not changed. Then set the remote on its cradle.");
                return;
            }
        }
        rd_dw_add(&d, " Attach this report to the GitHub issue: the hub's saved setup needs repair before a remote can finish setting up. Do not factory reset the remote for this: the problem is on the hub.");
        return;
    }

    /* What the hub told the remote, then what the hub holds. A conflict is
       only ever a digest the hub actually sent whose fields differ: a 304
       (or an answer with no body) means "nothing changed", and a refusal
       is a hub fault, not a disagreement the remote can be reset out of
       (#525). */
    if (e->digest_seen) {
        if (e->digest_present &&
                rd_account_problems(e->digest_mode, e->digest_account_id, e->digest_discovery, &d)) {
            rd_finish_conflict(v, &d);
            return;
        }
        if (e->digest_reply >= 400) {
            rd_set_verdict(v, RDIAG_V_HUB_STATE_INVALID, "The hub's saved setup is not valid");
            rd_dw_add(&d, "The hub refused the remote's state request with error %d, so the remote got no digest to compare. Do not factory reset the remote for this: resetting it cannot fix the hub's answer. Attach this report to the GitHub issue.", e->digest_reply);
            return;
        }
        if (e->digest_present && e->digest_complete == RDIAG_NO) {
            rd_set_verdict(v, RDIAG_V_HUB_STATE_INVALID, "The hub's saved setup is not valid");
            rd_dw_add(&d, "The hub told the remote that its setup is not complete, so the remote will not sync. Attach this report to the GitHub issue: the hub's saved setup needs repair.");
            return;
        }
    }
    /* A custom or missing discovery server in the hub's own file is not a
       conflict by itself: a remote takes the hub's address when it is set up
       from it. Only a digest the remote was sent shows a disagreement. A
       missing account id is a hub fault, handled above. */
    d.len = 0;
    v->detail[0] = 0;

    if (ran && e->fetch_failed) {
        rd_set_verdict(v, RDIAG_V_FETCH_FAILED, "Something failed while the remote set up");
        rd_dw_add(&d, "The hub could not answer the remote's request for %s.",
            e->failed_what[0] ? e->failed_what : "a resource");
        if (e->fetch_failed > 1) rd_dw_add(&d, " %d requests failed in all.", e->fetch_failed);
        rd_dw_add(&d, " Attach this report to the GitHub issue so the missing item can be added.");
        return;
    }

    if (s->remotes_read && s->screen_remotes == 0 && !e->asked && !e->sync_started) {
        rd_set_verdict(v, RDIAG_V_NO_SCREEN_REMOTE, "No remote with a screen is paired");
        rd_dw_add(&d, "Only a remote with a screen asks the hub for its setup. Pair it from Remotes first, then run this check.");
        return;
    }

    if (!ran) {
        rd_set_verdict(v, RDIAG_V_READY, "The hub's setup looks right");
        rd_dw_add(&d, "The hub holds everything a remote with a screen checks for. Start the 5 minute check, then lift the remote off its cradle for 15 seconds and set it back, to see what the remote does.");
        return;
    }

    if (!e->asked && !e->sync_started) {
        if (running) {
            rd_set_verdict(v, RDIAG_V_WAITING, "Waiting for the remote");
            rd_dw_add(&d, "The check is running. Lift the remote off its powered cradle for 15 seconds, then set it back on the cradle near the hub.");
        } else {
            rd_set_verdict(v, RDIAG_V_NEVER_ASKED, "The remote never asked the hub for its setup");
            rd_dw_add(&d, "During the check the hub saw no request from the remote. Make sure the cradle has power and the remote is close to the hub. Hold Off for about 15 seconds to restart the remote, then set it back on the cradle and run the check again.");
            if (e->link_loss) rd_dw_add(&d, " The radio logged %d link %s, so the remote may be too far from the hub.", e->link_loss, e->link_loss == 1 ? "loss" : "losses");
        }
        return;
    }

    if (e->sync_started && !e->sync_end) {
        if (running) {
            rd_set_verdict(v, RDIAG_V_SYNCING, "The remote is syncing");
            rd_dw_add(&d, "The remote asked for its setup and has started to pull it from the hub. Wait for the check to finish.");
        } else {
            rd_set_verdict(v, RDIAG_V_SYNC_UNFINISHED, "The sync started but did not finish");
            rd_dw_add(&d, "The remote began to pull its setup from the hub and then stopped before it ended the sync. Restart the remote with the 15 second Off hold and set it back on the cradle. Attach this report if it happens again.");
            if (e->link_loss) rd_dw_add(&d, " The radio logged %d link %s.", e->link_loss, e->link_loss == 1 ? "loss" : "losses");
        }
        return;
    }

    /* The hub's last word was "nothing changed" and the remote fetched
       nothing after it: it believes it is already current (#525). Checked
       only once the capture is over; while it runs the remote may yet
       start. A new background or an activity save publishes a new version,
       which is what unsticks it, so say that instead of resetting it. */
    if (!running && e->digest_unchanged &&
            (!e->sync_started || e->sync_at < e->digest_unchanged_at)) {
        rd_set_verdict(v, RDIAG_V_UNCHANGED_NO_SYNC, "The remote was told nothing changed, so it didn't sync");
        rd_dw_add(&d, "The hub answered the remote's state check with \"not changed\" (304), so the remote fetched nothing. That answer is right only if the remote really has the hub's current version; if you have just changed the background or the activities, the remote believes it is up to date even though it never finished fetching. Do not factory reset the remote for this. Change the background again (or save the activities again), then put the remote back on its cradle near the hub and let it sync.");
        if (e->link_loss) rd_dw_add(&d, " The radio logged %d link %s right around then.", e->link_loss, e->link_loss == 1 ? "loss" : "losses");
        return;
    }

    if (!e->sync_started) {
        if (running) {
            rd_set_verdict(v, RDIAG_V_WAITING_FOR_SYNC, "The remote asked; waiting for it to sync");
            rd_dw_add(&d, "The remote asked the hub for its setup and the hub answered. Wait to see whether it starts to sync.");
        } else {
            rd_set_verdict(v, RDIAG_V_STOPPED_BEFORE_SYNC, "The hub answered, then the remote stopped");
            if (e->provision_reply && e->provision_reply != 200) {
                rd_dw_add(&d, "The remote asked for its setup and the hub answered with error %d, so the remote did not go on. ", e->provision_reply);
            } else {
                rd_dw_add(&d, "The remote asked for its setup and the hub answered, but the remote did not start to sync. ");
            }
            rd_dw_add(&d, "Keep the remote close to the hub, hold Off for about 15 seconds to restart it, then set it back on the cradle and run the check again.");
            if (e->link_loss) rd_dw_add(&d, " The radio logged %d link %s right around then.", e->link_loss, e->link_loss == 1 ? "loss" : "losses");
        }
        return;
    }

    /* Ended the sync, but not after the hub answered it. */
    rd_set_verdict(v, RDIAG_V_COMPLETED, "Setup and sync completed");
    rd_dw_add(&d, "The remote asked for its setup and finished syncing.");
}

void rdiag_diagnose_text(const char *capture, const struct rdiag_static *s,
        int capture_state, struct rdiag_events *e, struct rdiag_verdict *v) {
    rdiag_events_init(e);
    rdiag_scan_capture(capture, e);
    rdiag_classify(s, e, capture_state, v);
}

int rdiag_parse_request(const char *body, int *action, int *restart) {
    char word[24];
    int r;
    if (action) *action = 0;
    if (restart) *restart = 0;
    if (!body || !action) return -1;
    if (json_top_string(body, "action", word, sizeof(word)) != 1) return -1;
    if (strcmp(word, "start") == 0) *action = 1;
    else if (strcmp(word, "stop") == 0) *action = 2;
    else if (strcmp(word, "repair_hub_setup") == 0) *action = 3;
    else if (strcmp(word, "send_hub_account") == 0) *action = 4;
    else return -1;
    r = json_top_bool(body, "restart", 0);
    if (restart) *restart = r == 1;
    return 0;
}
