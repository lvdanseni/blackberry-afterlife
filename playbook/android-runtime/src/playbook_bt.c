/*
 * Clean-room libbtapi.so.1 shim for BB10 Android 4.3 on PlayBook 2.1.
 *
 * Bridges BB10's bluetooth.default.so (99 symbols) to PlayBook's native
 * /pps/services/bluetooth/{control,settings,status,remote_devices} managed
 * by /base/usr/sbin/pps-bluetooth and /base/sbin/io-bluetooth (TI WL1273
 * Bluetooth 2.1+EDR).
 *
 * PlayBook's TI WL1273 has no Bluetooth Low Energy (BLE/GATT) hardware, so
 * classic BR/EDR adapter control, discovery, pairing, and remote device
 * queries are bridged live while BLE/GATT operations return ENOSYS cleanly.
 */

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* BB10 BT_EVT_* codes verified against bluetooth.default.so and libbtapi.so.1 */
#define BT_EVT_ACCESS_CHANGED         0
#define BT_EVT_RADIO_SHUTDOWN         1
#define BT_EVT_RADIO_INIT             2
#define BT_EVT_PAIRING_COMPLETE       4
#define BT_EVT_DEVICE_ADDED           5
#define BT_EVT_DEVICE_DELETED         6
#define BT_EVT_SERVICE_CONNECTED      7
#define BT_EVT_SERVICE_DISCONNECTED   8
#define BT_EVT_FAULT                  9
#define BT_EVT_DEVICE_CONNECTED       10
#define BT_EVT_DEVICE_DISCONNECTED    11
#define BT_EVT_NAME_UPDATED           12
#define BT_EVT_SERVICES_UPDATED       16
#define BT_EVT_PAIRING_DELETED        19
#define BT_EVT_PAIRING_STARTED        20
#define BT_EVT_PAIRING_FAILED         21
#define BT_EVT_NAME_QUERY_STARTED     22
#define BT_EVT_NAME_QUERY_COMPLETE    23
#define BT_EVT_INQUIRY_RESULT         24

/* Discovery retrieve flags */
#define BT_DISC_CACHED                0x01
#define BT_DISC_PAIRED                0x02
#define BT_DISC_CONNECTED             0x04

/* Device types (matches bt_rdev_get_type) */
#define BT_DEVICE_TYPE_LE_PUBLIC      0
#define BT_DEVICE_TYPE_LE_PRIVATE     1
#define BT_DEVICE_TYPE_REGULAR        2

/* Local device CoD: Portable/Handheld Computer + Networking/Audio */
#define PLAYBOOK_LOCAL_COD            0x001A011Cu

typedef void (*bt_device_cb_t)(const int event, const char *bt_addr, const char *event_data);
typedef void (*bt_async_cb_t)(void *user_data, int status);

/* =========================================================================
 * 1. Intrusive Circular Doubly-Linked List (listdl_*)
 * Exact layout: offset 0 = prev (tail on head), offset 4 = next (head on head)
 * ========================================================================= */

typedef struct listdl_node {
    struct listdl_node *prev;
    struct listdl_node *next;
} listdl_node_t;

typedef listdl_node_t listdl_t;

void listdl_init(listdl_t *list) {
    if (!list) return;
    list->prev = list;
    list->next = list;
}

int listdl_node_init(listdl_node_t *node) {
    if (!node) return 0;
    node->prev = NULL;
    node->next = NULL;
    return 1;
}

int listdl_is_empty(const listdl_t *list) {
    if (!list) return 1;
    return (list->next == list) ? 1 : 0;
}

listdl_node_t *listdl_begin(listdl_t *list) {
    if (!list) return NULL;
    return list->next;
}

listdl_node_t *listdl_end(listdl_t *list) {
    return list;
}

void listdl_push_back(listdl_t *list, listdl_node_t *node) {
    if (!list || !node) return;
    listdl_node_t *tail = list->prev;
    tail->next = node;
    node->prev = tail;
    node->next = list;
    list->prev = node;
}

void listdl_node_unlist(listdl_node_t *node) {
    if (!node) return;
    if (node->prev && node->next) {
        node->prev->next = node->next;
        node->next->prev = node->prev;
    }
    node->prev = NULL;
    node->next = NULL;
}

listdl_node_t *listdl_pop_first(listdl_t *list) {
    if (!list || list->next == list) return NULL;
    listdl_node_t *first = list->next;
    listdl_node_unlist(first);
    return first;
}

uint32_t listdl_size(listdl_t *list) {
    if (!list) return 0;
    uint32_t n = 0;
    listdl_node_t *it = list->next;
    while (it && it != list && n < 20000) {
        n++;
        it = it->next;
    }
    return n;
}

/* =========================================================================
 * 2. Async Job Queue (btjobq_*)
 * ========================================================================= */

typedef struct btjob_entry {
    listdl_node_t node;
    void *job;
    void *client;
    int job_id;
} btjob_entry_t;

static pthread_mutex_t g_jobq_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_jobq_exec_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_jobq_cv = PTHREAD_COND_INITIALIZER;
static listdl_t        g_jobq_clients;
static listdl_t        g_jobq_pending;
static int             g_jobq_inited = 0;
static int             g_jobq_running = 0;
static int             g_jobq_next_id = 1;
static pthread_t       g_jobq_thread;

static void *btjobq_worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_jobq_mu);
        while (g_jobq_running && listdl_is_empty(&g_jobq_pending)) {
            pthread_cond_wait(&g_jobq_cv, &g_jobq_mu);
        }
        if (!g_jobq_running && listdl_is_empty(&g_jobq_pending)) {
            pthread_mutex_unlock(&g_jobq_mu);
            break;
        }
        btjob_entry_t *ent = (btjob_entry_t *)listdl_pop_first(&g_jobq_pending);
        pthread_mutex_unlock(&g_jobq_mu);

        if (ent) {
            pthread_mutex_lock(&g_jobq_exec_mu);
            if (ent->job) {
                void (**fn_ptr)(void *) = (void (**)(void *))ent->job;
                if (*fn_ptr) {
                    (*fn_ptr)(ent->job);
                }
            }
            pthread_mutex_unlock(&g_jobq_exec_mu);
            free(ent);
        }
    }
    return NULL;
}

