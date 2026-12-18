#ifndef WEBUI_REMOTE_DIAG_H
#define WEBUI_REMOTE_DIAG_H

/*
 * Remote setup diagnostics (#422, #380, #278): the pure part. Nothing here
 * opens a file, forks or talks to the hub, so the unit tests and the fuzz
 * target link it alone. routes_remote_diag.c reads the hub's files, runs the
 * live capture and sends the answer.
 *
 *   rdiag_redact / rdiag_line_wanted   what a capture keeps and how it is masked
 *   rdiag_*_parse                      the hub's saved provisioning state
 *   rdiag_scan_capture                 what a captured log shows happened
 *   rdiag_classify                     the plain-English verdict
 */

#include <stddef.h>

/* A captured line is cut to this many bytes after masking. */
#define RDIAG_MAX_LINE 400
/* The longest raw line looked at; the rest of a longer one is dropped. */
#define RDIAG_RAW_LINE 1024

/* Masks the private parts of one log line into out (always NUL-terminated,
   never longer than outlen) and returns the length written. Masked: emails,
   Wi-Fi names and passphrases, MAC addresses, IP addresses other than
   loopback, account, remote and hub ids, tokens, webhook ids and URLs, and a
   remote's serial number. The words present, missing, absent, unset, true and
   false after an id key are the hub's own labels and are kept: the verdict
   reads them. */
size_t rdiag_redact(const char *in, char *out, size_t outlen);

/* 1 when a capture keeps this line: the remote's setup and sync traffic, the
   hub's own notes about it, and the radio's pairing and link events. The
   routine status poll (connect.statedigest?get) and rf.info are dropped. */
int rdiag_line_wanted(const char *line);

enum rdiag_tri { RDIAG_UNKNOWN = -1, RDIAG_NO = 0, RDIAG_YES = 1 };

/* provision/preferences "mode", and the same label in the hub's own notes. */
enum rdiag_mode {
    RDIAG_MODE_UNSEEN = 0,
    RDIAG_MODE_NUMERIC_3,
    RDIAG_MODE_STRING_3,
    RDIAG_MODE_UNSET,
    RDIAG_MODE_OTHER,
    /* #278: the stock "Extender" mode of a hub that Logitech's cloud
       activated for a remote. It has no resource or sync path, so a remote
       pairs with it and never syncs. */
    RDIAG_MODE_NUMERIC_2
};

enum rdiag_discovery {
    RDIAG_DISCOVERY_UNSEEN = 0,
    RDIAG_DISCOVERY_STOCK,
    RDIAG_DISCOVERY_CUSTOM,
    RDIAG_DISCOVERY_MISSING
};

/* The hub's saved state, read without ever keeping a credential or an id. */
struct rdiag_static {
    int prefs_read;                /* provision/preferences was readable */
    int mode;                      /* enum rdiag_mode */
    int mode_number;               /* the mode when it is a whole number 0-9, else -1 */
    int remote_id;                 /* RDIAG_YES a positive whole number (or its text), RDIAG_NO not */
    int account_id;                /* RDIAG_YES present, RDIAG_NO missing */
    int discovery;                 /* enum rdiag_discovery */
    int digest_read;               /* statedigest was readable */
    int setup_complete;            /* statedigest isSetupComplete: tri-state */
    int digest_mode;               /* enum rdiag_mode, from statedigest */
    int digest_account_id;         /* tri-state */
    int digest_discovery;          /* enum rdiag_discovery */
    int context_present;           /* Context.json exists */
    int context_indexed;           /* index.json lists Context */
    int setup_session_type0;       /* Context SetupSession.Type == 0, tri-state */
    int remotes_read;              /* rf.info answered */
    int screen_remotes;            /* paired remotes with a screen (EquadID 16417) */
    int cloud_blocker;             /* cloud blocker on: RDIAG_YES, off: RDIAG_NO, not read: unknown */
    int doctor_reboot_capped;      /* the doctor's reboot cap holds: a recent restart did not stick */
    char doctor_reboot_rule[16];   /* the rule named in the doctor's reboot record */
};

void rdiag_static_init(struct rdiag_static *s);

/* Writes into out the provision/preferences text with its top-level "mode"
   changed from the number 2 to the number 3, and nothing else changed: the
   value is found by walking the JSON (strings and nesting), then that one
   token is replaced, so every other byte is kept. 0 on success. -1, with out
   empty, when the text is not a JSON object, its mode is not the number 2
   (the text "2", 0, 1, 4 and a missing mode are all refused), or out is too
   small (it needs strlen(text) + 1). #278 */
