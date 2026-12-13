#include "routes_http_devices.h"
#include "routes_tv_lan.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "semjson.h"

/* Keep only one decoded request in memory. The 32 MB hub also runs the
   Harmony engine, and the web server can have several children at once. */
#define HTTP_SET_LIMIT (64 * 1024)
struct device_request {
    struct sockaddr_in address;
    char host[24];
    char path[1025];
    char method[5];
    char headers[1025];
    char body[2049];
};

static int private_destination(struct in_addr address) {
    uint32_t ip = ntohl(address.s_addr);
    return (ip >> 24) == 10 || (ip >> 20) == 0xac1 || (ip >> 16) == 0xc0a8;
}

/* A private address can still point back to this server or a hub service.
   Check every interface, including USB Ethernet, immediately before use. */
static int hub_address(struct in_addr address) {
    struct ifaddrs *list, *item;
    int local = 0;
    if (getifaddrs(&list) != 0) return 1;
    for (item = list; item; item = item->ifa_next) {
        if (item->ifa_addr && item->ifa_addr->sa_family == AF_INET &&
                ((struct sockaddr_in *)item->ifa_addr)->sin_addr.s_addr == address.s_addr) {
            local = 1;
            break;
        }
    }
    freeifaddrs(list);
    return local;
}

static int parse_device_url(const char *url, struct device_request *request) {
    char host[24], *port;
    const char *end, *p;
    unsigned long number = 80;
    if (strncmp(url, "http://", 7) != 0) return 0;
    url += 7;
    for (p = url; *p; p++) {
        if (*p <= ' ' || *p >= 127 || *p == '#' || *p == '\\') return 0;
    }
    end = url + strcspn(url, "/?");
    if (end == url || end - url >= (int)sizeof(host)) return 0;
    memcpy(host, url, end - url);
    host[end - url] = 0;
    strcpy(request->host, host);
    port = strchr(host, ':');
    if (port) {
        *port++ = 0;
        if (!*port || strlen(port) > 5 || strspn(port, "0123456789") != strlen(port)) return 0;
        number = strtoul(port, NULL, 10);
        if (!number || number > 65535) return 0;
    }
    request->address.sin_family = AF_INET;
    request->address.sin_port = htons(number);
    /* Some libc versions accept leading zeroes. Use only the unambiguous
       dotted decimal form when constructing the Host header as well. */
    char canonical[INET_ADDRSTRLEN];
    if (inet_pton(AF_INET, host, &request->address.sin_addr) != 1 ||
            !inet_ntop(AF_INET, &request->address.sin_addr, canonical, sizeof(canonical)) ||
            strcmp(canonical, host) ||
            !private_destination(request->address.sin_addr)) return 0;
    snprintf(request->path, sizeof(request->path), "%s%s", *end == '/' ? "" : "/", end);
    return 1;
}

/* Semantic JSON indexes object children as alternating keys and values.
   Reject duplicate or escaped keys so Lua and C cannot select different
   commands from the same saved object. */
static int device_member(const struct semantic_json_doc *doc, int obj, const char *key) {
    int i, found = -1;
    if (obj < 0 || doc->nodes[obj].type != SEMANTIC_JSON_OBJECT) return -1;
    for (i = doc->nodes[obj].first_child; i >= 0; ) {
        const struct semantic_json_node *name = &doc->nodes[i];
        int value = name->next_sibling;
        if (name->end - name->start == strlen(key) &&
                !memcmp(doc->text + name->start, key, strlen(key))) {
            if (found >= 0) return -2;
            found = value;
        }
        i = doc->nodes[value].next_sibling;
    }
    return found;
}

static int device_string(const struct semantic_json_doc *doc, int index, char *out, size_t size) {
    const struct semantic_json_node *node;
    if (index < 0) return 0;
    node = &doc->nodes[index];
    return node->type == SEMANTIC_JSON_STRING &&
        json_parse_string_val(doc->text + node->start - 1, doc->text + node->end + 1, out, size);
}