int btjobq_register(void *client_node) {
    if (!client_node) return EINVAL;
    listdl_node_t *cn = (listdl_node_t *)client_node;

    pthread_mutex_lock(&g_jobq_mu);
    if (!g_jobq_inited) {
        listdl_init(&g_jobq_clients);
        listdl_init(&g_jobq_pending);
        g_jobq_inited = 1;
    }
    if (cn->prev || cn->next) {
        pthread_mutex_unlock(&g_jobq_mu);
        return EBUSY;
    }
    listdl_node_init(cn);
    listdl_push_back(&g_jobq_clients, cn);
    if (!g_jobq_running) {
        g_jobq_running = 1;
        if (pthread_create(&g_jobq_thread, NULL, btjobq_worker, NULL) != 0) {
            g_jobq_running = 0;
            listdl_node_unlist(cn);
            pthread_mutex_unlock(&g_jobq_mu);
            return ENOMEM;
        }
    }
    pthread_mutex_unlock(&g_jobq_mu);
    return 0;
}

void btjobq_unregister(void *client_node) {
    if (!client_node) return;
    listdl_node_t *cn = (listdl_node_t *)client_node;
    int stop_thread = 0;
    pthread_t th = 0;

    pthread_mutex_lock(&g_jobq_mu);
    if (!g_jobq_inited) {
        pthread_mutex_unlock(&g_jobq_mu);
        return;
    }
    listdl_node_unlist(cn);

    /* Remove any queued jobs belonging to this client */
    listdl_node_t *it = listdl_begin(&g_jobq_pending);
    while (it && it != listdl_end(&g_jobq_pending)) {
        listdl_node_t *next = it->next;
        btjob_entry_t *ent = (btjob_entry_t *)it;
        if (ent->client == client_node) {
            listdl_node_unlist(it);
            free(ent);
        }
        it = next;
    }

    if (listdl_is_empty(&g_jobq_clients) && g_jobq_running) {
        g_jobq_running = 0;
        th = g_jobq_thread;
        stop_thread = 1;
        pthread_cond_broadcast(&g_jobq_cv);
    }
    pthread_mutex_unlock(&g_jobq_mu);

    if (stop_thread && !pthread_equal(pthread_self(), th)) {
        pthread_join(th, NULL);
    }
}

int btjobq_add_job_ext(void *job, void *client_node) {
    if (!job) return -1;

    pthread_mutex_lock(&g_jobq_mu);
    if (!g_jobq_running) {
        pthread_mutex_unlock(&g_jobq_mu);
        return -1;
    }
    btjob_entry_t *ent = calloc(1, sizeof(*ent));
    if (!ent) {
        pthread_mutex_unlock(&g_jobq_mu);
        return -1;
    }
    listdl_node_init(&ent->node);
    int id = g_jobq_next_id++;
    if (g_jobq_next_id <= 0) g_jobq_next_id = 1;
    ent->job = job;
    ent->client = client_node;
    ent->job_id = id;
    /* Store job id at offset 8 inside caller's job struct */
    ((int *)job)[2] = id;

    listdl_push_back(&g_jobq_pending, &ent->node);
    pthread_cond_signal(&g_jobq_cv);
    pthread_mutex_unlock(&g_jobq_mu);
    return id;
}

void btjobq_yield(void) {
    pthread_mutex_lock(&g_jobq_exec_mu);
    pthread_mutex_unlock(&g_jobq_exec_mu);
}

/* =========================================================================
 * 3. PlayBook PPS Bluetooth Bridge (/pps/services/bluetooth/)
 * ========================================================================= */

#define BT_PPS_DIR     "/pps/services/bluetooth"
#define BT_PPS_CTRL    "/pps/services/bluetooth/control"
#define BT_PPS_SET     "/pps/services/bluetooth/settings"
#define BT_PPS_STAT    "/pps/services/bluetooth/status"
#define BT_PPS_REMOTES "/pps/services/bluetooth/remote_devices"

typedef struct bt_remote_device {
    char     addr[20];
    char     name[256];
    uint32_t cod;
    int      rssi;
    int      paired;
    int      connected;
    int      has_name;
    char     services_raw[512];
} bt_remote_device_t;

#define MAX_CACHED_DEVS 64

static pthread_mutex_t g_bt_mu = PTHREAD_MUTEX_INITIALIZER;
static bt_device_cb_t  g_device_cb = NULL;
static uint32_t        g_evt_filter_mask = 0; /* bit i = 1 means filtered out */
static int             g_bt_inited = 0;
static int             g_mon_running = 0;
static pthread_t       g_mon_thread;

/* Pending async operations */
static bt_async_cb_t   g_power_cb = NULL;
static void           *g_power_ud = NULL;
static int             g_power_target = -1;

static bt_async_cb_t   g_inq_cb = NULL;
static void           *g_inq_ud = NULL;
static int             g_inq_active = 0;

static bt_async_cb_t   g_pair_cb = NULL;
static void           *g_pair_ud = NULL;
static char            g_pair_addr[20];

static bt_async_cb_t   g_del_cb = NULL;
static void           *g_del_ud = NULL;
static char            g_del_addr[20];

static bt_async_cb_t   g_svc_cb = NULL;
static void           *g_svc_ud = NULL;

/* Device cache populated from remote_devices/.all or individual files */
static bt_remote_device_t g_cache[MAX_CACHED_DEVS];
static int                g_cache_count = 0;
static char               g_reported_inq[MAX_CACHED_DEVS][20];
static int                g_reported_inq_count = 0;

static void normalize_mac(const char *in, char *out, size_t out_sz) {
    size_t j = 0;
    for (size_t i = 0; in && in[i] && j + 1 < out_sz; i++) {
        char c = in[i];
        if (c == '\r' || c == '\n' || c == ' ') continue;
        out[j++] = (char)toupper((unsigned char)c);
    }
    out[j] = '\0';
}

static int is_valid_mac(const char *s) {
    if (!s || strlen(s) != 17) return 0;
    for (int i = 0; i < 17; i++) {
        if ((i % 3) == 2) {
            if (s[i] != ':') return 0;
        } else {
            if (!isxdigit((unsigned char)s[i])) return 0;
        }
    }
    return 1;
}

static int pps_write_cmd(const char *cmd, const char *data, const char *data2) {
    int fd = open(BT_PPS_CTRL, O_WRONLY | O_NONBLOCK);
    if (fd < 0) fd = open(BT_PPS_CTRL, O_WRONLY);
    if (fd < 0) return -1;

    char buf[512];
    int n = snprintf(buf, sizeof(buf), "command::%s\n", cmd);
    if (data && n > 0 && (size_t)n < sizeof(buf)) {
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, "data::%s\n", data);
    }
    if (data2 && n > 0 && (size_t)n < sizeof(buf)) {
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, "data2::%s\n", data2);
    }
    ssize_t w = (n > 0) ? write(fd, buf, (size_t)n) : -1;
    close(fd);
    return (w == n) ? 0 : -1;
}

