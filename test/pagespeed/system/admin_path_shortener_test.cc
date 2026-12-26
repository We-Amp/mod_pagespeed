/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

// What a public admin console may see of the server's file-system paths and
// internal addresses: every path shape the tokenizer shortens, and every
// shape that only looks like one and must stay as it is.

#include "pagespeed/system/admin_path_shortener.h"

#include <chrono>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

// "…", as the shortened text writes it.
#define E "\xE2\x80\xA6"

struct Shape {
  const char* name;
  const char* in;
  const char* out;
};

// Free text, as a log line holds it.
constexpr Shape kTextShapes[] = {
    // Absolute POSIX paths.
    {"posix", "/var/cache/pagespeed", E "/pagespeed"},
    {"posix trailing slash", "/var/cache/pagespeed/", E "/pagespeed/"},
    {"posix in a sentence", "Cannot open /etc/ssl/certs/site.pem for reading",
     "Cannot open " E "/site.pem for reading"},
    {"posix ends a sentence", "Wrote /var/log/pagespeed/stats.log.",
     "Wrote " E "/stats.log."},
    {"posix after equals", "path=/var/lib/pagespeed/cache", "path=" E "/cache"},
    {"posix in parentheses", "(see /usr/local/etc/pagespeed.conf)",
     "(see " E "/pagespeed.conf)"},
    {"posix in brackets", "[/srv/www/site/index.html]", "[" E "/index.html]"},
    {"posix with brackets inside", "/srv/data(1)/x.css", E "/x.css"},
    {"posix comma list", "/a/b/one,/c/d/two", E "/one," E "/two"},
    {"posix with dollar", "/home/$USER/cache/x", E "/x"},
    {"posix dot dot", "/var/www/../secret/key", E "/key"},
    {"one component stays", "/pagespeed_admin", "/pagespeed_admin"},
    {"root stays", "/", "/"},
    // Socket specs and a second path after a colon.
    {"unix socket", "unix:/var/run/redis/redis.sock", "unix:" E "/redis.sock"},
    {"two paths with a colon", "/opt/a/bin:/opt/b/lib", E "/bin:" E "/lib"},
    {"path then port", "/run/pagespeed/daemon.sock:0", E "/daemon.sock:0"},
    // Windows.
    {"windows drive", "C:\\inetpub\\wwwroot\\site", E "\\site"},
    {"windows drive forward slashes", "D:/cache/pagespeed/files", E "/files"},
    {"windows UNC", "\\\\fileserver\\share\\cache\\pagespeed", E "\\pagespeed"},
    {"windows UNC share only", "\\\\fileserver\\share", E "\\share"},
    {"windows in a sentence", "Failed to create C:\\ProgramData\\ps\\x.tmp: 5",
     "Failed to create " E "\\x.tmp: 5"},
    // file:// URLs and home paths.
    {"file url", "file:///var/www/html/index.html", "file://" E "/index.html"},
    {"file url with host", "file://server/share/doc.txt",
     "file://" E "/doc.txt"},
    {"file url windows", "file:///C:/inetpub/site/a.css", "file://" E "/a.css"},
    {"home", "~/cache/pagespeed", E "/pagespeed"},
    {"home one component stays", "~/cache", "~/cache"},
    // Quoted paths, which may hold spaces and "$".
    {"double quoted with spaces", "open \"/var/www/my site/a b.css\" failed",
     "open \"" E "/a b.css\" failed"},
    {"single quoted with dollar", "'/srv/$app/data dir/x.db': denied",
     "'" E "/x.db': denied"},
    {"quoted windows with spaces", "\"C:\\Program Files\\PageSpeed\\cfg.ini\"",
     "\"" E "\\cfg.ini\""},
    {"json value", "{\"path\":\"/var/lib/ps/file.bin\"}",
     "{\"path\":\"" E "/file.bin\"}"},
    // Not paths: these stay exactly as they are.
    {"url keeps its request path", "fetch https://example.com/a/b/c.css failed",
     "fetch https://example.com/a/b/c.css failed"},
    {"url after a colon", "origin:http://example.com/wp-content/x.js",
     "origin:http://example.com/wp-content/x.js"},
    {"protocol relative", "//cdn.example.com/a/b.js",
     "//cdn.example.com/a/b.js"},
    {"user agent chrome",
     "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
     "Chrome/127.0.0.0 Safari/537.36",
     "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
     "Chrome/127.0.0.0 Safari/537.36"},
    {"user agent windows", "Mozilla/5.0 (Windows NT 10.0; Win64; x64)",
     "Mozilla/5.0 (Windows NT 10.0; Win64; x64)"},
    {"disallow wildcard", "Disallow */wp-content/plugins/*",
     "Disallow */wp-content/plugins/*"},
    {"allow wildcard", "Allow /wp-content/uploads/*",
     "Allow /wp-content/uploads/*"},
    {"request path with query", "GET /a/b.css?v=1", "GET /a/b.css?v=1"},
    {"mime type", "text/html; charset=utf-8", "text/html; charset=utf-8"},
    {"slash inside a word", "host.example.com/a/b", "host.example.com/a/b"},
    {"fraction", "served 3/4 of requests", "served 3/4 of requests"},
    {"ip address in text", "client 10.0.0.5 and 127.0.0.1:8080",
     "client 10.0.0.5 and 127.0.0.1:8080"},
    {"version number", "version 1.15.0.0-1", "version 1.15.0.0-1"},
    {"time", "12:30:45", "12:30:45"},
    {"drive-like inside a word", "unix:abc", "unix:abc"},
    {"empty", "", ""},
};

