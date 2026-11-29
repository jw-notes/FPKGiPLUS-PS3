// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// The PS3 HTTP backend, written against the PSL1GHT API.
//   http://   plain sockets (netSocket ...), like the host backend. cellHttp
//             never returned for a plain download on hardware (2026-11-17).
//   https://  libcurl with mbedTLS (portlibs), checked against
//             assets/cacert.pem: the firmware's TLS cannot reach GitHub or
//             jsDelivr. Only when curl's TLS layer fails, the firmware's
//             cellHttp / cellSsl (one client per concurrent request), with a
//             watchdog for stalled transactions.
// Either way redirects are reported, not followed (net/http.cpp follows
// them), and the response headers are read for resume validation.

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <mutex>
#include <vector>

#define CURL_STATICLIB
#include <curl/curl.h>
#include <http/http.h>
#include <http/https.h>
#include <http/util.h>
#include <net/net.h>
#include <net/netctl.h>
#include <net/poll.h>
#include <net/socket.h>
#include <netinet/in.h>
#include <ssl/ssl.h>
#include <sysmodule/sysmodule.h>

#include "core/fs.h"
#include "core/log.h"
#include "core/text.h"
#include "net/http.h"
#include "net/url.h"
#include "platform/platform.h"

// libhttp exports these (the official SDK's cellHttpResponseGetHeader /
// GetAllHeaders), but PSL1GHT's <http/http.h> does not declare them. Same
// shape as httpRequestGetAllHeaders, which it does declare.
extern "C" {
s32 httpResponseGetAllHeaders(httpTransId tid, httpHeader** headers, u32* items, void* pool, u32 poolSize,
                              u32* required);
}