static int pps_read_file_buf(const char *path, char *buf, size_t sz) {
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sz - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = '\0';
    return (int)n;
}

static void strip_pps_trailing(char *v) {
    size_t l = strlen(v);
    while (l > 0 && (v[l - 1] == '\n' || v[l - 1] == '\r')) v[--l] = '\0';
    /* Handle PlayBook pps-bluetooth cod:c:0x...\n literal backslash-n */
    if (l >= 2 && v[l - 2] == '\\' && v[l - 1] == 'n') {
        v[l - 2] = '\0';
    }
}

static int pps_read_settings(int *out_enabled, int *out_access, char *out_addr, size_t addr_sz,
                             char *out_name, size_t name_sz) {
    char buf[2048];
    if (pps_read_file_buf(BT_PPS_SET, buf, sizeof(buf)) < 0) return -1;

    if (out_enabled) *out_enabled = 0;
    if (out_access) *out_access = 0;
    if (out_addr && addr_sz > 0) out_addr[0] = '\0';
    if (out_name && name_sz > 0) snprintf(out_name, name_sz, "PlayBook");

    char *saveptr = NULL;
    for (char *line = strtok_r(buf, "\n", &saveptr); line; line = strtok_r(NULL, "\n", &saveptr)) {
        if (strncmp(line, "enabled:b:", 10) == 0) {
            if (out_enabled) *out_enabled = (strncmp(line + 10, "true", 4) == 0) ? 1 : 0;
        } else if (strncmp(line, "accessibility:n:", 16) == 0) {
            if (out_access) *out_access = atoi(line + 16);
        } else if (strncmp(line, "btaddr::", 8) == 0) {
            if (out_addr && addr_sz > 0) {
                char tmp[32];
                snprintf(tmp, sizeof(tmp), "%s", line + 8);
                strip_pps_trailing(tmp);
                normalize_mac(tmp, out_addr, addr_sz);
            }
        } else if (strncmp(line, "name::", 6) == 0) {
            if (out_name && name_sz > 0) {
                snprintf(out_name, name_sz, "%s", line + 6);
                strip_pps_trailing(out_name);
            }
        }
    }
    return 0;
}

static void parse_device_pps_lines(bt_remote_device_t *dev, char *text) {
    char *saveptr = NULL;
    for (char *line = strtok_r(text, "\n", &saveptr); line; line = strtok_r(NULL, "\n", &saveptr)) {
        if (line[0] == '@' || line[0] == '\0') continue;
        /* Skip optional [n] prefix */
        if (line[0] == '[') {
            char *rb = strchr(line, ']');
            if (rb) line = rb + 1;
        }
        if (strncmp(line, "name::", 6) == 0) {
            snprintf(dev->name, sizeof(dev->name), "%s", line + 6);
            strip_pps_trailing(dev->name);
            if (dev->name[0] && strcmp(dev->name, "Unknown Name") != 0) {
                dev->has_name = 1;
            }
        } else if (strncmp(line, "cod:", 4) == 0) {
            char *v = strchr(line + 4, ':');
            if (v) {
                v++;
                strip_pps_trailing(v);
                dev->cod = (uint32_t)strtoul(v, NULL, 0);
            }
        } else if (strncmp(line, "paired:b:", 9) == 0) {
            dev->paired = (strncmp(line + 9, "true", 4) == 0) ? 1 : 0;
        } else if (strncmp(line, "acl_connected:b:", 16) == 0) {
            dev->connected = (strncmp(line + 16, "true", 4) == 0) ? 1 : 0;
        } else if (strncmp(line, "rssi:", 5) == 0) {
            char *v = strchr(line + 5, ':');
            if (v) {
                v++;
                strip_pps_trailing(v);
                unsigned long raw = strtoul(v, NULL, 0);
                if (raw <= 0xff) {
                    dev->rssi = (int)(int8_t)(raw & 0xff);
                } else {
                    dev->rssi = (int)strtol(v, NULL, 0);
                }
            }
        } else if (strncmp(line, "available_services:json:", 24) == 0) {
            snprintf(dev->services_raw, sizeof(dev->services_raw), "%s", line + 24);
            strip_pps_trailing(dev->services_raw);
        }
    }
}

static void cache_upsert_locked(const bt_remote_device_t *dev) {
    for (int i = 0; i < g_cache_count; i++) {
        if (strcmp(g_cache[i].addr, dev->addr) == 0) {
            g_cache[i] = *dev;
            return;
        }
    }
    if (g_cache_count < MAX_CACHED_DEVS) {
        g_cache[g_cache_count++] = *dev;
    }
}

static void refresh_remote_devices_cache(void) {
    bt_remote_device_t tmp[MAX_CACHED_DEVS];
    int count = 0;

    /* Method 1: Read /pps/services/bluetooth/remote_devices/.all in one shot */
    char *allbuf = malloc(32768);
    if (allbuf) {
        int n = pps_read_file_buf(BT_PPS_REMOTES "/.all", allbuf, 32768);
        if (n > 0) {
            char *p = allbuf;
            bt_remote_device_t *cur = NULL;
            while (*p) {
                char *nl = strchr(p, '\n');
                if (nl) *nl = '\0';
                if (p[0] == '@') {
                    char mac[20];
                    normalize_mac(p + 1, mac, sizeof(mac));
                    if (is_valid_mac(mac) && count < MAX_CACHED_DEVS) {
                        cur = &tmp[count++];
                        memset(cur, 0, sizeof(*cur));
                        snprintf(cur->addr, sizeof(cur->addr), "%s", mac);
                        cur->rssi = -65;
                    } else {
                        cur = NULL;
                    }
                } else if (cur && p[0] != '\0') {
                    char line_copy[600];
                    snprintf(line_copy, sizeof(line_copy), "%s\n", p);
                    parse_device_pps_lines(cur, line_copy);
                }
                if (!nl) break;
                p = nl + 1;
            }
        }
        free(allbuf);
    }

    /* Method 2: Fallback directory scan if .all returned nothing */
    if (count == 0) {
        DIR *d = opendir(BT_PPS_REMOTES);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL && count < MAX_CACHED_DEVS) {
                char mac[20];
                normalize_mac(de->d_name, mac, sizeof(mac));
                if (!is_valid_mac(mac)) continue;
                char path[128];
                snprintf(path, sizeof(path), "%s/%s", BT_PPS_REMOTES, de->d_name);
                char fbuf[2048];
                bt_remote_device_t *cur = &tmp[count++];
                memset(cur, 0, sizeof(*cur));
                snprintf(cur->addr, sizeof(cur->addr), "%s", mac);
                cur->rssi = -65;
                if (pps_read_file_buf(path, fbuf, sizeof(fbuf)) > 0) {
                    parse_device_pps_lines(cur, fbuf);
                }
            }
            closedir(d);
        }
    }

    pthread_mutex_lock(&g_bt_mu);
    g_cache_count = 0;
    for (int i = 0; i < count; i++) {
        cache_upsert_locked(&tmp[i]);
    }
    pthread_mutex_unlock(&g_bt_mu);
}