static const char *decode_device_request(const struct semantic_json_doc *doc, int index,
                                         struct device_request *request) {
    char url[1025], value[1025];
    int body, headers, key;
    size_t used = 0;
    memset(request, 0, sizeof(*request));
    if (!device_string(doc, device_member(doc, index, "url"), url, sizeof(url)) ||
            !parse_device_url(url, request))
        return "Use http:// with a private IPv4 address and a valid port.";
    if (!device_string(doc, device_member(doc, index, "method"), request->method, sizeof(request->method)) ||
            (strcmp(request->method, "GET") && strcmp(request->method, "POST")))
        return "Choose GET or POST.";
    body = device_member(doc, index, "body");
    if (body != -1 && (strcmp(request->method, "POST") ||
            !device_string(doc, body, request->body, sizeof(request->body))))
        return "Only POST accepts a body (up to 2048 bytes).";
    headers = device_member(doc, index, "headers");
    if (headers == -1) return NULL;
    if (headers < 0 || doc->nodes[headers].type != SEMANTIC_JSON_OBJECT)
        return "Headers must be an object.";
    /* An allowlist prevents framing overrides and accidental storage of
       authentication headers in the editor and owner backups. */
    for (key = doc->nodes[headers].first_child; key >= 0; ) {
        char name[24];
        int length, item = doc->nodes[key].next_sibling;
        if (!device_string(doc, key, name, sizeof(name)) ||
                (strcmp(name, "Accept") && strcmp(name, "Content-Type")) ||
                device_member(doc, headers, name) != item ||
                !device_string(doc, item, value, sizeof(value)) ||
                strpbrk(value, "\r\n")) return "Use a single-line Accept or Content-Type header.";
        length = snprintf(request->headers + used, sizeof(request->headers) - used,
                          "%s: %s\r\n", name, value);
        if (length < 0 || (size_t)length >= sizeof(request->headers) - used)
            return "Headers exceed 1024 bytes.";
        used += length;
        key = doc->nodes[item].next_sibling;
    }
    return NULL;
}

static int valid_http_id(const char *id) {
    return !strncmp(id, "http", 4) && id[4] && strlen(id) <= 24 &&
        strspn(id + 4, "0123456789abcdef") == strlen(id + 4);
}

/* Use the same parser for save, restore and dispatch. Never trust an
   endpoint merely because it came from an owner bundle or local file. */
static const char *read_device_set(const struct semantic_json_doc *doc, const char *target,
                                   const char *command, struct device_request *request) {
    int devices = device_member(doc, 0, "devices"), device, count = 0;
    if (devices < 0 || doc->nodes[devices].type != SEMANTIC_JSON_ARRAY)
        return "Expected an HTTP device list.";
    for (device = doc->nodes[devices].first_child; device >= 0; device = doc->nodes[device].next_sibling) {
        char id[25], name[49];
        int commands, item, total = 0, on = 0, off = 0;
        if (++count > 16 || !device_string(doc, device_member(doc, device, "entity"), id, sizeof(id)) ||
                !valid_http_id(id)) return "Expected up to 16 HTTP devices with stable IDs.";
        if (target && strcmp(target, id)) continue;
        commands = device_member(doc, device, "commands");
        if (commands < 0 || doc->nodes[commands].type != SEMANTIC_JSON_ARRAY)
            return "Expected a command list.";
        for (item = doc->nodes[commands].first_child; item >= 0; item = doc->nodes[item].next_sibling) {
            const char *error;
            if (++total > 32 || !device_string(doc, device_member(doc, item, "name"), name, sizeof(name)))
                return "Expected up to 32 named commands.";
            if (target && strcmp(name, command)) continue;
            error = decode_device_request(doc, item, request);
            if (error || target) return error;
            if (!strcmp(name, "PowerOn")) on = 1;
            if (!strcmp(name, "PowerOff")) off = 1;
        }
        if (!on || !off) return "Configure both PowerOn and PowerOff.";
    }
    return target ? "Unknown HTTP device or command." : NULL;
}