namespace lib {

namespace {

constexpr u32 kHttpPool = 0x40000;   // 256 KB
constexpr u32 kSslPool = 0x40000;    // 256 KB
constexpr const char* kUserAgent = "FPKGi-Plus/1.0 (PS3)";

bool g_ready = false;
bool g_insecure = false;
void* g_http_pool = nullptr;
void* g_ssl_pool = nullptr;
std::string g_ca;  // firmware certificates + FPKGi+'s bundle, kept for httpsInit

std::mutex g_clients_lock;
std::vector<httpClientId> g_idle_clients;

// verErr != 0: the chain could not be verified (the firmware's TLS is old).
// Refused unless this request asked for no check (verify_certificate = false,
// used only where the content is checked another way, e.g. by its SHA-256).
int ssl_callback(s32 verErr, sslCert const certs[], int certNum, const char* host, httpSslId id, void* arg) {
    (void)certs;
    (void)certNum;
    (void)id;
    (void)arg;
    if (verErr == 0) return 0;
    if (g_insecure || http_skip_verification()) return 0;
    LOG("TLS: certificate for %s not verified (0x%08x): refused", host ? host : "?", (unsigned)verErr);
    return -1;
}

httpClientId take_client(int timeout_seconds) {
    httpClientId client = 0;
    {
        std::lock_guard<std::mutex> l(g_clients_lock);
        if (!g_idle_clients.empty()) {
            client = g_idle_clients.back();
            g_idle_clients.pop_back();
        }
    }
    if (!client) {
        if (httpCreateClient(&client) < 0) return 0;
        httpClientSetUserAgent(client, kUserAgent);
        httpClientSetAutoRedirect(client, 0);  // http.cpp follows redirects itself
        httpClientSetVersion(client, 1, 1);
        httpClientSetSslCallback(client, ssl_callback, nullptr);
    }
    httpClientSetConnTimeout(client, 10 * 1000000LL);
    httpClientSetSendTimeout(client, 30 * 1000000LL);
    httpClientSetRecvTimeout(client, (s64)timeout_seconds * 1000000LL);
    return client;
}

void give_back(httpClientId client, bool healthy) {
    if (!client) return;
    if (!healthy) {
        httpDestroyClient(client);
        return;
    }
    std::lock_guard<std::mutex> l(g_clients_lock);
    g_idle_clients.push_back(client);
}

std::string code_text(const char* what, s32 rc) {
    char b[96];
    snprintf(b, sizeof b, "%s (0x%08x).", what, (unsigned)rc);
    return b;
}

// ---- stalled HTTPS requests ------------------------------------------------
// cellHttp's own timeouts do not cover everything: a request to github.com
// sat in httpSendRequest for minutes (its servers want TLS 1.2 AES-GCM, which
// the firmware lacks) and the content lists never finished loading
// (2026-11-18). One watchdog thread aborts any transaction that has made no
// progress for its limit; the blocked call then returns an error. One
// long-lived thread, never joined: PSL1GHT's pthread_join busy-waits.
struct Watch {
    uint64_t last = 0, limit = 0;
    bool aborted = false;
};
std::mutex g_watch_lock;
std::map<httpTransId, Watch> g_watched;
bool g_watchdog_started = false;

void* watchdog_main(void*) {
    for (;;) {
        usleep(250 * 1000);
        std::lock_guard<std::mutex> l(g_watch_lock);
        const uint64_t now = platform::now_ms();
        for (auto& [trans, w] : g_watched) {
            if (w.aborted || now - w.last <= w.limit) continue;
            w.aborted = true;
            LOG("http: no progress for %llu s: request aborted", (unsigned long long)(w.limit / 1000));
            httpTransactionAbortConnection(trans);
        }
    }
    return nullptr;
}

void watch_begin(httpTransId trans, uint64_t limit_ms) {
    std::lock_guard<std::mutex> l(g_watch_lock);
    if (!g_watchdog_started) {
        pthread_t thread;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 32 * 1024);
        if (pthread_create(&thread, &attr, watchdog_main, nullptr) == 0) {
            pthread_detach(thread);
            g_watchdog_started = true;
        }
        pthread_attr_destroy(&attr);
    }
    Watch w;
    w.last = platform::now_ms();
    w.limit = limit_ms;
    g_watched[trans] = w;
}

void watch_progress(httpTransId trans) {
    std::lock_guard<std::mutex> l(g_watch_lock);
    auto found = g_watched.find(trans);
    if (found != g_watched.end()) found->second.last = platform::now_ms();
}

// Before the transaction is destroyed (the watchdog never touches it after).
bool watch_end(httpTransId trans) {
    std::lock_guard<std::mutex> l(g_watch_lock);
    auto found = g_watched.find(trans);
    const bool aborted = found != g_watched.end() && found->second.aborted;
    if (found != g_watched.end()) g_watched.erase(found);
    return aborted;
}

// ---- https:// through libcurl + mbedTLS ------------------------------------
// The firmware's TLS stops at ciphers GitHub and most CDNs no longer offer
// (github.com, its download servers and jsDelivr all refused it, 2026-11-18).
// libcurl with mbedTLS (as PKGi-PS3 uses) speaks TLS 1.2 with AES-GCM and
// checks certificates against FPKGi+'s own Mozilla bundle.
bool g_curl_ready = false;

struct CurlCall {
    HttpRawResult* result;
    const BodySink* sink;
    const HeadHook* head;
    CURL* curl;
    bool head_done = false;
    bool stopped = false;  // the body was refused on purpose (redirect, head hook, sink)
};

size_t curl_header(char* data, size_t size, size_t count, void* user) {
    CurlCall* c = static_cast<CurlCall*>(user);
    const size_t length = size * count;
    std::string line(data, length);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    HttpRawResult& r = *c->result;
    if (starts_with(line, "HTTP/")) {
        // A new response (after "100 Continue"): only its own headers count.
        r = HttpRawResult();
        const size_t space = line.find(' ');
        if (space != std::string::npos) r.status = atoi(line.c_str() + space + 1);
        return length;
    }
    const size_t colon = line.find(':');
    if (colon == std::string::npos) return length;
    const std::string key = lower(trim(line.substr(0, colon))), value = trim(line.substr(colon + 1));
    if (key == "location") r.location = value;
    else if (key == "set-cookie") r.set_cookies.push_back(value);
    else if (key == "content-type") r.content_type = value;
    else if (key == "content-range") r.content_range = value;
    else if (key == "etag") r.etag = value;
    else if (key == "last-modified") r.last_modified = value;
    else if (key == "content-length") r.content_length = strtoull(value.c_str(), nullptr, 10);
    return length;
}

// The head hook runs once, before the first byte of the body, as with cellHttp.
bool curl_head(CurlCall* c) {
    c->head_done = true;
    HttpRawResult& r = *c->result;
    const bool redirect = r.status >= 300 && r.status < 400 && !r.location.empty();
    if (redirect || r.status == 204 || r.status == 304) return false;
    return !*c->head || (*c->head)(r);
}

size_t curl_body(char* data, size_t size, size_t count, void* user) {
    CurlCall* c = static_cast<CurlCall*>(user);
    const size_t length = size * count;
    if (!c->head_done && !curl_head(c)) {
        c->stopped = true;
        return 0;
    }
    if (*c->sink && !(*c->sink)(data, length)) {
        c->stopped = true;
        return 0;
    }
    return length;
}

// CURLE_* codes where the TLS layer itself failed: the firmware's TLS is tried
// next (it may know a server mbedTLS does not).
bool curl_tls_failure(CURLcode rc) {
    return rc == CURLE_SSL_CONNECT_ERROR || rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CACERT_BADFILE ||
           rc == CURLE_SSL_CERTPROBLEM || rc == CURLE_SSL_CIPHER || rc == CURLE_USE_SSL_FAILED;
}

HttpRawResult perform_curl(const std::string& method, const std::string& url, const std::string& body,
                           const std::vector<std::pair<std::string, std::string>>& headers, int timeout_seconds,
                           const BodySink& sink, const HeadHook& head, CURLcode& code) {
    HttpRawResult result;
    code = CURLE_FAILED_INIT;
    CURL* curl = curl_easy_init();
    if (!curl) {
        result.error = "Could not start a secure connection.";
        return result;
    }
    CurlCall call{&result, &sink, &head, curl};
    curl_slist* list = nullptr;
    for (const auto& [name, value] : headers) list = curl_slist_append(list, (name + ": " + value).c_str());
    static const std::string ca = platform::assets_root() + "/cacert.pem";
    const bool verify = !(g_insecure || http_skip_verification());
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);  // http.cpp follows redirects itself
    curl_easy_setopt(curl, CURLOPT_USERAGENT, kUserAgent);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    // A stalled transfer (handshake included) ends after the request's timeout.
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, (long)(timeout_seconds > 0 ? timeout_seconds : 30));
    curl_easy_setopt(curl, CURLOPT_CAINFO, ca.c_str());
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, verify ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, verify ? 2L : 0L);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &call);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &call);
    if (method == "HEAD") {
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    } else if (method != "GET" || !body.empty()) {
        if (!body.empty() || method == "POST") {
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body.size());
        }
        if (method != "POST") curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    }
    code = curl_easy_perform(curl);
    if (!call.head_done && code == CURLE_OK && method != "HEAD") curl_head(&call);
    if (code != CURLE_OK && !(code == CURLE_WRITE_ERROR && call.stopped)) {
        Url u;
        const std::string where = parse_url(url, u) ? u.origin() : url;
        result.error = (code == CURLE_OPERATION_TIMEDOUT ? "No answer from " : "A secure connection to ") + where +
                       " failed: " + curl_easy_strerror(code) + ".";
        result.status = -1;
    }
    curl_slist_free_all(list);
    curl_easy_cleanup(curl);
    return result;
}

}  // namespace