static void emit_event(int ev, const char *addr, const char *data) {
    bt_device_cb_t cb = NULL;
    pthread_mutex_lock(&g_bt_mu);
    if (g_device_cb && (ev < 0 || ev >= 32 || !(g_evt_filter_mask & (1u << ev)))) {
        cb = g_device_cb;
    }
    pthread_mutex_unlock(&g_bt_mu);
    if (cb) {
        cb(ev, addr ? addr : "", data ? data : "");
    }
}

static void report_new_inquiry_devices(void) {
    refresh_remote_devices_cache();

    bt_remote_device_t to_report[MAX_CACHED_DEVS];
    int nrep = 0;

    pthread_mutex_lock(&g_bt_mu);
    if (g_inq_active) {
        for (int i = 0; i < g_cache_count; i++) {
            int seen = 0;
            for (int j = 0; j < g_reported_inq_count; j++) {
                if (strcmp(g_reported_inq[j], g_cache[i].addr) == 0) {
                    seen = 1;
                    break;
                }
            }
            if (!seen && g_reported_inq_count < MAX_CACHED_DEVS) {
                memcpy(g_reported_inq[g_reported_inq_count++], g_cache[i].addr, 20);
                to_report[nrep++] = g_cache[i];
            }
        }
    }
    pthread_mutex_unlock(&g_bt_mu);

    for (int i = 0; i < nrep; i++) {
        char rssi_str[16];
        snprintf(rssi_str, sizeof(rssi_str), "%d", to_report[i].rssi);
        emit_event(BT_EVT_INQUIRY_RESULT, to_report[i].addr, rssi_str);
    }
}

static void check_power_completion(void) {
    bt_async_cb_t cb = NULL;
    void *ud = NULL;
    int target = -1;

    pthread_mutex_lock(&g_bt_mu);
    if (g_power_cb && g_power_target >= 0) {
        target = g_power_target;
    }
    pthread_mutex_unlock(&g_bt_mu);

    if (target < 0) return;

    int enabled = 0;
    if (pps_read_settings(&enabled, NULL, NULL, 0, NULL, 0) == 0 && enabled == target) {
        pthread_mutex_lock(&g_bt_mu);
        cb = g_power_cb;
        ud = g_power_ud;
        g_power_cb = NULL;
        g_power_ud = NULL;
        g_power_target = -1;
        pthread_mutex_unlock(&g_bt_mu);

        if (target) {
            refresh_remote_devices_cache();
            emit_event(BT_EVT_RADIO_INIT, "", "");
        } else {
            emit_event(BT_EVT_RADIO_SHUTDOWN, "", "");
        }
        if (cb) cb(ud, 0);
    }
}

static void handle_pps_status_event(const char *ev_name, const char *data, const char *data2) {
    if (!ev_name || !ev_name[0]) return;

    if (strcmp(ev_name, "BTMGR_EVENT_RADIO_INIT") == 0) {
        check_power_completion();
        emit_event(BT_EVT_RADIO_INIT, "", "");
    } else if (strcmp(ev_name, "BTMGR_EVENT_RADIO_SHUTDOWN") == 0) {
        check_power_completion();
        emit_event(BT_EVT_RADIO_SHUTDOWN, "", "");
    } else if (strcmp(ev_name, "BTMGR_EVENT_CURRENT_ACCESS_MODE_CHANGED") == 0) {
        check_power_completion();
        int acc = 0;
        pps_read_settings(NULL, &acc, NULL, 0, NULL, 0);
        char s[16];
        snprintf(s, sizeof(s), "%d", acc);
        emit_event(BT_EVT_ACCESS_CHANGED, "", s);
    } else if (strcmp(ev_name, "BTMGR_EVENT_DEVICE_ADDED") == 0 ||
               strcmp(ev_name, "BTMGR_EVENT_DEVICE_LIST_CHANGED") == 0) {
        report_new_inquiry_devices();
        if (data && is_valid_mac(data)) {
            emit_event(BT_EVT_DEVICE_ADDED, data, "");
        }
    } else if (strcmp(ev_name, "BTMGR_EVENT_DEVICE_SEARCH_COMPLETE") == 0) {
        report_new_inquiry_devices();
        bt_async_cb_t cb = NULL;
        void *ud = NULL;
        pthread_mutex_lock(&g_bt_mu);
        g_inq_active = 0;
        cb = g_inq_cb;
        ud = g_inq_ud;
        g_inq_cb = NULL;
        g_inq_ud = NULL;
        pthread_mutex_unlock(&g_bt_mu);
        if (cb) cb(ud, 0);
    } else if (strcmp(ev_name, "BTMGR_EVENT_PAIRING_COMPLETE") == 0) {
        refresh_remote_devices_cache();
        bt_async_cb_t cb = NULL;
        void *ud = NULL;
        char mac[20];
        mac[0] = '\0';
        pthread_mutex_lock(&g_bt_mu);
        cb = g_pair_cb;
        ud = g_pair_ud;
        snprintf(mac, sizeof(mac), "%s", g_pair_addr);
        g_pair_cb = NULL;
        g_pair_ud = NULL;
        g_pair_addr[0] = '\0';
        pthread_mutex_unlock(&g_bt_mu);
        const char *m = (data && is_valid_mac(data)) ? data : mac;
        int failed = (data2 && strstr(data2, "Error") != NULL && strstr(data2, "No error") == NULL);
        if (failed) {
            emit_event(BT_EVT_PAIRING_FAILED, m, "");
            if (cb) cb(ud, EIO);
        } else {
            emit_event(BT_EVT_PAIRING_COMPLETE, m, "");
            if (cb) cb(ud, 0);
        }
    } else if (strcmp(ev_name, "BTMGR_EVENT_DEVICE_DELETED") == 0) {
        refresh_remote_devices_cache();
        bt_async_cb_t cb = NULL;
        void *ud = NULL;
        char mac[20];
        mac[0] = '\0';
        pthread_mutex_lock(&g_bt_mu);
        cb = g_del_cb;
        ud = g_del_ud;
        snprintf(mac, sizeof(mac), "%s", g_del_addr);
        g_del_cb = NULL;
        g_del_ud = NULL;
        g_del_addr[0] = '\0';
        pthread_mutex_unlock(&g_bt_mu);
        const char *m = (data && is_valid_mac(data)) ? data : mac;
        emit_event(BT_EVT_PAIRING_DELETED, m, "");
        emit_event(BT_EVT_DEVICE_DELETED, m, "");
        if (cb) cb(ud, 0);
    } else if (strcmp(ev_name, "BTMGR_EVENT_ACL_CONNECTED") == 0) {
        refresh_remote_devices_cache();
        if (data && is_valid_mac(data)) emit_event(BT_EVT_DEVICE_CONNECTED, data, "");
    } else if (strcmp(ev_name, "BTMGR_EVENT_ACL_DISCONNECTED") == 0) {
        refresh_remote_devices_cache();
        if (data && is_valid_mac(data)) emit_event(BT_EVT_DEVICE_DISCONNECTED, data, "");
    } else if (strcmp(ev_name, "BTMGR_EVENT_SERVICE_QUERY_COMPLETE") == 0 ||
               strcmp(ev_name, "BTMGR_EVENT_SERVICE_QUERY_FAILED") == 0) {
        refresh_remote_devices_cache();
        bt_async_cb_t cb = NULL;
        void *ud = NULL;
        pthread_mutex_lock(&g_bt_mu);
        cb = g_svc_cb;
        ud = g_svc_ud;
        g_svc_cb = NULL;
        g_svc_ud = NULL;
        pthread_mutex_unlock(&g_bt_mu);
        int ok = (strcmp(ev_name, "BTMGR_EVENT_SERVICE_QUERY_COMPLETE") == 0);
        if (ok && data && is_valid_mac(data)) emit_event(BT_EVT_SERVICES_UPDATED, data, "");
        if (cb) cb(ud, ok ? 0 : EIO);
    }
}