int rdiag_prefs_set_mode3(const char *text, char *out, size_t outlen);
void rdiag_prefs_parse(const char *text, struct rdiag_static *s);
void rdiag_digest_parse(const char *text, struct rdiag_static *s);
void rdiag_context_parse(const char *text, struct rdiag_static *s);
int rdiag_index_has_context(const char *text);
/* Counts the paired remotes with a screen in hal's rf.info reply; -1 when the
   reply is not a successful one. */
int rdiag_rfinfo_screen_remotes(const char *reply);
/* "stock", "custom" or "missing" for a discovery server address. */
int rdiag_discovery_kind(const char *uri);

/* What a captured log shows. Order numbers are the line number of the last
   time the thing happened, so "after" can be told. */
struct rdiag_events {
    int lines;
    int asked;                     /* the remote asked for getProvisionInfo */
    int ask_at;
    int answered;                  /* the hub answered it with 200 */
    int provision_reply;           /* the last getProvisionInfo reply code, 0 none */
    int provision_mode;            /* enum rdiag_mode in the last answer */
    int digest_seen;               /* statedigest answers to the remote */
    int digest_absent;             /* the last one had no digest */
    int digest_present;            /* a statedigest with a body was sent; the digest_* fields are its */
    int digest_at;                 /* line number of the last statedigest answer */
    int digest_unchanged;          /* the last statedigest answer was 304: nothing changed */
    int digest_unchanged_at;       /* line number of the last 304 */
    int digest_mode;               /* enum rdiag_mode */
    int digest_account_id;         /* tri-state: present / missing */
    int digest_discovery;          /* enum rdiag_discovery */
    int digest_complete;           /* tri-state: isSetupComplete */
    int digest_reply;              /* the last reply code, 0 none */
    int session_seen;
    int session_complete;          /* tri-state */
    char session_reason[96];
    int sync_started;              /* the remote began pulling resources */
    int sync_at;
    int sync_end;                  /* the remote ended its sync */
    int end_at;
    int capability_at;             /* line of the last resource served (CapabilityList) */
    int link_loss_before_sync;     /* link losses logged before the sync started */
    int fetch_failed;              /* requests the hub could not serve or answered with an error */
    int fail_at;
    char failed_what[64];          /* the first thing that failed */
    int link_loss;
    int link_established;
    int pairing_completed;
    int pairing_failed;
};

void rdiag_events_init(struct rdiag_events *e);
void rdiag_scan_capture(const char *text, struct rdiag_events *e);

enum rdiag_capture_state {
    RDIAG_CAP_NONE = 0,            /* no capture was run since the hub started */
    RDIAG_CAP_RUNNING,
    RDIAG_CAP_DONE                 /* stopped, timed out, full or ended */
};

/* A repair the hub can do for the problem a verdict names (#278). */
enum rdiag_repair {
    RDIAG_REPAIR_NONE = 0,
    /* Setup mode 2 with the cloud blocker on: "Repair hub setup" is offered. */
    RDIAG_REPAIR_MODE2,
    /* Setup mode 2 with the cloud blocker off: not offered, the cloud
       blocker comes first. */
    RDIAG_REPAIR_MODE2_BLOCKER_OFF,
    /* Any other problem the hub doctor fixes at boot (netservicestarter.lua
       offlineSetup): "Repair hub setup" restarts the hub so it runs. */
    RDIAG_REPAIR_DOCTOR,
    RDIAG_REPAIR_DOCTOR_BLOCKER_OFF,
    /* The doctor's reboot cap holds (a recent repair did not stick):
       "Repair hub setup" is hidden, and the check says to restart by hand. */
    RDIAG_REPAIR_DOCTOR_CAPPED
};

/* The hub doctor's rules, as netservicestarter.lua applies them at boot
   (offlineSetup.repairAccountId, repairMode2Preferences, repairSetupSession,
   ensureMinimalOfflineSetup). A bit set: a hub can match several. The
   diagnostic and the boot read the same rules so they can never disagree. */
enum rdiag_rule {
    RDIAG_RULE_ACCOUNT = 1,        /* no account id, remoteId a whole number: add hub-local-<remoteId> */
    RDIAG_RULE_MODE = 2,           /* mode 0, 1, 2, 4, the text "3" or none, with an account: the number 3 */
    RDIAG_RULE_SESSION = 4,        /* Context SetupSession.Type not 0: set it to 0 */
    RDIAG_RULE_SEED = 8,           /* Context missing or the setup flag not true: seeded on mode 3 */
    RDIAG_RULE_UNFIXABLE = 16      /* a problem none of the rules reaches */
};