bool http_init() {
    if (g_ready) return true;
    s32 rc;
    if ((rc = sysModuleLoad(SYSMODULE_NET)) < 0 || (rc = netInitialize()) < 0) {
        LOG("net: start failed 0x%08x", (unsigned)rc);
        return false;
    }
    if (sysModuleLoad(SYSMODULE_NETCTL) == 0 && netCtlInit() == 0) {
        union net_ctl_info info;
        if (netCtlGetInfo(NET_CTL_INFO_IP_ADDRESS, &info) == 0) LOG("network: console IP %s", info.ip_address);
    }
    {
        const CURLcode rc_curl = curl_global_init(CURL_GLOBAL_ALL);
        g_curl_ready = rc_curl == CURLE_OK;
        const curl_version_info_data* v = curl_version_info(CURLVERSION_NOW);
        LOG("network: libcurl %s (%s) %s", v ? v->version : "?", v && v->ssl_version ? v->ssl_version : "no TLS",
            g_curl_ready ? "ready" : "failed");
    }
    for (sysModuleId m : {SYSMODULE_HTTP, SYSMODULE_HTTP_UTIL, SYSMODULE_HTTPS, SYSMODULE_SSL})
        if ((rc = sysModuleLoad(m)) < 0) {
            LOG("net: module 0x%04x failed 0x%08x", (unsigned)m, (unsigned)rc);
            return false;
        }
    g_http_pool = malloc(kHttpPool);
    g_ssl_pool = malloc(kSslPool);
    if (!g_http_pool || !g_ssl_pool) return false;
    if ((rc = httpInit(g_http_pool, kHttpPool)) < 0 || (rc = sslInit(g_ssl_pool, kSslPool)) < 0) {
        LOG("net: http/ssl init failed 0x%08x", (unsigned)rc);
        return false;
    }
    // The firmware's root certificates, exactly as the loader returns them.
    // (Adding FPKGi+'s Mozilla bundle to the same block was refused on
    // hardware with 0x80710a01, and HTTPS was then unusable: every https://
    // request failed with 0x80710007, invalid URI.) GitHub's current roots
    // are newer than the firmware's: HTTPS goes through libcurl first.
    u32 size = 0;
    rc = sslCertificateLoader(SSL_LOAD_CERT_ALL, nullptr, 0, &size);
    if (rc < 0 || size == 0) {
        LOG("TLS: the firmware's certificates could not be read (0x%08x); HTTPS is unavailable", (unsigned)rc);
        g_ready = true;  // plain http:// still works
        return true;
    }
    g_ca.assign(size, '\0');
    rc = sslCertificateLoader(SSL_LOAD_CERT_ALL, &g_ca[0], size, nullptr);
    if (rc >= 0) {
        httpsData ca;
        ca.ptr = &g_ca[0];
        ca.size = size;
        rc = httpsInit(1, &ca);
    }
    LOG("TLS: %u bytes of firmware certificates, HTTPS init 0x%08x", (unsigned)size, (unsigned)rc);
    g_ready = true;
    return true;
}