static void *bt_pps_monitor_thread(void *arg) {
    (void)arg;
    int fd = open(BT_PPS_STAT "?delta,wait", O_RDONLY | O_NONBLOCK);
    /* Drain initial snapshot so we only react to new events */
    if (fd >= 0) {
        char drain[1024];
        (void)read(fd, drain, sizeof(drain));
    }

    while (g_mon_running) {
        if (fd >= 0) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(fd, &rfds);
            struct timeval tv;
            tv.tv_sec = 0;
            tv.tv_usec = 250000; /* 250 ms periodic check for power/inquiry state */
            int rc = select(fd + 1, &rfds, NULL, NULL, &tv);
            if (rc > 0 && FD_ISSET(fd, &rfds)) {
                char buf[2048];
                ssize_t n = read(fd, buf, sizeof(buf) - 1);
                if (n > 0) {
                    buf[n] = '\0';
                    char ev_name[96] = {0};
                    char ev_data[128] = {0};
                    char ev_data2[128] = {0};
                    char *sp = NULL;
                    for (char *line = strtok_r(buf, "\n", &sp); line; line = strtok_r(NULL, "\n", &sp)) {
                        if (line[0] == '[') {
                            char *rb = strchr(line, ']');
                            if (rb) line = rb + 1;
                        }
                        if (strncmp(line, "event::", 7) == 0) {
                            snprintf(ev_name, sizeof(ev_name), "%s", line + 7);
                            strip_pps_trailing(ev_name);
                        } else if (strncmp(line, "data::", 6) == 0) {
                            snprintf(ev_data, sizeof(ev_data), "%s", line + 6);
                            strip_pps_trailing(ev_data);
                        } else if (strncmp(line, "data2::", 7) == 0) {
                            snprintf(ev_data2, sizeof(ev_data2), "%s", line + 7);
                            strip_pps_trailing(ev_data2);
                        }
                    }
                    handle_pps_status_event(ev_name, ev_data, ev_data2);
                }
            }
        } else {
            usleep(250000);
        }

        check_power_completion();
        if (g_inq_active) {
            report_new_inquiry_devices();
        }
    }

    if (fd >= 0) close(fd);
    return NULL;
}

/* =========================================================================
 * 4. Public Classic Bluetooth API (bt_device_*, bt_ldev_*, bt_disc_*, bt_rdev_*)
 * ========================================================================= */

int bt_device_init(bt_device_cb_t cb) {
    pthread_mutex_lock(&g_bt_mu);
    g_device_cb = cb;
    g_evt_filter_mask = 0;
    if (!g_bt_inited) {
        g_bt_inited = 1;
        g_mon_running = 1;
        pthread_create(&g_mon_thread, NULL, bt_pps_monitor_thread, NULL);
    }
    pthread_mutex_unlock(&g_bt_mu);
    refresh_remote_devices_cache();
    return 0;
}

void bt_device_deinit(void) {
    int join_it = 0;
    pthread_t th = 0;
    pthread_mutex_lock(&g_bt_mu);
    g_device_cb = NULL;
    if (g_bt_inited) {
        g_bt_inited = 0;
        g_mon_running = 0;
        th = g_mon_thread;
        join_it = 1;
    }
    pthread_mutex_unlock(&g_bt_mu);
    if (join_it && !pthread_equal(pthread_self(), th)) {
        pthread_join(th, NULL);
    }
}

int bt_ldev_set_filters(int event, bool filter) {
    pthread_mutex_lock(&g_bt_mu);
    if (event == 255 || event < 0) {
        g_evt_filter_mask = filter ? 0xffffffffu : 0u;
    } else if (event < 32) {
        if (filter) g_evt_filter_mask |= (1u << event);
        else g_evt_filter_mask &= ~(1u << event);
    }
    pthread_mutex_unlock(&g_bt_mu);
    return 0;
}

int bt_ldev_get_power(void) {
    int enabled = 0;
    if (pps_read_settings(&enabled, NULL, NULL, 0, NULL, 0) < 0) return 0;
    return enabled ? 1 : 0;
}

int bt_ldev_set_power_async(bool power, bt_async_cb_t cb, void *user_data) {
    int cur = bt_ldev_get_power();
    if (cur == (power ? 1 : 0)) {
        if (cb) cb(user_data, 0);
        return 0;
    }
    pthread_mutex_lock(&g_bt_mu);
    g_power_cb = cb;
    g_power_ud = user_data;
    g_power_target = power ? 1 : 0;
    pthread_mutex_unlock(&g_bt_mu);

    if (pps_write_cmd(power ? "radio_init" : "radio_shutdown", NULL, NULL) < 0) {
        pthread_mutex_lock(&g_bt_mu);
        g_power_cb = NULL;
        g_power_ud = NULL;
        g_power_target = -1;
        pthread_mutex_unlock(&g_bt_mu);
        errno = EIO;
        return -1;
    }
    return 0;
}

