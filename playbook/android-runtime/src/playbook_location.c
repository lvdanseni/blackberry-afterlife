/*
 * Clean-room liblocation_manager.so.1 shim for BB10 Android 4.3 on PlayBook 2.1.
 *
 * Bridges BB10's gps.default.so and libqnxlocationservice.so (29 lm_* symbols)
 * directly to PlayBook's native /pps/services/geolocation/control service
 * (/base/bin/location_manager + /base/bin/io-locp TI WL128x GNSS & Wi-Fi).
 */

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

#define LM_OK           0
#define LM_ENOMEM       1
#define LM_EINVAL       2
#define LM_EOPEN        4
#define LM_ECLOSED      6
#define LM_EWRONGTYPE   8

#define LM_REQ_LOCATION 0
#define LM_REQ_CANCEL   1
#define LM_REQ_STATUS   2
#define LM_REQ_RESET    3
#define LM_REQ_RESUME   4

#define LM_REP_ERROR    0
#define LM_REP_LOCATION 1
#define LM_REP_STATUS   2

#define LM_MAX_SATS     64

/* Validity bitmask for location reply fields */
#define HAS_LAT         (1u << 0)
#define HAS_LON         (1u << 1)
#define HAS_ACC         (1u << 2)
#define HAS_ALT         (1u << 3)
#define HAS_HEADING     (1u << 4)
#define HAS_SPEED       (1u << 5)
#define HAS_UTC         (1u << 6)
#define HAS_SATS        (1u << 7)

/* Satellite field bitmask */
#define SAT_HAS_PRN     (1u << 0)
#define SAT_HAS_CNO     (1u << 1)
#define SAT_HAS_AZ      (1u << 2)
#define SAT_HAS_EL      (1u << 3)
#define SAT_HAS_FLAGS   (1u << 4)

/* Satellite flag bits (matches lm_loc_rep_get_satellite_flag) */
#define SAT_FLAG_EPHEMERIS 0
#define SAT_FLAG_TRACKED   1
#define SAT_FLAG_USED      2
#define SAT_FLAG_ALMANAC   3

struct lm_handle_impl {
    int open;
    int fd_ctrl;
};

struct lm_req_impl {
    int type;
    char id[256];
    int has_period;
    double period;
    int has_accuracy;
    double accuracy;
    int has_provider;
    int provider;
    int background;
    int report_sat;
    int last_known;
};

struct lm_sat_info {
    uint32_t valid_mask;
    uint16_t prn;
    double cno;
    double azimuth;
    double elevation;
    uint32_t flags_mask;
};

struct lm_rep_impl {
    int type;
    char id[256];
    uint32_t valid_mask;
    double latitude;
    double longitude;
    double accuracy;
    double altitude;
    double heading;
    double speed;
    uint64_t utc;
    uint32_t num_sats;
    struct lm_sat_info sats[LM_MAX_SATS];
};

typedef struct lm_handle_impl *lm_handle_t;
typedef struct lm_req_impl    *lm_req_t;
typedef struct lm_rep_impl    *lm_rep_t;

/* --- Minimal JSON value helpers (no external dependency) --- */