void http_shutdown() {
    if (!g_ready) return;
    {
        std::lock_guard<std::mutex> l(g_clients_lock);
        for (httpClientId c : g_idle_clients) httpDestroyClient(c);
        g_idle_clients.clear();
    }
    httpsEnd();
    sslEnd();
    httpEnd();
    netDeinitialize();
    free(g_ssl_pool);
    free(g_http_pool);
    g_ssl_pool = g_http_pool = nullptr;
    g_ready = false;
}

void http_set_allow_insecure(bool allow) { g_insecure = allow; }

namespace {

// ---- plain http:// over sockets -----------------------------------------------------------

// The PS3's resolver and socket set-up are not reentrant: one at a time.
std::mutex g_connect_lock;

class Socket {
public:
    explicit Socket(int fd) : fd_(fd) {}
    ~Socket() {
        if (fd_ >= 0) netClose(fd_);
    }
    int fd() const { return fd_; }
    int get() {
        if (pos_ == len_) {
            const ssize_t n = netRecv(fd_, buffer_, sizeof buffer_, 0);
            if (n <= 0) return -1;
            pos_ = 0;
            len_ = (size_t)n;
        }
        return (unsigned char)buffer_[pos_++];
    }
    bool line(std::string& out) {
        out.clear();
        for (int c; (c = get()) >= 0;) {
            if (c == '\n') {
                if (!out.empty() && out.back() == '\r') out.pop_back();
                return true;
            }
            out += (char)c;
            if (out.size() > 16384) return false;
        }
        return false;
    }
    ssize_t read(char* dst, size_t max) {
        if (pos_ < len_) {
            const size_t n = std::min(max, len_ - pos_);
            memcpy(dst, buffer_ + pos_, n);
            pos_ += n;
            return (ssize_t)n;
        }
        return netRecv(fd_, dst, max, 0);
    }

private:
    int fd_;
    char buffer_[16384];
    size_t pos_ = 0, len_ = 0;
};

u32 resolve(const std::string& host) {
    unsigned a, b, c, d;
    char tail;
    if (sscanf(host.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) == 4 && a < 256 && b < 256 && c < 256 && d < 256)
        return htonl((a << 24) | (b << 16) | (c << 8) | d);
    net_hostent* found = netGetHostByName(host.c_str());
    if (!found || !found->h_addr_list) return 0;
    const u32* list = (const u32*)(uintptr_t)found->h_addr_list;
    if (!list[0]) return 0;
    return *(const u32*)(uintptr_t)list[0];  // network byte order already
}

// A connected socket with send/receive timeouts, or -1 (and `error`).
int connect_to(const Url& url, int timeout_seconds, std::string& error) {
    std::lock_guard<std::mutex> l(g_connect_lock);
    const u32 ip = resolve(url.host);
    if (!ip) {
        error = "Could not find the server " + url.host + ".";
        return -1;
    }
    const int fd = netSocket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        error = "Could not open a connection.";
        return -1;
    }
    sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_port = htons((u16)url.port);
    address.sin_addr.s_addr = ip;
    // Non-blocking connect, so a server that never answers costs 10 s.
    int on = 1;
    netSetSockOpt(fd, SOL_SOCKET, SO_NBIO, &on, sizeof on);
    if (netConnect(fd, (sockaddr*)&address, sizeof address) < 0) {
        pollfd p;
        p.fd = fd;
        p.events = POLLOUT;
        p.revents = 0;
        int failure = 0;
        socklen_t size = sizeof failure;
        if (netPoll(&p, 1, 10000) <= 0 || !(p.revents & POLLOUT) ||
            netGetSockOpt(fd, SOL_SOCKET, SO_ERROR, &failure, &size) < 0 || failure != 0) {
            netClose(fd);
            error = "Could not connect to " + url.host + ":" + std::to_string(url.port) + ".";
            return -1;
        }
    }
    int off = 0;
    netSetSockOpt(fd, SOL_SOCKET, SO_NBIO, &off, sizeof off);
    timeval tv;
    tv.tv_sec = timeout_seconds > 0 ? timeout_seconds : 30;
    tv.tv_usec = 0;
    netSetSockOpt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    netSetSockOpt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    return fd;
}