int bt_ldev_get_address(char *addr) {
    if (!addr) { errno = EINVAL; return -1; }
    char mac[24] = {0};
    if (pps_read_settings(NULL, NULL, mac, sizeof(mac), NULL, 0) < 0 || !is_valid_mac(mac)) {
        /* If radio has never been initialized since boot, btaddr may not be populated yet */
        snprintf(addr, 18, "00:00:00:00:00:00");
        return 0;
    }
    snprintf(addr, 18, "%.17s", mac);
    return 0;
}

int bt_ldev_get_friendly_name(char *name, int len) {
    if (!name || len <= 0) { errno = EINVAL; return -1; }
    if (pps_read_settings(NULL, NULL, NULL, 0, name, (size_t)len) < 0) {
        snprintf(name, (size_t)len, "PlayBook");
    }
    return 0;
}

int bt_ldev_get_device_class(int type) {
    uint32_t cod = PLAYBOOK_LOCAL_COD;
    switch (type) {
        case 0: return (int)cod;
        case 1: return (int)((cod >> 13) & 0x7ff);
        case 2: return (int)((cod >> 8) & 0x1f);
        case 3: return (int)((cod >> 2) & 0x3f);
        default: errno = EINVAL; return -1;
    }
}

int bt_ldev_get_discoverable(void) {
    int acc = 0;
    if (pps_read_settings(NULL, &acc, NULL, 0, NULL, 0) < 0) return 0;
    return acc;
}

int bt_ldev_set_discoverable(int mode) {
    char d[16];
    snprintf(d, sizeof(d), "%d", mode);
    if (pps_write_cmd("set_access", d, NULL) < 0) {
        errno = EIO;
        return -1;
    }
    return 0;
}

char **bt_ldev_get_services(void) {
    static const char *svcs[] = { "0x110a", "0x110c", "0x110e", "0x1101" };
    char **out = calloc(5, sizeof(char *));
    if (!out) { errno = ENOMEM; return NULL; }
    for (int i = 0; i < 4; i++) {
        out[i] = strdup(svcs[i]);
    }
    out[4] = NULL;
    return out;
}

void bt_ldev_free_services(char **services) {
    if (!services) return;
    for (int i = 0; services[i]; i++) free(services[i]);
    free(services);
}

/* --- Discovery --- */

int bt_disc_start_inquiry_async(int flags, bt_async_cb_t cb, void *user_data) {
    (void)flags;
    pthread_mutex_lock(&g_bt_mu);
    g_inq_cb = cb;
    g_inq_ud = user_data;
    g_inq_active = 1;
    g_reported_inq_count = 0;
    pthread_mutex_unlock(&g_bt_mu);

    if (pps_write_cmd("device_search", NULL, NULL) < 0) {
        pthread_mutex_lock(&g_bt_mu);
        g_inq_active = 0;
        g_inq_cb = NULL;
        g_inq_ud = NULL;
        pthread_mutex_unlock(&g_bt_mu);
        errno = EIO;
        return -1;
    }
    return 0;
}

int bt_disc_cancel_inquiry(void) {
    bt_async_cb_t cb = NULL;
    void *ud = NULL;
    (void)pps_write_cmd("cancel_device_search", NULL, NULL);
    pthread_mutex_lock(&g_bt_mu);
    g_inq_active = 0;
    cb = g_inq_cb;
    ud = g_inq_ud;
    g_inq_cb = NULL;
    g_inq_ud = NULL;
    pthread_mutex_unlock(&g_bt_mu);
    if (cb) cb(ud, 0);
    return 0;
}

static int device_matches_flags(const bt_remote_device_t *d, int flags) {
    if ((flags & BT_DISC_PAIRED) && d->paired) return 1;
    if ((flags & BT_DISC_CONNECTED) && d->connected) return 1;
    if ((flags & BT_DISC_CACHED) && !d->paired) return 1;
    return 0;
}

int bt_disc_retrieve_count(int flags) {
    if ((flags & 0x07) == 0) { errno = EINVAL; return -1; }
    refresh_remote_devices_cache();
    int n = 0;
    pthread_mutex_lock(&g_bt_mu);
    for (int i = 0; i < g_cache_count; i++) {
        if (device_matches_flags(&g_cache[i], flags)) n++;
    }
    pthread_mutex_unlock(&g_bt_mu);
    return n;
}

bt_remote_device_t **bt_disc_retrieve_devices(int flags, int *count) {
    if ((flags & 0x07) == 0) { errno = EINVAL; return NULL; }
    refresh_remote_devices_cache();

    pthread_mutex_lock(&g_bt_mu);
    int n = 0;
    for (int i = 0; i < g_cache_count; i++) {
        if (device_matches_flags(&g_cache[i], flags)) n++;
    }
    bt_remote_device_t **arr = calloc((size_t)n + 1, sizeof(bt_remote_device_t *));
    if (!arr) {
        pthread_mutex_unlock(&g_bt_mu);
        errno = ENOMEM;
        return NULL;
    }
    int k = 0;
    for (int i = 0; i < g_cache_count && k < n; i++) {
        if (device_matches_flags(&g_cache[i], flags)) {
            bt_remote_device_t *copy = calloc(1, sizeof(*copy));
            if (copy) {
                *copy = g_cache[i];
                arr[k++] = copy;
            }
        }
    }
    arr[k] = NULL;
    pthread_mutex_unlock(&g_bt_mu);
    if (count) *count = k;
    return arr;
}

/* --- Remote devices --- */