TEST(AdminPathShortenerTest, TextShapes) {
  for (const Shape& shape : kTextShapes) {
    EXPECT_EQ(shape.out, ShortenServerPaths(shape.in)) << shape.name;
    // Shortening twice changes nothing more.
    EXPECT_EQ(shape.out, ShortenServerPaths(shape.out)) << shape.name;
  }
}

// One "Options" line as RewriteOptions::OptionsToString writes it.
GoogleString OptionsText(StringPiece name, StringPiece value) {
  return StrCat("Version: 14: on\n\nFilters\n\nOptions\n  ", name, " (x)  ",
                value, "\n\nDomain Lawyer\n");
}

constexpr Shape kOptionShapes[] = {
    {"FileCachePath", "/var/cache/mod_pagespeed", E "/mod_pagespeed"},
    {"LogDir", "/var/log/pagespeed", E "/pagespeed"},
    {"SslCertDirectory", "/etc/ssl/certs", E "/certs"},
    {"SslCertFile", "/etc/pki/tls/cert.pem", E "/cert.pem"},
    {"FileCachePath", "C:\\ProgramData\\PageSpeed\\cache", E "\\cache"},
    // A path option's value is one path, spaces and patterns included.
    {"FileCachePath", "C:\\Program Files\\PageSpeed\\cache", E "\\cache"},
    {"LogDir", "/srv/my site/logs/pagespeed", E "/pagespeed"},
    {"FileCachePath", "C:\\Users\\John Smith\\AppData\\Local\\cache",
     E "\\cache"},
    {"GeneratedFilePrefix", "/var/cache/gen/*x", E "/*x"},
    {"RedisServer", "10.1.2.3:6379", "[internal address]"},
    {"RedisServer", "unix:/var/run/redis/redis.sock", "unix:" E "/redis.sock"},
    {"RedisServer", "localhost", "[internal address]"},
    {"MemcachedServers", "127.0.0.1:11211,cache2.internal:11211",
     "[internal address],[internal address]"},
    {"MemcachedServers", "[::1]:11211", "[internal address]"},
    {"DaemonSocketPath", "/run/pagespeed/optimizer.sock", E "/optimizer.sock"},
    {"DownstreamCachePurgeLocationPrefix", "http://127.0.0.1:8020/purge",
     "http://[internal address]/purge"},
    {"RemoteConfigurationUrl", "http://192.168.1.10/pagespeed.conf",
     "http://[internal address]/pagespeed.conf"},
    {"RemoteConfigurationUrl", "https://config.example.com/a/b.conf",
     "https://config.example.com/a/b.conf"},
    // A request path on this server stays.
    {"AdminPath", "/admin/pagespeed", "/admin/pagespeed"},
    {"BeaconUrl", "/mod/pagespeed_beacon", "/mod/pagespeed_beacon"},
    // Values that are not paths stay.
    {"AllowVaryOn", "Accept,User-Agent", "Accept,User-Agent"},
    {"ImageMaxRewritesAtOnce", "8", "8"},
    {"FetchProxy", "***", "***"},
    // A host:port value that names an internal service.
    {"FetchProxy", "10.0.0.9:3128", "[internal address]"},
    {"TestProxy", "proxy.example.com:3128", "[internal address]"},
    {"ExperimentalCentralControllerPort", "8001", "[internal address]"},
    {"ExperimentalCentralControllerPort", "0", "0"},
    {"ExampleUpstreamHost", "proxy.internal:3128", "[internal address]"},
    {"ExampleUpstreamHost", "backend:8080", "[internal address]"},
    {"ExampleUpstreamHost", "cdn.example.com:443", "cdn.example.com:443"},
    // Elsewhere a "name:number" value is not an address.
    {"ExampleAspectRatio", "16:9", "16:9"},
    {"ExampleStartTime", "10:30", "10:30"},
    {"ExampleSetting", "shared:1", "shared:1"},
};