HttpRawResult perform_plain(const std::string& method, const std::string& url_text, const std::string& body,
                            const std::vector<std::pair<std::string, std::string>>& headers, int timeout_seconds,
                            const BodySink& sink, const HeadHook& head) {
    HttpRawResult result;
    Url url;
    if (!parse_url(url_text, url)) {
        result.error = "Invalid address.";
        return result;
    }
    Socket socket(connect_to(url, timeout_seconds, result.error));
    if (socket.fd() < 0) return result;

    std::string request = method + " " + url.path + " HTTP/1.1\r\nHost: " + url.host +
                          (url.port != 80 ? ":" + std::to_string(url.port) : "") +
                          "\r\nConnection: close\r\nUser-Agent: " + kUserAgent + "\r\nAccept-Encoding: identity\r\n";
    for (const auto& [k, v] : headers) request += k + ": " + v + "\r\n";
    if (!body.empty()) request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    request += "\r\n" + body;
    for (size_t sent = 0; sent < request.size();) {
        const ssize_t n = netSend(socket.fd(), request.data() + sent, request.size() - sent, 0);
        if (n <= 0) {
            result.error = "Could not send the request to " + url.host + ".";
            return result;
        }
        sent += (size_t)n;
    }

    std::string line;
    if (!socket.line(line) || !starts_with(line, "HTTP/")) {
        result.error = "No answer from " + url.host + ".";
        return result;
    }
    const size_t space = line.find(' ');
    result.status = space == std::string::npos ? -1 : atoi(line.c_str() + space + 1);
    bool chunked = false;
    int64_t length = -1;
    while (socket.line(line) && !line.empty()) {
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string key = lower(trim(line.substr(0, colon)));
        const std::string value = trim(line.substr(colon + 1));
        if (key == "location") result.location = value;
        else if (key == "set-cookie") result.set_cookies.push_back(value);
        else if (key == "content-type") result.content_type = value;
        else if (key == "content-range") result.content_range = value;
        else if (key == "etag") result.etag = value;
        else if (key == "last-modified") result.last_modified = value;
        else if (key == "content-length") length = atoll(value.c_str());
        else if (key == "transfer-encoding") chunked = icontains(value, "chunked");
    }
    if (length > 0) result.content_length = (uint64_t)length;
    const bool redirect = result.status >= 300 && result.status < 400 && !result.location.empty();
    if (method == "HEAD" || redirect || result.status == 204 || result.status == 304) return result;
    if (head && !head(result)) return result;

    std::vector<char> buffer(64 * 1024);
    auto deliver = [&](uint64_t count) -> bool {
        while (count > 0) {
            const ssize_t n = socket.read(buffer.data(), (size_t)std::min<uint64_t>(count, buffer.size()));
            if (n <= 0) {
                result.error = "The connection closed early.";
                result.status = -1;
                return false;
            }
            if (!sink(buffer.data(), (size_t)n)) return false;
            count -= (uint64_t)n;
        }
        return true;
    };
    if (chunked) {
        for (;;) {
            if (!socket.line(line)) break;
            const uint64_t size = strtoull(line.c_str(), nullptr, 16);
            if (size == 0) break;
            if (!deliver(size)) return result;
            socket.line(line);  // the CRLF after each chunk
        }
    } else if (length >= 0) {
        deliver((uint64_t)length);
    } else {
        for (ssize_t n; (n = socket.read(buffer.data(), buffer.size())) > 0;)
            if (!sink(buffer.data(), (size_t)n)) break;
    }
    return result;
}

}  // namespace