const char *http_devices_validate(const char *text) {
    struct semantic_json_doc doc;
    struct device_request request;
    const char *error;
    if (!text || strlen(text) > HTTP_SET_LIMIT ||
            semantic_json_parse(&doc, text, strlen(text)) < 0)
        return "Expected valid HTTP device JSON (64 KiB maximum, use literal UTF-8).";
    /* Escaped object keys can shadow a literal key when Lua decodes it.
       Escaped text in a POST body is fine. */
    for (int i = 0; i < doc.node_count; i++) {
        if (doc.nodes[i].type != SEMANTIC_JSON_OBJECT) continue;
        int key = doc.nodes[i].first_child;
        while (key >= 0) {
            const struct semantic_json_node *node = &doc.nodes[key];
            if (memchr(text + node->start, '\\', node->end - node->start)) {
                free(doc.nodes);
                return "Use literal JSON property names.";
            }
            key = doc.nodes[node->next_sibling].next_sibling;
        }
    }
    error = read_device_set(&doc, NULL, NULL, &request);
    free(doc.nodes);
    return error;
}

static long long device_clock_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* A peer sending one byte at a time must not extend the deadline. */
static int device_ready(int fd, short events, long long deadline) {
    struct pollfd socket_event = {fd, events, 0};
    int remaining, result;
    do {
        remaining = (int)(deadline - device_clock_ms());
        if (remaining <= 0) return 0;
        result = poll(&socket_event, 1, remaining);
    } while (result < 0 && errno == EINTR);
    return result > 0;
}