TEST(AdminPathShortenerTest, OptionShapes) {
  for (const Shape& shape : kOptionShapes) {
    EXPECT_EQ(OptionsText(shape.name, shape.out),
              ShortenServerPathsInConfig(OptionsText(shape.name, shape.in)))
        << shape.name << " " << shape.in;
  }
}

TEST(AdminPathShortenerTest, WholePaths) {
  EXPECT_EQ(E "\\cache",
            ShortenWholePath("C:\\Users\\John Smith\\AppData\\Local\\"
                             "pagespeed\\cache"));
  EXPECT_EQ(E "/cyclone.dat",
            ShortenWholePath("/srv/my site/cache/cyclone.dat"));
  EXPECT_EQ(E "/site pack.json",
            ShortenWholePath("/etc/page speed/packs/site pack.json"));
  EXPECT_EQ(E "\\share", ShortenWholePath("\\\\fileserver\\pagespeed\\share"));
  // Not a path: the free-text rules apply.
  EXPECT_EQ("site.json", ShortenWholePath("site.json"));
  EXPECT_EQ("", ShortenWholePath(""));
}

// Message lines: the module's own cache messages and internal addresses
// that carry a port.
constexpr Shape kMessageShapes[] = {
    {"redis auth", "Redis AUTH rejected by redis-a.example.com:6379: WRONGPASS",
     "Redis AUTH rejected by [internal address]: WRONGPASS"},
    {"memcached add",
     "MemcachedCache: Failed to add server cache1:11211: host lookup failure",
     "MemcachedCache: Failed to add server [internal address]: host lookup "
     "failure"},
    {"redis connect", "Initiating connection Redis server at 10.0.0.5:6379",
     "Initiating connection Redis server at [internal address]"},
    {"redis unix socket", "Redis server at unix:/run/redis/r.sock",
     "Redis server at unix:" E "/r.sock"},
    {"private with port", "Redis server 10.0.0.5:6379 timed out",
     "Redis server [internal address] timed out"},
    {"loopback with port", "memcached 127.0.0.1:11211 down",
     "memcached [internal address] down"},
    {"bracketed with port", "connect to [fe80::1%eth0]:6379 failed",
     "connect to [internal address] failed"},
    {"localhost with port", "dial localhost:8080.", "dial [internal address]."},
    {"internal url", "Fetch failed for http://127.0.0.1:8080/a/b.css",
     "Fetch failed for http://[internal address]/a/b.css"},
    {"redis by dotted name", "Redis server at cache.example.net failed",
     "Redis server at [internal address] failed"},
    // These stay.
    {"phrase before a word", "The Redis server at this site is slow",
     "The Redis server at this site is slow"},
    {"phrase before a bare name", "Failed to add server cache1: no port",
     "Failed to add server cache1: no port"},
    {"no port", "listening on 10.0.0.5", "listening on 10.0.0.5"},
    {"public with port", "peer 8.8.8.8:53", "peer 8.8.8.8:53"},
    {"user agent", "Chrome/127.0.0.0 Safari/537.36",
     "Chrome/127.0.0.0 Safari/537.36"},
    {"time", "at 10:30:45", "at 10:30:45"},
    {"version", "version 10.0.0.1", "version 10.0.0.1"},
    {"public url", "Fetch of https://example.com:8443/a.css",
     "Fetch of https://example.com:8443/a.css"},
};

TEST(AdminPathShortenerTest, MessageShapes) {
  for (const Shape& shape : kMessageShapes) {
    EXPECT_EQ(shape.out, ShortenServerMessage(shape.in)) << shape.name;
    EXPECT_EQ(shape.out, ShortenServerMessage(shape.out)) << shape.name;
  }
}