HttpRawResult http_perform(const std::string& method, const std::string& url, const std::string& body,
                           const std::vector<std::pair<std::string, std::string>>& headers, int timeout_seconds,
                           const BodySink& sink, const HeadHook& head) {
    HttpRawResult result;
    if (!g_ready) {
        result.error = "The network is not available.";
        return result;
    }
    // A "#fragment" belongs to the page, not the server.
    const std::string target = url.substr(0, url.find('#'));
    if (starts_with(target, "http://")) return perform_plain(method, target, body, headers, timeout_seconds, sink, head);
    if (g_curl_ready) {
        CURLcode code = CURLE_OK;
        HttpRawResult viaCurl = perform_curl(method, target, body, headers, timeout_seconds, sink, head, code);
        // Only when the TLS layer itself failed is the firmware's TLS tried:
        // nothing of the body has been delivered then.
        if (!curl_tls_failure(code)) return viaCurl;
        LOG("http: libcurl TLS failed for %s (%s); trying the firmware's TLS", target.c_str(), curl_easy_strerror(code));
    }

    httpUri uri;
    u32 need = 0;
    if (httpUtilParseUri(&uri, target.c_str(), nullptr, 0, &need) < 0 || !need) {
        result.error = "Invalid address.";
        return result;
    }
    std::vector<char> uri_pool(need);
    if (httpUtilParseUri(&uri, target.c_str(), uri_pool.data(), need, nullptr) < 0) {
        result.error = "Invalid address.";
        return result;
    }
    const httpClientId client = take_client(timeout_seconds);
    if (!client) {
        result.error = "Could not start a connection.";
        return result;
    }
    httpTransId trans = 0;
    s32 rc = httpCreateTransaction(&trans, client, method.c_str(), &uri);
    if (rc < 0) {
        give_back(client, false);
        result.error = code_text("Could not create the request", rc);
        return result;
    }
    bool healthy = true;
    // Aborted after this long without progress (connect, TLS handshake,
    // headers or body), whatever cellHttp's own timeouts do.
    watch_begin(trans, (uint64_t)(timeout_seconds > 0 ? timeout_seconds : 30) * 1000 + 10000);
    Url where_url;
    const std::string where = parse_url(target, where_url) ? where_url.origin() : target;
    for (const auto& [name, value] : headers) {
        httpHeader h;
        h.name = name.c_str();
        h.value = value.c_str();
        httpRequestAddHeader(trans, &h);
    }
    if (!body.empty()) httpRequestSetContentLength(trans, body.size());
    rc = httpSendRequest(trans, body.empty() ? nullptr : body.data(), (u32)body.size(), nullptr);
    if (rc < 0) {
        result.error = watch_end(trans)
            ? "No answer from " + where + " (the secure connection stalled; this console's TLS may not "
              "support the server)."
            : (lib::starts_with(target, "https://") ? "A secure connection to " : "No answer from ") + where +
                  code_text(" could not be made", rc);
        httpDestroyTransaction(trans);
        give_back(client, false);
        return result;
    }
    watch_progress(trans);
    s32 status = 0;
    httpResponseGetStatusCode(trans, &status);
    result.status = status;
    u64 length = 0;
    if (httpResponseGetContentLength(trans, &length) == 0) result.content_length = length;

    // Every header, as GetAllHeaders reports them (two calls: size, then copy).
    u32 items = 0, required = 0;
    httpHeader* list = nullptr;
    if (httpResponseGetAllHeaders(trans, &list, &items, nullptr, 0, &required) == 0 && required) {
        std::vector<char> pool(required);
        if (httpResponseGetAllHeaders(trans, &list, &items, pool.data(), required, nullptr) == 0) {
            for (u32 i = 0; i < items; ++i) {
                if (!list[i].name || !list[i].value) continue;
                const std::string key = lower(list[i].name), value = trim(list[i].value);
                if (key == "location") result.location = value;
                else if (key == "set-cookie") result.set_cookies.push_back(value);
                else if (key == "content-type") result.content_type = value;
                else if (key == "content-range") result.content_range = value;
                else if (key == "etag") result.etag = value;
                else if (key == "last-modified") result.last_modified = value;
            }
        }
    }

    const bool redirect = status >= 300 && status < 400 && !result.location.empty();
    const bool no_body = method == "HEAD" || redirect || status == 204 || status == 304;
    if (!no_body && (!head || head(result))) {
        std::vector<char> buffer(64 * 1024);
        for (;;) {
            u32 got = 0;
            rc = httpRecvResponse(trans, buffer.data(), (u32)buffer.size(), &got);
            if (rc < 0) {
                result.error = code_text("The connection closed early", rc);
                result.status = -1;
                healthy = false;
                break;
            }
            if (got == 0) break;
            watch_progress(trans);
            if (!sink(buffer.data(), got)) {
                // The caller stopped: this connection still has unread data.
                httpTransactionAbortConnection(trans);
                healthy = false;
                break;
            }
        }
    } else if (!no_body) {
        httpTransactionAbortConnection(trans);
        healthy = false;
    }
    if (watch_end(trans)) {
        result.error = "The connection to " + where + " stalled and was closed.";
        result.status = -1;
        healthy = false;
    }
    httpDestroyTransaction(trans);
    give_back(client, healthy);
    return result;
}

}  // namespace lib
