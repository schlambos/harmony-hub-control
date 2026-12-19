/* Host tests for the plugin fetch policy: which URLs, redirect hosts and
 * addresses plugin-service may talk to, and how it reads a response head.
 * Links the production payload/source/plugins/fetch_policy.c. */
#include "../../payload/source/plugins/fetch_policy.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static const char *ENTRY = "https://github.com/schlambos/melodious-plugins/releases/download/com.melodious.webos-1.0.0/com.melodious.webos.mpk";

static int entry_ok(const char *url)
{
    struct fetch_url u;
    return fetch_url_parse(url, &u) == NULL && fetch_entry_allowed(&u);
}

static int refused(const char *dotted)
{
    struct in_addr a;
    inet_pton(AF_INET, dotted, &a);
    return fetch_address_refused(ntohl(a.s_addr));
}

static int parse(const char *head, struct fetch_response *r)
{
    return fetch_parse_response(head, strlen(head), r);
}

int main(void)
{
    struct fetch_url u;

    CHECK(entry_ok(ENTRY));
    CHECK(fetch_url_parse(ENTRY, &u) == NULL && !strcmp(u.host, "github.com"));
    CHECK(entry_ok("https://github.com/schlambos/melodious-plugins/releases/download/v1/a.mpk"));

    /* The entry must be this repository's release download and nothing else. */
    CHECK(!entry_ok("http://github.com/schlambos/melodious-plugins/releases/download/v1/a.mpk"));
    CHECK(!entry_ok("https://github.com:443/schlambos/melodious-plugins/releases/download/v1/a.mpk"));
    CHECK(!entry_ok("https://user@github.com/schlambos/melodious-plugins/releases/download/v1/a.mpk"));
    CHECK(!entry_ok("https://www.github.com/schlambos/melodious-plugins/releases/download/v1/a.mpk"));
    CHECK(!entry_ok("https://github.com.evil.example/schlambos/melodious-plugins/releases/download/v1/a.mpk"));
    CHECK(!entry_ok("https://githubusercontent.com/schlambos/melodious-plugins/releases/download/v1/a.mpk"));
    CHECK(!entry_ok("https://raw.githubusercontent.com/schlambos/melodious-plugins/main/index.json"));
    CHECK(!entry_ok("https://github.com/other/melodious-plugins/releases/download/v1/a.mpk"));
    CHECK(!entry_ok("https://github.com/schlambos/harmony-hub-control/releases/download/v1/a.mpk"));
    CHECK(!entry_ok("https://github.com/schlambos/melodious-plugins/releases/latest/download/a.mpk"));
    CHECK(!entry_ok("https://github.com/schlambos/melodious-plugins/releases/download/v1/a.mpk?x=1"));
    CHECK(!entry_ok("https://github.com/schlambos/melodious-plugins/releases/download/v1/a.mpk#x"));
    CHECK(!entry_ok("https://github.com/schlambos/melodious-plugins/releases/download/../a.mpk"));
    CHECK(!entry_ok("https://github.com/schlambos/melodious-plugins/releases/download/v1/../a.mpk"));
    CHECK(!entry_ok("https://github.com/schlambos/melodious-plugins/releases/download/v1/a/b.mpk"));
    CHECK(!entry_ok("https://github.com/schlambos/melodious-plugins/releases/download/v1/"));
    CHECK(!entry_ok("https://github.com/schlambos/melodious-plugins/releases/download//a.mpk"));
    CHECK(!entry_ok("https://github.com/schlambos/melodious-plugins/releases/download/v1/a%2f.mpk"));
    CHECK(!entry_ok("https://github.com/schlambos/melodious-plugins/releases/download/v1/a b.mpk"));
    CHECK(!entry_ok("https://github.com/schlambos/melodious-plugins/releases/download/v1/a\r\nX: y"));
    CHECK(!entry_ok("https://GitHub.com/schlambos/melodious-plugins/releases/download/v1/a.mpk"));
    CHECK(!entry_ok("https://github.com"));
    CHECK(!entry_ok(""));
    CHECK(!entry_ok("ftp://github.com/schlambos/melodious-plugins/releases/download/v1/a.mpk"));

    /* Redirect targets: the three release-asset hosts, over https, nothing else. */
    CHECK(fetch_url_parse("https://release-assets.githubusercontent.com/github-production-release-asset/1/2?sp=r&sig=ab%3D", &u) == NULL);
    CHECK(fetch_redirect_host_allowed(u.host));
    CHECK(!strcmp(u.target, "/github-production-release-asset/1/2?sp=r&sig=ab%3D"));
    CHECK(fetch_redirect_host_allowed("objects.githubusercontent.com"));
    CHECK(fetch_redirect_host_allowed("github-releases.githubusercontent.com"));
    CHECK(!fetch_redirect_host_allowed("github.com"));
    CHECK(!fetch_redirect_host_allowed("githubusercontent.com"));
    CHECK(!fetch_redirect_host_allowed("evil.githubusercontent.com"));
    CHECK(!fetch_redirect_host_allowed("release-assets.githubusercontent.com.evil.example"));
    CHECK(!fetch_redirect_host_allowed("127.0.0.1"));
    CHECK(!fetch_redirect_host_allowed("logitech.com"));
    CHECK(!fetch_redirect_host_allowed("svcs.myharmony.com"));
    CHECK(fetch_url_parse("http://objects.githubusercontent.com/x", &u) != NULL);
    CHECK(fetch_url_parse("//objects.githubusercontent.com/x", &u) != NULL);
    CHECK(fetch_url_parse("/relative", &u) != NULL);
    CHECK(fetch_url_parse("https://objects.githubusercontent.com@evil.example/x", &u) != NULL);
    CHECK(fetch_url_parse("https://objects.githubusercontent.com:8443/x", &u) != NULL);
    CHECK(fetch_url_parse("https://127.0.0.1/x", &u) == NULL && !fetch_redirect_host_allowed(u.host));

    /* Resolved addresses: loopback, 10/8, 172.16/12, 192.168/16, 169.254/16, 0/8. */
    CHECK(refused("127.0.0.1"));
    CHECK(refused("127.255.255.254"));
    CHECK(refused("10.0.0.1"));
    CHECK(refused("10.255.255.255"));
    CHECK(refused("172.16.0.1"));
    CHECK(refused("172.31.255.255"));
    CHECK(refused("192.168.0.1"));
    CHECK(refused("192.168.255.255"));
    CHECK(refused("169.254.1.1"));
    CHECK(refused("0.0.0.0"));
    CHECK(refused("0.1.2.3"));
    CHECK(!refused("172.15.255.255"));
    CHECK(!refused("172.32.0.1"));
    CHECK(!refused("192.167.1.1"));
    CHECK(!refused("169.253.1.1"));
    CHECK(!refused("11.0.0.1"));
    CHECK(!refused("140.82.112.4"));
    CHECK(!refused("185.199.110.133"));

    /* Response heads. */
    struct fetch_response r;
    CHECK(parse("HTTP/1.1 200 OK\r\nContent-Length: 9818\r\nConnection: close\r\n\r\n", &r) == 0);
    CHECK(r.status == 200 && r.content_length == 9818 && !r.chunked && !r.location[0]);
    CHECK(parse("HTTP/1.1 302 Found\r\nLocation: https://objects.githubusercontent.com/a?b=c\r\nContent-Length: 0\r\n\r\n", &r) == 0);
    CHECK(r.status == 302 && !strcmp(r.location, "https://objects.githubusercontent.com/a?b=c") && r.content_length == 0);
    CHECK(parse("HTTP/1.0 200 OK\r\ncontent-length:   12\r\n\r\n", &r) == 0 && r.content_length == 12);
    CHECK(parse("HTTP/1.1 200 OK\r\n\r\n", &r) == 0 && r.content_length == -1);
    CHECK(parse("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n", &r) == 0 && r.chunked);
    CHECK(parse("HTTP/1.1 404 Not Found\r\n\r\n", &r) == 0 && r.status == 404);
    CHECK(parse("HTTP/2 200\r\n\r\n", &r) != 0);
    CHECK(parse("garbage", &r) != 0);
    CHECK(parse("HTTP/1.1 20 OK\r\n\r\n", &r) != 0);
    CHECK(parse("HTTP/1.1 700 X\r\n\r\n", &r) != 0);
    CHECK(parse("HTTP/1.1 200 OK\r\nContent-Length: abc\r\n\r\n", &r) != 0);
    CHECK(parse("HTTP/1.1 200 OK\r\nContent-Length: -5\r\n\r\n", &r) != 0);
    CHECK(parse("HTTP/1.1 200 OK\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n", &r) != 0);
    CHECK(parse("HTTP/1.1 200 OK\r\nContent-Length: 99999999999\r\n\r\n", &r) != 0);
    CHECK(parse("HTTP/1.1 302 Found\r\nLocation: a\r\nLocation: b\r\n\r\n", &r) != 0);

    if (failures) {
        printf("%d failed\n", failures);
        return 1;
    }
    puts("fetch policy: all checks passed");
    return 0;
}