TEST(AdminPathShortenerTest, ConfigSections) {
  const char kConfig[] =
      "Version: 14: on\n"
      "\n"
      "Filters\n"
      "ah\tAdd Head\n"
      "\n"
      "Options\n"
      "  FileCachePath (afcp)      /var/cache/pagespeed\n"
      "  RedisServer (rds)         192.168.0.7:6379\n"
      "  StatisticsPath (sp)       /ps/statistics\n"
      "\n"
      "Domain Lawyer\n"
      "  http://www.example.com/ Auth OriginDomain:http://10.0.0.8:8080/\n"
      "  http://cdn.example.com/ Auth\n"
      "\n"
      "Rejected request map\n"
      " UserAgent *Chrome/127.0.0.0*\n"
      "\n"
      "Override caching wildcards\n"
      "*/wp-content/plugins/*\n"
      "\n"
      "Invalidation Timestamp: (none)";
  const char kShortened[] =
      "Version: 14: on\n"
      "\n"
      "Filters\n"
      "ah\tAdd Head\n"
      "\n"
      "Options\n"
      "  FileCachePath (afcp)      " E
      "/pagespeed\n"
      "  RedisServer (rds)         [internal address]\n"
      "  StatisticsPath (sp)       /ps/statistics\n"
      "\n"
      "Domain Lawyer\n"
      "  http://www.example.com/ Auth OriginDomain:http://[internal address]/\n"
      "  http://cdn.example.com/ Auth\n"
      "\n"
      "Rejected request map\n"
      " UserAgent *Chrome/127.0.0.0*\n"
      "\n"
      "Override caching wildcards\n"
      "*/wp-content/plugins/*\n"
      "\n"
      "Invalidation Timestamp: (none)";
  EXPECT_EQ(kShortened, ShortenServerPathsInConfig(kConfig));
  EXPECT_EQ(kShortened, ShortenServerPathsInConfig(kShortened));
}

TEST(AdminPathShortenerTest, InternalHosts) {
  for (const char* host :
       {"127.0.0.1",       "10.0.0.1",       "172.16.0.1",
        "172.31.255.255",  "192.168.1.1",    "169.254.169.254",
        "100.64.0.1",      "0.0.0.0",        "::1",
        "[::1]",           "fd00::1",        "FE80::1%eth0",
        "::ffff:10.0.0.1", "localhost",      "LOCALHOST.",
        "redis",           "cache.internal", "db.local",
        "a.lan",           "x.home.arpa"}) {
    EXPECT_TRUE(IsInternalHost(host)) << host;
  }
  for (const char* host :
       {"", "8.8.8.8", "172.32.0.1", "192.169.0.1", "2001:db8::1",
        "::ffff:8.8.8.8", "example.com", "www.example.com", "256.1.1.1",
        "1.2.3", "localhost.example.com"}) {
    EXPECT_FALSE(IsInternalHost(host)) << host;
  }
}

// The cache backends' status text, as the cache page shows it.
constexpr Shape kBackendShapes[] = {
    {"cyclone file", "Cyclone cache '/var/cache/ps/cyclone.dat' statistics:",
     "Cyclone cache '" E "/cyclone.dat' statistics:"},
    {"redis server", "Statistics for Redis (10.0.0.7:6379):",
     "Statistics for Redis ([internal address]):"},
    {"redis by configured name", "Statistics for Redis (redis-primary:6379):",
     "Statistics for Redis ([internal address]):"},
    {"redis unix socket", "Statistics for Redis (unix:/run/redis/r.sock):",
     "Statistics for Redis (unix:" E "/r.sock):"},
    {"redis connection",
     "Connection 192.168.4.5:6380:", "Connection [internal address]:"},
    {"redis info field", "master_host:10.1.1.1",
     "master_host:[internal address]"},
    {"redis replica", "slave0:ip=172.16.0.9,port=6379,state=online",
     "slave0:ip=[internal address],port=6379,state=online"},
    {"redis executable", "executable:/usr/local/bin/redis-server",
     "executable:" E "/redis-server"},
    {"redis config file", "config_file:/etc/redis/redis.conf",
     "config_file:" E "/redis.conf"},
    {"memcached server", "memcached server localhost:11211: version 1.6.21",
     "memcached server [internal address]: version 1.6.21"},
    {"memcached by configured dotted name",
     "memcached server cache.example.net:11211",
     "memcached server [internal address]"},
    {"ipv6 bracketed", "server [fd00::5]:6379 up",
     "server [internal address] up"},
    {"ipv6 bare", "bind ::1 and fe80::1",
     "bind [internal address] and "
     "[internal address]"},
    {"internal name", "host cache.internal:11211", "host [internal address]"},
    // Not addresses: these stay.
    {"configured bare name without port", "Statistics for redis-primary",
     "Statistics for redis-primary"},
    {"word redis", "redis_version:7.2.4", "redis_version:7.2.4"},
    {"counter", "uptime_in_seconds:12345", "uptime_in_seconds:12345"},
    {"port field", "tcp_port:6379", "tcp_port:6379"},
    {"public address", "peer 8.8.8.8:53", "peer 8.8.8.8:53"},
    {"product token", "Chrome/127.0.0.0 Safari/537.36",
     "Chrome/127.0.0.0 Safari/537.36"},
    {"time", "12:30:45", "12:30:45"},
    {"public name", "cdn.example.com:443", "cdn.example.com:443"},
};