static const char *skip_ws(const char *p) {
    while (p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static const char *find_json_key(const char *obj_start, const char *obj_end, const char *key) {
    size_t klen = strlen(key);
    const char *p = obj_start;
    int depth = 0;
    int in_str = 0;
    while (p < obj_end) {
        char c = *p;
        if (in_str) {
            if (c == '\\' && p + 1 < obj_end) { p += 2; continue; }
            if (c == '"') in_str = 0;
            p++;
            continue;
        }
        if (c == '"') {
            if (depth == 1 && (size_t)(obj_end - p) > klen + 2 &&
                memcmp(p + 1, key, klen) == 0 && p[1 + klen] == '"') {
                const char *after = skip_ws(p + 2 + klen);
                if (after < obj_end && *after == ':') {
                    return skip_ws(after + 1);
                }
            }
            in_str = 1;
            p++;
            continue;
        }
        if (c == '{' || c == '[') depth++;
        else if (c == '}' || c == ']') {
            depth--;
            if (depth <= 0) break;
        }
        p++;
    }
    return NULL;
}

static int parse_json_double(const char *obj, const char *end, const char *key, double *out) {
    const char *v = find_json_key(obj, end, key);
    if (!v || v >= end) return 0;
    if (*v != '-' && *v != '+' && !isdigit((unsigned char)*v)) return 0;
    char *ep = NULL;
    double d = strtod(v, &ep);
    if (ep == v) return 0;
    *out = d;
    return 1;
}

static int parse_json_u64(const char *obj, const char *end, const char *key, uint64_t *out) {
    const char *v = find_json_key(obj, end, key);
    if (!v || v >= end) return 0;
    if (!isdigit((unsigned char)*v)) return 0;
    char *ep = NULL;
    unsigned long long u = strtoull(v, &ep, 10);
    if (ep == v) return 0;
    *out = (uint64_t)u;
    return 1;
}

static int parse_json_bool(const char *obj, const char *end, const char *key, int *out) {
    const char *v = find_json_key(obj, end, key);
    if (!v || v >= end) return 0;
    if (end - v >= 4 && memcmp(v, "true", 4) == 0) { *out = 1; return 1; }
    if (end - v >= 5 && memcmp(v, "false", 5) == 0) { *out = 0; return 1; }
    if (*v == '1') { *out = 1; return 1; }
    if (*v == '0') { *out = 0; return 1; }
    return 0;
}

static void parse_satellites(struct lm_rep_impl *rep, const char *json, const char *end) {
    const char *arr = find_json_key(json, end, "satellites");
    if (!arr || arr >= end || *arr != '[') return;
    const char *p = arr + 1;
    while (p < end && rep->num_sats < LM_MAX_SATS) {
        p = skip_ws(p);
        if (p >= end || *p == ']') break;
        if (*p == ',') { p++; continue; }
        if (*p != '{') { p++; continue; }

        /* Find matching '}' for this satellite object */
        const char *o_start = p;
        int depth = 0, in_str = 0;
        while (p < end) {
            if (in_str) {
                if (*p == '\\' && p + 1 < end) { p += 2; continue; }
                if (*p == '"') in_str = 0;
            } else {
                if (*p == '"') in_str = 1;
                else if (*p == '{') depth++;
                else if (*p == '}') {
                    depth--;
                    if (depth == 0) { p++; break; }
                }
            }
            p++;
        }
        const char *o_end = p;
        struct lm_sat_info *s = &rep->sats[rep->num_sats];
        memset(s, 0, sizeof(*s));

        double d = 0.0;
        if (parse_json_double(o_start, o_end, "id", &d) ||
            parse_json_double(o_start, o_end, "prn", &d)) {
            s->prn = (uint16_t)d;
            s->valid_mask |= SAT_HAS_PRN;
        }
        if (parse_json_double(o_start, o_end, "cno", &d) ||
            parse_json_double(o_start, o_end, "snr", &d)) {
            s->cno = d;
            s->valid_mask |= SAT_HAS_CNO;
        }
        if (parse_json_double(o_start, o_end, "azimuth", &d)) {
            s->azimuth = d;
            s->valid_mask |= SAT_HAS_AZ;
        }
        if (parse_json_double(o_start, o_end, "elevation", &d)) {
            s->elevation = d;
            s->valid_mask |= SAT_HAS_EL;
        }
        int b = 0;
        if (parse_json_bool(o_start, o_end, "ephemeris", &b)) {
            if (b) s->flags_mask |= (1u << SAT_FLAG_EPHEMERIS);
            s->valid_mask |= SAT_HAS_FLAGS;
        }
        if (parse_json_bool(o_start, o_end, "tracked", &b)) {
            if (b) s->flags_mask |= (1u << SAT_FLAG_TRACKED);
            s->valid_mask |= SAT_HAS_FLAGS;
        }
        if (parse_json_bool(o_start, o_end, "used", &b)) {
            if (b) s->flags_mask |= (1u << SAT_FLAG_USED);
            s->valid_mask |= SAT_HAS_FLAGS;
        }
        if (parse_json_bool(o_start, o_end, "almanac", &b)) {
            if (b) s->flags_mask |= (1u << SAT_FLAG_ALMANAC);
            s->valid_mask |= SAT_HAS_FLAGS;
        }
        if (s->valid_mask != 0) {
            rep->num_sats++;
        }
    }
    if (rep->num_sats > 0) {
        rep->valid_mask |= HAS_SATS;
    }
}

/* --- Public liblocation_manager.so.1 API --- */

int lm_open(lm_handle_t *h) {
    if (!h) return LM_EINVAL;
    struct lm_handle_impl *impl = calloc(1, sizeof(*impl));
    if (!impl) return LM_ENOMEM;
    impl->fd_ctrl = open("/pps/services/geolocation/control", O_RDWR | O_NONBLOCK);
    if (impl->fd_ctrl < 0) {
        free(impl);
        *h = NULL;
        return LM_EOPEN;
    }
    impl->open = 1;
    *h = impl;
    return LM_OK;
}

int lm_close(lm_handle_t *h) {
    if (!h || !*h) return LM_EINVAL;
    struct lm_handle_impl *impl = *h;
    if (!impl->open) return LM_ECLOSED;
    if (impl->fd_ctrl >= 0) {
        close(impl->fd_ctrl);
        impl->fd_ctrl = -1;
    }
    impl->open = 0;
    free(impl);
    *h = NULL;
    return LM_OK;
}

int lm_get_num_fds(lm_handle_t *h, uint32_t *num) {
    if (!h || !*h || !num) return LM_EINVAL;
    if (!(*h)->open) return LM_ECLOSED;
    *num = 1;
    return LM_OK;
}

int lm_get_fds(lm_handle_t *h, int *fds, uint32_t max_fds, uint32_t *out_num) {
    if (!h || !*h || !fds || !out_num) return LM_EINVAL;
    if (!(*h)->open) return LM_ECLOSED;
    if (max_fds < 1) return LM_ENOMEM;
    fds[0] = (*h)->fd_ctrl;
    *out_num = 1;
    return LM_OK;
}

int lm_req_alloc(lm_req_t *req, int type) {
    if (!req || type < 0 || type > 4) return LM_EINVAL;
    struct lm_req_impl *r = calloc(1, sizeof(*r));
    if (!r) return LM_ENOMEM;
    r->type = type;
    snprintf(r->id, sizeof(r->id), "1");
    r->period = 1.0;
    r->has_period = 1;
    r->report_sat = 1;
    *req = r;
    return LM_OK;
}

int lm_req_free(lm_req_t *req) {
    if (!req) return LM_EINVAL;
    free(*req);
    *req = NULL;
    return LM_OK;
}

int lm_req_set_id(lm_req_t *req, const char *id) {
    if (!req || !*req || !id) return LM_EINVAL;
    snprintf((*req)->id, sizeof((*req)->id), "%s", id);
    return LM_OK;
}

int lm_loc_req_set_period(lm_req_t *req, double period) {
    if (!req || !*req) return LM_EINVAL;
    (*req)->period = (period < 0.0) ? 0.0 : period;
    (*req)->has_period = 1;
    return LM_OK;
}

int lm_loc_req_set_accuracy(lm_req_t *req, double accuracy) {
    if (!req || !*req) return LM_EINVAL;
    (*req)->accuracy = accuracy;
    (*req)->has_accuracy = 1;
    return LM_OK;
}

int lm_loc_req_set_provider_type(lm_req_t *req, int prov) {
    if (!req || !*req) return LM_EINVAL;
    (*req)->provider = prov;
    (*req)->has_provider = 1;
    return LM_OK;
}

int lm_loc_req_set_flag(lm_req_t *req, int flag, bool val) {
    if (!req || !*req) return LM_EINVAL;
    /* Verified BB10 enum: 0=background, 1=last_known, 2=report_sat */
    if (flag == 0) (*req)->background = val ? 1 : 0;
    else if (flag == 1) (*req)->last_known = val ? 1 : 0;
    else if (flag == 2) (*req)->report_sat = val ? 1 : 0;
    return LM_OK;
}

int lm_send_request(lm_handle_t *h, lm_req_t *req) {
    if (!h || !*h || !req || !*req) return LM_EINVAL;
    if (!(*h)->open || (*h)->fd_ctrl < 0) return LM_ECLOSED;

    struct lm_req_impl *r = *req;
    char buf[1024];
    int len = 0;

    if (r->type == LM_REQ_LOCATION) {
        const char *prov = "hybrid";
        if (r->has_provider) {
            if (r->provider == 1) prov = "gnss";
            else if (r->provider == 2) prov = "network";
        }
        int period_i = (int)(r->period + 0.5);
        if (period_i < 0) period_i = 0;

        char jbuf[512];
        int jn = snprintf(jbuf, sizeof(jbuf),
                          "{\"provider\":\"%s\",\"period\":%d",
                          prov, period_i);
        if (r->has_accuracy && r->accuracy > 0.0) {
            jn += snprintf(jbuf + jn, sizeof(jbuf) - (size_t)jn,
                           ",\"accuracy\":%d", (int)(r->accuracy + 0.5));
        }
        if (r->background) {
            jn += snprintf(jbuf + jn, sizeof(jbuf) - (size_t)jn,
                           ",\"background\":true");
        }
        if (r->report_sat) {
            jn += snprintf(jbuf + jn, sizeof(jbuf) - (size_t)jn,
                           ",\"report_sat\":true");
        }
        if (r->last_known) {
            jn += snprintf(jbuf + jn, sizeof(jbuf) - (size_t)jn,
                           ",\"last_known\":true");
        }
        snprintf(jbuf + jn, sizeof(jbuf) - (size_t)jn, "}");

        len = snprintf(buf, sizeof(buf),
                       "@control\nmsg::location\nid::%s\ndat:json:%s\n",
                       r->id[0] ? r->id : "1", jbuf);
    } else if (r->type == LM_REQ_CANCEL) {
        len = snprintf(buf, sizeof(buf),
                       "@control\nmsg::cancel\nid::%s\n",
                       r->id[0] ? r->id : "1");
    } else if (r->type == LM_REQ_RESET) {
        len = snprintf(buf, sizeof(buf),
                       "@control\nmsg::reset\nid::%s\ndat:json:{\"reset_type\":\"cold\"}\n",
                       r->id[0] ? r->id : "1");
    } else {
        return LM_OK;
    }

    if (len <= 0) return LM_EINVAL;
    ssize_t w = write((*h)->fd_ctrl, buf, (size_t)len);
    return (w == len) ? LM_OK : LM_EOPEN;
}

int lm_rep_alloc(lm_rep_t *rep) {
    if (!rep) return LM_EINVAL;
    struct lm_rep_impl *r = calloc(1, sizeof(*r));
    if (!r) return LM_ENOMEM;
    *rep = r;
    return LM_OK;
}

int lm_rep_free(lm_rep_t *rep) {
    if (!rep) return LM_EINVAL;
    free(*rep);
    *rep = NULL;
    return LM_OK;
}

int lm_rep_get_type(lm_rep_t *rep, int *type) {
    if (!rep || !*rep || !type) return LM_EINVAL;
    *type = (*rep)->type;
    return LM_OK;
}

int lm_get_reply(lm_handle_t *h, fd_set *rfds, lm_rep_t *rep) {
    if (!h || !*h || !rfds || !rep || !*rep) return LM_EINVAL;
    if (!(*h)->open || (*h)->fd_ctrl < 0) return LM_ECLOSED;

    struct lm_rep_impl *r = *rep;
    memset(r, 0, sizeof(*r));
    r->type = LM_REP_ERROR;

    if (!FD_ISSET((*h)->fd_ctrl, rfds)) {
        return LM_EINVAL;
    }

    char buf[8192];
    ssize_t n = read((*h)->fd_ctrl, buf, sizeof(buf) - 1);
    if (n <= 0) return LM_EINVAL;
    buf[n] = '\0';

    /* Find "dat:json:{" in PPS object */
    const char *j = strstr(buf, "dat:json:");
    if (!j) {
        j = strchr(buf, '{');
    } else {
        j += 9;
    }
    if (!j || *j != '{') {
        return LM_EINVAL;
    }
    const char *jend = buf + n;

    /* Check for error response */
    if (find_json_key(j, jend, "errCode") != NULL || strstr(buf, "err::") != NULL) {
        r->type = LM_REP_ERROR;
        return LM_OK;
    }

    double d = 0.0;
    uint64_t u = 0;
    if (parse_json_double(j, jend, "latitude", &d)) { r->latitude = d; r->valid_mask |= HAS_LAT; }
    if (parse_json_double(j, jend, "longitude", &d)) { r->longitude = d; r->valid_mask |= HAS_LON; }
    if (parse_json_double(j, jend, "accuracy", &d)) { r->accuracy = d; r->valid_mask |= HAS_ACC; }
    if (parse_json_double(j, jend, "altitude", &d)) { r->altitude = d; r->valid_mask |= HAS_ALT; }
    if (parse_json_double(j, jend, "heading", &d)) { r->heading = d; r->valid_mask |= HAS_HEADING; }
    if (parse_json_double(j, jend, "speed", &d)) { r->speed = d; r->valid_mask |= HAS_SPEED; }
    if (parse_json_u64(j, jend, "utc", &u) || parse_json_u64(j, jend, "timestamp", &u)) {
        r->utc = u;
        r->valid_mask |= HAS_UTC;
    } else if (r->valid_mask & (HAS_LAT | HAS_LON)) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        r->utc = (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
        r->valid_mask |= HAS_UTC;
    }
    parse_satellites(r, j, jend);

    if (r->valid_mask != 0) {
        r->type = LM_REP_LOCATION;
        return LM_OK;
    }
    return LM_EINVAL;
}

static int check_loc_rep(lm_rep_t *rep, uint32_t bit) {
    if (!rep || !*rep) return LM_EINVAL;
    if ((*rep)->type != LM_REP_LOCATION) return LM_EWRONGTYPE;
    if (((*rep)->valid_mask & bit) == 0) return LM_EINVAL;
    return LM_OK;
}

int lm_loc_rep_get_latitude(lm_rep_t *rep, double *out) {
    int rc = check_loc_rep(rep, HAS_LAT);
    if (rc != LM_OK || !out) return rc ? rc : LM_EINVAL;
    *out = (*rep)->latitude;
    return LM_OK;
}

int lm_loc_rep_get_longitude(lm_rep_t *rep, double *out) {
    int rc = check_loc_rep(rep, HAS_LON);
    if (rc != LM_OK || !out) return rc ? rc : LM_EINVAL;
    *out = (*rep)->longitude;
    return LM_OK;
}

int lm_loc_rep_get_accuracy(lm_rep_t *rep, double *out) {
    int rc = check_loc_rep(rep, HAS_ACC);
    if (rc != LM_OK || !out) return rc ? rc : LM_EINVAL;
    *out = (*rep)->accuracy;
    return LM_OK;
}

int lm_loc_rep_get_altitude(lm_rep_t *rep, double *out) {
    int rc = check_loc_rep(rep, HAS_ALT);
    if (rc != LM_OK || !out) return rc ? rc : LM_EINVAL;
    *out = (*rep)->altitude;
    return LM_OK;
}

int lm_loc_rep_get_heading(lm_rep_t *rep, double *out) {
    int rc = check_loc_rep(rep, HAS_HEADING);
    if (rc != LM_OK || !out) return rc ? rc : LM_EINVAL;
    *out = (*rep)->heading;
    return LM_OK;
}

int lm_loc_rep_get_speed(lm_rep_t *rep, double *out) {
    int rc = check_loc_rep(rep, HAS_SPEED);
    if (rc != LM_OK || !out) return rc ? rc : LM_EINVAL;
    *out = (*rep)->speed;
    return LM_OK;
}

int lm_loc_rep_get_utc(lm_rep_t *rep, uint64_t *out) {
    int rc = check_loc_rep(rep, HAS_UTC);
    if (rc != LM_OK || !out) return rc ? rc : LM_EINVAL;
    *out = (*rep)->utc;
    return LM_OK;
}

int lm_loc_rep_get_num_satellites(lm_rep_t *rep, uint32_t *out) {
    int rc = check_loc_rep(rep, HAS_SATS);
    if (rc != LM_OK || !out) return rc ? rc : LM_EINVAL;
    *out = (*rep)->num_sats;
    return LM_OK;
}

int lm_loc_rep_get_satellite_prn(lm_rep_t *rep, uint32_t idx, uint16_t *out) {
    int rc = check_loc_rep(rep, HAS_SATS);
    if (rc != LM_OK || !out || idx >= (*rep)->num_sats) return rc ? rc : LM_EINVAL;
    if (!((*rep)->sats[idx].valid_mask & SAT_HAS_PRN)) return LM_EINVAL;
    *out = (*rep)->sats[idx].prn;
    return LM_OK;
}

int lm_loc_rep_get_satellite_cno(lm_rep_t *rep, uint32_t idx, double *out) {
    int rc = check_loc_rep(rep, HAS_SATS);
    if (rc != LM_OK || !out || idx >= (*rep)->num_sats) return rc ? rc : LM_EINVAL;
    if (!((*rep)->sats[idx].valid_mask & SAT_HAS_CNO)) return LM_EINVAL;
    *out = (*rep)->sats[idx].cno;
    return LM_OK;
}

int lm_loc_rep_get_satellite_azimuth(lm_rep_t *rep, uint32_t idx, double *out) {
    int rc = check_loc_rep(rep, HAS_SATS);
    if (rc != LM_OK || !out || idx >= (*rep)->num_sats) return rc ? rc : LM_EINVAL;
    if (!((*rep)->sats[idx].valid_mask & SAT_HAS_AZ)) return LM_EINVAL;
    *out = (*rep)->sats[idx].azimuth;
    return LM_OK;
}

int lm_loc_rep_get_satellite_elevation(lm_rep_t *rep, uint32_t idx, double *out) {
    int rc = check_loc_rep(rep, HAS_SATS);
    if (rc != LM_OK || !out || idx >= (*rep)->num_sats) return rc ? rc : LM_EINVAL;
    if (!((*rep)->sats[idx].valid_mask & SAT_HAS_EL)) return LM_EINVAL;
    *out = (*rep)->sats[idx].elevation;
    return LM_OK;
}

int lm_loc_rep_get_satellite_flag(lm_rep_t *rep, uint32_t idx, int flag, bool *out) {
    int rc = check_loc_rep(rep, HAS_SATS);
    if (rc != LM_OK || !out || idx >= (*rep)->num_sats || flag < 0 || flag > 3) {
        return rc ? rc : LM_EINVAL;
    }
    if (!((*rep)->sats[idx].valid_mask & SAT_HAS_FLAGS)) return LM_EINVAL;
    *out = (((*rep)->sats[idx].flags_mask & (1u << flag)) != 0);
    return LM_OK;
}