/* The rules that match the saved state (enum rdiag_rule bits), 0 for none.
   The cloud blocker is not part of it: every rule needs it on. */
int rdiag_doctor_rules(const struct rdiag_static *s);

/* The doctor's reboot record (/data/codex/hub-doctor-reboot), in the same
   shape netservicestarter.lua writes: {"rule":"mode","time":...,"uptime":...,
   "skips":...}. 1 when parsed, 0 when unreadable or malformed. */
#define RDIAG_DOCTOR_REBOOT_CAP_SECONDS 3600L
#define RDIAG_DOCTOR_REBOOT_VALID_EPOCH_MIN 1700000000L
#define RDIAG_DOCTOR_REBOOT_UNSET_UPTIME_MAX 600L
#define RDIAG_DOCTOR_REBOOT_MAX_UNSET_SKIPS 5
int rdiag_doctor_reboot_parse(const char *text, char *rule, size_t rulelen,
        long *last_epoch, long *last_uptime, int *skips);
/* 1 while the doctor's restart cap holds for that record at now_epoch:
   inside an hour, or written at boot uptime under ten minutes with an unset
   clock until the skipped-boot count lets a retry through. */
int rdiag_doctor_reboot_capped(long now_epoch, long last_epoch, long last_uptime, int skips);

struct rdiag_verdict {
    const char *code;              /* stable: the web UI and the tests key on it */
    const char *title;
    char detail[640];              /* plain English: what it means and what to do */
    int repair;                    /* enum rdiag_repair */
};

/* The verdict codes. */
#define RDIAG_V_READY "ready"
#define RDIAG_V_NO_SCREEN_REMOTE "no_screen_remote"
#define RDIAG_V_HUB_STATE_INVALID "hub_state_invalid"
#define RDIAG_V_WAITING "waiting"
#define RDIAG_V_WAITING_FOR_SYNC "waiting_for_sync"
#define RDIAG_V_SYNCING "syncing"
#define RDIAG_V_NEVER_ASKED "never_asked"
#define RDIAG_V_STOPPED_BEFORE_SYNC "stopped_before_sync"
#define RDIAG_V_ACCOUNT_CONFLICT "account_conflict"
#define RDIAG_V_UNCHANGED_NO_SYNC "unchanged_no_sync"
#define RDIAG_V_FETCH_FAILED "fetch_failed"
#define RDIAG_V_SYNC_UNFINISHED "sync_unfinished"
#define RDIAG_V_COMPLETED "completed"

/* The hub itself, as numbers: how long it has been up and how much memory it
   has (#525: a self-restart minutes before a report otherwise masquerades as
   a remote that simply stopped). -1 where a value could not be read. */
struct rdiag_hubinfo {
    long uptime_seconds;           /* /proc/uptime */
    long mem_total_kb;             /* /proc/meminfo MemTotal */
    long mem_free_kb;              /* MemFree */
    long mem_available_kb;         /* MemAvailable, -1 on kernels without it */
};

#define RDIAG_RESTART_RECENT_SECONDS 3600

void rdiag_hubinfo_init(struct rdiag_hubinfo *h);
void rdiag_uptime_parse(const char *text, struct rdiag_hubinfo *h);
void rdiag_meminfo_parse(const char *text, struct rdiag_hubinfo *h);
/* 1 when the hub has been up less than RDIAG_RESTART_RECENT_SECONDS. */
int rdiag_hub_restarted_recently(const struct rdiag_hubinfo *h);

void rdiag_classify(const struct rdiag_static *s, const struct rdiag_events *e,
        int capture_state, struct rdiag_verdict *v);

/* One run over a capture: scan, then classify. The fuzz target's entry. */
void rdiag_diagnose_text(const char *capture, const struct rdiag_static *s,
        int capture_state, struct rdiag_events *e, struct rdiag_verdict *v);

/* The requests this route takes: {"action":"start"|"stop","restart":bool},
   {"action":"repair_hub_setup","confirm":true} and
   {"action":"send_hub_account","slot":N,"confirm":true}.
   0 and *action set to 1 (start), 2 (stop), 3 (repair_hub_setup) or
   4 (send_hub_account), else -1. */
int rdiag_parse_request(const char *body, int *action, int *restart);

#endif /* WEBUI_REMOTE_DIAG_H */