TEST(AdminPathShortenerTest, BackendShapes) {
  const StringVector hosts = {"redis-primary", "cache.example.net"};
  for (const Shape& shape : kBackendShapes) {
    EXPECT_EQ(shape.out, ShortenCacheBackendStatus(shape.in, hosts))
        << shape.name;
    EXPECT_EQ(shape.out, ShortenCacheBackendStatus(shape.out, hosts))
        << shape.name;
  }
}

// Every pass is linear: 200 KB of the inputs that used to make a pass
// quadratic (minutes per input) take milliseconds.  The bound leaves room
// for sanitizer builds and loaded machines.
TEST(AdminPathShortenerTest, LargeInputsAreLinear) {
  const size_t kSize = 200 * 1024;
  const StringVector hosts = {"redis-primary"};
  for (const char* unit : {"a:", "[", "1:", "a.", "fd00:", "x ", "/a",
                           "10.0.0.1:", "http://", "Failed to add server "}) {
    GoogleString text;
    while (text.size() < kSize) text += unit;
    const auto begin = std::chrono::steady_clock::now();
    ShortenCacheBackendStatus(text, hosts);
    ShortenServerMessage(text);
    ShortenServerPathsInConfig(StrCat("Options\n  LogDir (ald)  ", text));
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - begin)
            .count();
    EXPECT_LT(elapsed_ms, 10000) << unit;
  }
}

TEST(AdminPathShortenerTest, HostPorts) {
  for (const char* host :
       {"fake_hostname:80", "localhost", "localhost:8080", "web-1",
        "10.0.0.2:80", "[::1]:8080", "box.internal:80"}) {
    EXPECT_EQ(kInternalAddress, MaskInternalHostPort(host)) << host;
  }
  for (const char* host :
       {"www.example.com", "www.example.com:8080", "93.184.216.34:80", ""}) {
    EXPECT_EQ(host, MaskInternalHostPort(host)) << host;
  }
}

TEST(AdminPathShortenerTest, JsonStrings) {
  GoogleString out;
  ASSERT_TRUE(ShortenServerPathsInJson(
      R"({"entries":[{"details":{"files":["/var/a/b.css","x"]},)"
      R"("message":"read /srv/www/site/a.css from https://example.com/a/b.css",)"
      R"("seq":0,"timestamp":1759230000000}],"next_since":0})",
      &out));
  EXPECT_EQ(R"({"entries":[{"details":{"files":["\u2026/b.css","x"]},)"
            R"("message":"read \u2026/a.css from https://example.com/a/b.css",)"
            R"("seq":0,"timestamp":1759230000000}],"next_since":0})",
            out);
  out = "untouched";
  EXPECT_FALSE(ShortenServerPathsInJson("", &out));
  EXPECT_FALSE(ShortenServerPathsInJson("[]", &out));
  EXPECT_FALSE(ShortenServerPathsInJson("{\"a\":1,\"a\":2}", &out));
  EXPECT_FALSE(ShortenServerPathsInJson("{} trailing", &out));
  EXPECT_EQ("untouched", out);
}

#undef E

}  // namespace
}  // namespace net_instaweb