bt_remote_device_t *bt_rdev_get_device(const char *addr) {
    if (!addr) { errno = EINVAL; return NULL; }
    char mac[20];
    normalize_mac(addr, mac, sizeof(mac));
    if (!is_valid_mac(mac)) { errno = EINVAL; return NULL; }

    refresh_remote_devices_cache();
    bt_remote_device_t *out = calloc(1, sizeof(*out));
    if (!out) { errno = ENOMEM; return NULL; }

    pthread_mutex_lock(&g_bt_mu);
    int found = 0;
    for (int i = 0; i < g_cache_count; i++) {
        if (strcmp(g_cache[i].addr, mac) == 0) {
            *out = g_cache[i];
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_bt_mu);

    if (!found) {
        snprintf(out->addr, sizeof(out->addr), "%s", mac);
        out->rssi = -65;
    }
    return out;
}

bt_remote_device_t *bt_rdev_get_le_device(const char *addr) {
    (void)addr;
    errno = ENOSYS;
    return NULL;
}

void bt_rdev_free(bt_remote_device_t *dev) {
    free(dev);
}

void bt_rdev_free_array(bt_remote_device_t **arr) {
    if (!arr) return;
    for (int i = 0; arr[i]; i++) free(arr[i]);
    free(arr);
}

int bt_rdev_get_address(bt_remote_device_t *dev, char *addr) {
    if (!dev || !addr) { errno = EINVAL; return -1; }
    snprintf(addr, 18, "%.17s", dev->addr);
    return 0;
}

int bt_rdev_get_friendly_name(bt_remote_device_t *dev, char *name, int len) {
    if (!dev || !name || len <= 0) { errno = EINVAL; return -1; }
    if (dev->name[0]) {
        snprintf(name, (size_t)len, "%s", dev->name);
    } else {
        snprintf(name, (size_t)len, "%s", dev->addr);
    }
    return 0;
}

int bt_rdev_get_remote_name(bt_remote_device_t *dev, char *name, int len) {
    return bt_rdev_get_friendly_name(dev, name, len);
}

int bt_rdev_get_namestate(bt_remote_device_t *dev, int *state) {
    if (!dev || !state) { errno = EINVAL; return -1; }
    *state = dev->has_name ? 1 : 0;
    return 0;
}

int bt_rdev_get_device_class(bt_remote_device_t *dev, int type) {
    if (!dev) { errno = EINVAL; return -1; }
    switch (type) {
        case 0: return (int)dev->cod;
        case 1: return (int)((dev->cod >> 13) & 0x7ff);
        case 2: return (int)((dev->cod >> 8) & 0x1f);
        case 3: return (int)((dev->cod >> 2) & 0x3f);
        default: errno = EINVAL; return -1;
    }
}

int bt_rdev_get_rssi(bt_remote_device_t *dev, int *rssi) {
    if (!dev || !rssi) { errno = EINVAL; return -1; }
    *rssi = dev->rssi;
    return 0;
}

int bt_rdev_get_current_rssi(bt_remote_device_t *dev, int *rssi) {
    return bt_rdev_get_rssi(dev, rssi);
}

int bt_rdev_get_type(bt_remote_device_t *dev) {
    if (!dev) { errno = EINVAL; return -1; }
    return BT_DEVICE_TYPE_REGULAR;
}

int bt_rdev_is_dual_mode(bt_remote_device_t *dev) {
    if (!dev) { errno = EINVAL; return -1; }
    return 0;
}

int bt_rdev_is_encrypted(bt_remote_device_t *dev) {
    if (!dev) { errno = EINVAL; return -1; }
    return 0;
}

char **bt_rdev_get_services(bt_remote_device_t *dev) {
    if (!dev) { errno = EINVAL; return NULL; }
    char **out = calloc(32, sizeof(char *));
    if (!out) { errno = ENOMEM; return NULL; }
    int n = 0;
    const char *p = dev->services_raw;
    while (p && *p && n < 31) {
        const char *q = strchr(p, '"');
        if (!q) break;
        const char *e = strchr(q + 1, '"');
        if (!e) break;
        size_t len = (size_t)(e - (q + 1));
        if (len > 0 && len < 64) {
            out[n] = malloc(len + 1);
            if (out[n]) {
                memcpy(out[n], q + 1, len);
                out[n][len] = '\0';
                n++;
            }
        }
        p = e + 1;
    }
    out[n] = NULL;
    return out;
}

char **bt_rdev_get_services_gatt(bt_remote_device_t *dev) {
    (void)dev;
    errno = ENOSYS;
    return NULL;
}

void bt_rdev_free_services(char **services) {
    bt_ldev_free_services(services);
}

int bt_rdev_pair_async(bt_remote_device_t *dev, bt_async_cb_t cb, void *user_data) {
    if (!dev) { errno = EINVAL; return -1; }
    pthread_mutex_lock(&g_bt_mu);
    g_pair_cb = cb;
    g_pair_ud = user_data;
    snprintf(g_pair_addr, sizeof(g_pair_addr), "%s", dev->addr);
    pthread_mutex_unlock(&g_bt_mu);

    if (pps_write_cmd("initiate_pairing", dev->addr, NULL) < 0) {
        pthread_mutex_lock(&g_bt_mu);
        g_pair_cb = NULL;
        g_pair_ud = NULL;
        g_pair_addr[0] = '\0';
        pthread_mutex_unlock(&g_bt_mu);
        errno = EIO;
        return -1;
    }
    emit_event(BT_EVT_PAIRING_STARTED, dev->addr, "");
    return 0;
}

int bt_rdev_delete_async(bt_remote_device_t *dev, bt_async_cb_t cb, void *user_data) {
    if (!dev) { errno = EINVAL; return -1; }
    pthread_mutex_lock(&g_bt_mu);
    g_del_cb = cb;
    g_del_ud = user_data;
    snprintf(g_del_addr, sizeof(g_del_addr), "%s", dev->addr);
    pthread_mutex_unlock(&g_bt_mu);

    if (pps_write_cmd("remove_device", dev->addr, NULL) < 0) {
        pthread_mutex_lock(&g_bt_mu);
        g_del_cb = NULL;
        g_del_ud = NULL;
        g_del_addr[0] = '\0';
        pthread_mutex_unlock(&g_bt_mu);
        errno = EIO;
        return -1;
    }
    return 0;
}

int bt_rdev_refresh_services_async(bt_remote_device_t *dev, bt_async_cb_t cb, void *user_data) {
    if (!dev) { errno = EINVAL; return -1; }
    pthread_mutex_lock(&g_bt_mu);
    g_svc_cb = cb;
    g_svc_ud = user_data;
    pthread_mutex_unlock(&g_bt_mu);
    if (pps_write_cmd("service_query", dev->addr, NULL) < 0) {
        pthread_mutex_lock(&g_bt_mu);
        g_svc_cb = NULL;
        g_svc_ud = NULL;
        pthread_mutex_unlock(&g_bt_mu);
        errno = EIO;
        return -1;
    }
    return 0;
}

int bt_rdev_sdp_search_async(bt_remote_device_t *dev, const char *uuid, bt_async_cb_t cb, void *user_data) {
    (void)uuid;
    return bt_rdev_refresh_services_async(dev, cb, user_data);
}

int bt_rdev_refresh_gatt_services_async(bt_remote_device_t *dev, bt_async_cb_t cb, void *user_data) {
    (void)dev; (void)cb; (void)user_data;
    errno = ENOSYS;
    return -1;
}

int bt_rdev_clear_gatt_cache(bt_remote_device_t *dev) {
    (void)dev;
    return 0;
}

int bt_rdev_get_le_conn_params(bt_remote_device_t *dev, void *p1, void *p2, void *p3) {
    (void)dev; (void)p1; (void)p2; (void)p3;
    errno = ENOSYS;
    return -1;
}

/* =========================================================================
 * 5. Profile & BLE/GATT Stubs (clean init/deinit; ENOSYS for BLE/SPP data)
 * ========================================================================= */

int _bt_a2dp_init(void *cb, uint32_t ver) { (void)cb; (void)ver; return 0; }
void bt_a2dp_deinit(void) {}
int bt_a2dp_get_connected_devices(void *devs, int max_devs) { (void)devs; (void)max_devs; return 0; }
int bt_a2dp_is_streaming(void) { return 0; }

int _bt_hfpg_init(void *cb, uint32_t ver) { (void)cb; (void)ver; return 0; }
void bt_hfpg_deinit(void) {}
char **bt_hfpg_get_connected_devices(void) { return calloc(1, sizeof(char *)); }
void bt_hfpg_free_devices(char **devs) { bt_ldev_free_services(devs); }
int bt_hfpg_is_slc_completed(const char *addr) { (void)addr; return 0; }

int bt_spp_init(void) { return 0; }
void bt_spp_deinit(void) {}
int bt_spp_open_ex(const char *addr, const char *uuid, int flags, int *fd) {
    (void)addr; (void)uuid; (void)flags; (void)fd; errno = ENOSYS; return -1;
}
int bt_spp_open_server(const char *name, const char *uuid, int flags, void *cb, void *ud) {
    (void)name; (void)uuid; (void)flags; (void)cb; (void)ud; errno = ENOSYS; return -1;
}
int bt_spp_open_server_ex(const char *name, const char *uuid, int flags, int port, void *cb, void *ud) {
    (void)name; (void)uuid; (void)flags; (void)port; (void)cb; (void)ud; errno = ENOSYS; return -1;
}
int bt_spp_close(int fd) { (void)fd; return 0; }
int bt_spp_close_server(int fd) { (void)fd; return 0; }
int bt_spp_get_address(int fd, char *addr) { (void)fd; (void)addr; errno = ENOSYS; return -1; }
int bt_spp_get_service_port(int fd) { (void)fd; errno = ENOSYS; return -1; }

/* BLE / GATT: TI WL1273 on PlayBook 2.1 is Bluetooth 2.1+EDR only (no BLE hardware) */
int _bt_le_init(void *cb, uint32_t ver) { (void)cb; (void)ver; return 0; }
void bt_le_deinit(void) {}
int bt_le_add_scan_device(const char *addr, void *p) { (void)addr; (void)p; errno = ENOSYS; return -1; }
int bt_le_remove_scan_device(const char *addr) { (void)addr; errno = ENOSYS; return -1; }
int bt_le_set_scan_params(uint16_t a, uint16_t b, int c) { (void)a; (void)b; (void)c; return 0; }

int _bt_gatt_init(void *cb, uint32_t ver) { (void)cb; (void)ver; return 0; }
void bt_gatt_deinit(void) {}
int bt_gatt_connect_service(const char *a, const char *b, void *c, void *d, void *e) {
    (void)a; (void)b; (void)c; (void)d; (void)e; errno = ENOSYS; return -1;
}
int bt_gatt_disconnect_service(const char *a, const char *b) { (void)a; (void)b; errno = ENOSYS; return -1; }
int bt_gatt_disconnect_instance(int inst) { (void)inst; errno = ENOSYS; return -1; }
int bt_gatt_characteristics_async(int a, void *b, void *c) { (void)a; (void)b; (void)c; errno = ENOSYS; return -1; }
int bt_gatt_descriptors_async(int a, void *b, void *c, void *d) { (void)a; (void)b; (void)c; (void)d; errno = ENOSYS; return -1; }
int bt_gatt_included_services_async(int a, void *b, void *c) { (void)a; (void)b; (void)c; errno = ENOSYS; return -1; }
int bt_gatt_read_value_async(int a, uint16_t b, uint16_t c, void *d, void *e) {
    (void)a; (void)b; (void)c; (void)d; (void)e; errno = ENOSYS; return -1;
}
int bt_gatt_write_value_async(int a, uint16_t b, uint16_t c, const uint8_t *d, uint16_t e, void *f, void *g) {
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; errno = ENOSYS; return -1;
}
int bt_gatt_write_value_noresp(int a, uint16_t b, const uint8_t *c, uint16_t d) {
    (void)a; (void)b; (void)c; (void)d; errno = ENOSYS; return -1;
}
int bt_gatt_reg_notifications(int a, void *b) { (void)a; (void)b; errno = ENOSYS; return -1; }

int _bt_gatt_srv_init(uint32_t ver) { (void)ver; return 0; }
void bt_gatt_srv_deinit(void) {}
int bt_gatt_srv_register_service(void *a, void *b, void *c, void *d) {
    (void)a; (void)b; (void)c; (void)d; errno = ENOSYS; return -1;
}
int bt_gatt_srv_deregister_service(int a) { (void)a; errno = ENOSYS; return -1; }
int bt_gatt_srv_get_mtu(int a, int b) { (void)a; (void)b; errno = ENOSYS; return -1; }
int bt_gatt_srv_get_service_handles(int a, uint16_t *b, uint16_t *c) {
    (void)a; (void)b; (void)c; errno = ENOSYS; return -1;
}
int bt_gatt_srv_send_indication_async(int a, int b, uint16_t c, const uint8_t *d, uint16_t e, void *f, void *g) {
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; errno = ENOSYS; return -1;
}
int bt_gatt_srv_send_notification_async(int a, int b, uint16_t c, const uint8_t *d, uint16_t e, void *f, void *g) {
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; errno = ENOSYS; return -1;
}
int bt_gatt_srv_send_read_rsp(int a, int b, uint16_t c, uint8_t d, const uint8_t *e, uint16_t f) {
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; errno = ENOSYS; return -1;
}
int bt_gatt_srv_send_write_rsp(int a, int b, uint16_t c, uint8_t d) {
    (void)a; (void)b; (void)c; (void)d; errno = ENOSYS; return -1;
}
int bt_gatt_srv_validate_service(void *a) { (void)a; errno = ENOSYS; return -1; }