static const char *device_exchange(int fd, const struct device_request *request,
                                    long long start, int *status) {
    char wire[4608], response[4097];
    size_t sent = 0, used = 0;
    int length, error = 0;
    socklen_t size = sizeof(error);
    long long deadline = start + 2000;
    /* One second is generous for a LAN handshake. Reserve the rest for
       writing the request and receiving headers, without automatic retries. */
    if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0) return "Socket setup failed.";
    if (connect(fd, (const struct sockaddr *)&request->address, sizeof(request->address)) < 0) {
        if (errno != EINPROGRESS) return "Connection failed.";
        if (!device_ready(fd, POLLOUT, start + 1000)) return "Connection timed out.";
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) || error) return "Connection failed.";
    }
    length = snprintf(wire, sizeof(wire),
        "%s %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n%sContent-Length: %zu\r\n\r\n%s",
        request->method, request->path, request->host, request->headers,
        strlen(request->body), request->body);
    if (length < 0 || (size_t)length >= sizeof(wire)) return "Request too long.";
    while (sent < (size_t)length) {
        ssize_t written;
        if (!device_ready(fd, POLLOUT, deadline)) return "Send timed out.";
        written = send(fd, wire + sent, length - sent, 0);
        if (written < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (written <= 0) return "Send failed.";
        sent += written;
    }
    /* Ignore bodies and Location headers. A redirect may leave the LAN. */
    while (used < sizeof(response) - 1) {
        ssize_t received;
        if (!device_ready(fd, POLLIN, deadline)) return "Response timed out.";
        received = recv(fd, response + used, sizeof(response) - 1 - used, 0);
        if (received < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (received <= 0) return "Incomplete response.";
        used += received;
        response[used] = 0;
        if (!strstr(response, "\r\n\r\n")) continue;
        if ((strncmp(response, "HTTP/1.1 ", 9) && strncmp(response, "HTTP/1.0 ", 9)) ||
                strspn(response + 9, "0123456789") != 3 ||
                (response[12] != ' ' && response[12] != '\r')) return "Invalid HTTP response.";
        *status = atoi(response + 9);
        if (*status < 200 || *status >= 300) return "Device returned an HTTP error.";
        return NULL;
    }
    return "Response headers too large.";
}

static const char *send_device_request(const struct device_request *request, int *status) {
    const char *error;
    int fd;
    if (hub_address(request->address.sin_addr)) return "The hub cannot be the target.";
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return "Could not open socket.";
    error = device_exchange(fd, request, device_clock_ms(), status);
    close(fd);
    return error;
}

static void device_result(int fd, const char *error, int status) {
    FILE *out = send_json_start(fd, error ? "422 Unprocessable Entity" : "200 OK");
    if (!out) return;
    fprintf(out, "{\"ok\":%s,\"status\":%d", error ? "false" : "true", status);
    if (error) {
        fputs(",\"error\":", out);
        json_write_string(out, error);
    }
    fputs("}\n", out);
    fclose(out);
}

void render_http_test(int fd, const struct request *req) {
    struct semantic_json_doc doc;
    struct device_request request;
    const char *error;
    int status = 0;
    if (!req->body || strlen(req->body) > 8192 ||
            semantic_json_parse(&doc, req->body, strlen(req->body)) < 0) {
        device_result(fd, "Invalid test request.", 0);
        return;
    }
    error = decode_device_request(&doc, 0, &request);
    free(doc.nodes);
    if (!error) error = send_device_request(&request, &status);
    device_result(fd, error, status);
}

void render_http_devices(int fd, const struct request *req) {
    const char *error;
    char *text;
    FILE *out;
    if (!strcmp(req->method, "POST")) {
        error = http_devices_validate(req->body);
        if (error) device_result(fd, error, 0);
        else render_http_devices_save(fd, req);
        return;
    }
    errno = 0;
    text = read_file_alloc(HTTP_DEVICES_CONFIG, HTTP_SET_LIMIT, NULL);
    if ((!text && errno != ENOENT) || (text && http_devices_validate(text))) {
        free(text);
        device_result(fd, "Cannot read HTTP device configuration.", 0);
        return;
    }
    out = send_json_start(fd, "200 OK");
    if (out) {
        fputs(text ? text : "{\"devices\":[]}", out);
        fclose(out);
    }
    free(text);
}

#ifndef HTTP_QUEUE_DIR
#define HTTP_QUEUE_DIR "/var/volatile"
#endif

/* The engine sends the next command as soon as it sees our 200. Reserve
   the order before replying. The first web child drains the FIFO, so a
   burst on one device costs only one child while the plug is slow.
   The gate protects just enqueue/dequeue, never a network operation. */
/* Keep at most four waiting commands in RAM. These small fixed records
   avoid parsing or rewriting arbitrary request bodies under the gate. */
#define HTTP_QUEUE_LIMIT 4
struct pending_command {
    char name[49]; /* Same 48-byte limit as haDeviceSpecFrom. */
};

struct device_queue {
    int gate;
    int worker;
    char path[128];
};

enum queue_result { QUEUE_FAILED, QUEUE_PENDING, QUEUE_WORKER };

static enum queue_result append_device_command(const char *path, const char *name) {
    struct stat info;
    struct pending_command record = {{0}};
    enum queue_result result = QUEUE_FAILED;
    int file = open(path, O_CREAT | O_WRONLY | O_APPEND, 0600);
    if (file < 0) return QUEUE_FAILED;
    snprintf(record.name, sizeof(record.name), "%s", name);
    if (!fstat(file, &info) && info.st_size < (off_t)(HTTP_QUEUE_LIMIT * sizeof(record))) {
        if (write(file, &record, sizeof(record)) == sizeof(record)) result = QUEUE_PENDING;
        else ftruncate(file, info.st_size); /* Never leave half a command. */
    }
    close(file);
    return result;
}

static enum queue_result queue_device_command(struct device_queue *queue, const char *id, const char *name) {
    char worker_path[128];
    enum queue_result result = QUEUE_FAILED;
    snprintf(worker_path, sizeof(worker_path), HTTP_QUEUE_DIR "/http-%s", id);
    snprintf(queue->path, sizeof(queue->path), HTTP_QUEUE_DIR "/http-%s.pending", id);
    queue->gate = open(HTTP_QUEUE_DIR "/http-devices.lock", O_CREAT | O_RDWR, 0600);
    queue->worker = open(worker_path, O_CREAT | O_RDWR, 0600);
    if (queue->gate < 0 || queue->worker < 0 || flock(queue->gate, LOCK_EX)) return QUEUE_FAILED;
    if (flock(queue->worker, LOCK_EX | LOCK_NB) == 0) {
        /* Discard stale records if the old worker exited unexpectedly. */
        unlink(queue->path);
        result = QUEUE_WORKER;
    } else if (errno == EWOULDBLOCK) {
        result = append_device_command(queue->path, name);
    }
    flock(queue->gate, LOCK_UN);
    return result;
}

static int next_device_command(struct device_queue *queue, char *name) {
    struct pending_command records[HTTP_QUEUE_LIMIT];
    ssize_t bytes = 0;
    int file;
    if (flock(queue->gate, LOCK_EX)) return 0;
    file = open(queue->path, O_RDWR);
    if (file >= 0) {
        bytes = read(file, records, sizeof(records));
        if (bytes > 0 && bytes % sizeof(records[0]) == 0) {
            memcpy(name, records[0].name, sizeof(records[0].name));
            name[sizeof(records[0].name) - 1] = 0;
            bytes -= sizeof(records[0]);
            if ((bytes && pwrite(file, &records[1], bytes, 0) != bytes) || ftruncate(file, bytes)) {
                fprintf(stderr, "HTTP device queue write failed, dropping pending commands\n");
                unlink(queue->path);
            }
            close(file);
            flock(queue->gate, LOCK_UN);
            return 1;
        }
        close(file);
    }
    /* Hand over ownership under the same gate so a late enqueue cannot
       be stranded between the empty check and worker exit. */
    flock(queue->worker, LOCK_UN);
    flock(queue->gate, LOCK_UN);
    return 0;
}

static void run_device_command(const char *id, const char *name) {
    char *text = read_file_alloc(HTTP_DEVICES_CONFIG, HTTP_SET_LIMIT, NULL);
    struct semantic_json_doc doc;
    struct device_request request;
    const char *error = "Configuration unavailable.";
    int status = 0;
    if (text && semantic_json_parse(&doc, text, strlen(text)) >= 0) {
        error = read_device_set(&doc, id, name, &request);
        free(doc.nodes);
    }
    free(text);
    if (!error) error = send_device_request(&request, &status);
    /* Never include the request, response text or URL in diagnostics. */
    fprintf(stderr, "HTTP device %s %s: %s (status %d)\n", id, name, error ? error : "OK", status);
}

void render_http_command(int fd, const struct request *req) {
    struct device_queue queue = {-1, -1, ""};
    char id[25], name[49];
    enum queue_result result = QUEUE_FAILED;
    if (req->body && json_top_string(req->body, "device", id, sizeof(id)) == 1 &&
            valid_http_id(id) && json_top_string(req->body, "command", name, sizeof(name)) == 1 &&
            name[0] && strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _.+-") == strlen(name))
        result = queue_device_command(&queue, id, name);
    /* Even a missing command must not trigger the stock SSDP rescan.
       send_json_start duplicates fd, so explicitly finish the connection. */
    device_result(fd, NULL, 0);
    shutdown(fd, SHUT_WR);
    if (result == QUEUE_FAILED) fprintf(stderr, "HTTP device command rejected or queue full\n");
    if (result == QUEUE_WORKER) {
        do {
            run_device_command(id, name);
        } while (next_device_command(&queue, name));
    }
    if (queue.worker >= 0) close(queue.worker);
    if (queue.gate >= 0) close(queue.gate);
}
