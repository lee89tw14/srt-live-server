/**
 * The MIT License (MIT)
 *
 * Copyright (c) 2026 lee89tw14
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <mutex>
#include <set>
#include <sys/stat.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <vector>

#include "SLSRecorder.hpp"
#include "SLSLog.hpp"
#include "common.hpp"

namespace fs = std::filesystem;

// g_mu guards everything below. The prune thread holds it only around single
// unlink/rmdir calls, and open() holds it while it creates the stream dir and
// the file, so pruning never removes a directory a session is about to use.
static std::mutex              g_mu;
static sls_record_conf_t       g_conf;
static std::set<std::string>   g_open;        // files being written now
static std::condition_variable g_wake;
static bool                    g_prune_now = true;
static std::once_flag          g_thread_once;

static const auto PRUNE_INTERVAL = std::chrono::minutes(10);
static const int  IN_USE_SECONDS = 60;        // fallback for files another process writes

sls_record_conf_t sls_record_conf()
{
    std::lock_guard<std::mutex> lock(g_mu);
    return g_conf;
}

// Parses an env var holding an integer in [lo, hi]. Unset or empty keeps *out.
static bool env_int(const char *name, int lo, int hi, int *out)
{
    const char *v = getenv(name);
    if (v == NULL || *v == '\0') {
        return true;
    }
    char *end = NULL;
    errno = 0;
    long n = strtol(v, &end, 10);
    if (errno != 0 || *end != '\0' || n < lo || n > hi) {
        sls_log(SLS_LOG_ERROR, "%s='%s' is not a whole number from %d to %d.", name, v, lo, hi);
        return false;
    }
    *out = (int)n;
    return true;
}

static void prune_thread();

bool sls_record_configure(const char *conf_record, const char *conf_dir, int conf_max_days, int conf_max_gb)
{
    std::string record = conf_record ? conf_record : "";
    if (const char *v = getenv("SLS_RECORD")) {
        if (*v != '\0') record = v;
    }
    if (record != "" && record != "on" && record != "off") {
        sls_log(SLS_LOG_ERROR, "record must be 'on' or 'off', got '%s'.", record.c_str());
        return false;
    }

    std::string dir = (conf_dir && *conf_dir) ? conf_dir : SLS_RECORD_DEFAULT_DIR;
    if (const char *v = getenv("SLS_RECORD_DIR")) {
        if (*v != '\0') dir = v;
    }
    if (dir[0] != '/') {
        sls_log(SLS_LOG_ERROR, "the recording dir must be an absolute path, got '%s'.", dir.c_str());
        return false;
    }

    int max_days = conf_max_days;
    int max_gb   = conf_max_gb;
    if (!env_int("SLS_RECORD_MAX_DAYS", 0, 36500, &max_days) ||
        !env_int("SLS_RECORD_MAX_GB", 0, 1000000, &max_gb)) {
        return false;
    }

    bool enabled = (record == "on");
    {
        std::lock_guard<std::mutex> lock(g_mu);
        g_conf.enabled   = enabled;
        g_conf.dir       = dir;
        g_conf.max_days  = max_days;
        g_conf.max_bytes = (int64_t)max_gb << 30;
        g_prune_now      = true;
    }
    g_wake.notify_one();
    if (enabled) {
        sls_log(SLS_LOG_INFO, "recording on: dir='%s', max_days=%d (0 = keep), max_gb=%d GiB (0 = no cap).",
                dir.c_str(), max_days, max_gb);
        std::call_once(g_thread_once, [] { std::thread(prune_thread).detach(); });
    }
    return true;
}

// A stream ID may hold any byte; the directory name keeps [A-Za-z0-9._-],
// never starts with a dot and stays far below NAME_MAX, so it cannot leave
// the recording dir. A long ID keeps a prefix plus a hash of the whole ID.
static std::string safe_dir_name(const std::string &name)
{
    std::string out;
    for (unsigned char c : name) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '_' || c == '-';
        out += ok ? (char)c : '_';
    }
    if (out.empty() || out[0] == '.') {
        out = "_" + out;
    }
    if (out.size() > 200) {
        uint64_t h = 1469598103934665603ULL; // FNV-1a
        for (unsigned char c : name) {
            h = (h ^ c) * 1099511628211ULL;
        }
        char hex[17];
        snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)h);
        out = out.substr(0, 180) + "-" + hex;
    }
    return out;
}

CSLSRecorder::~CSLSRecorder()
{
    close();
}

void CSLSRecorder::start(const std::string &name)
{
    close();
    m_name = name;
}

bool CSLSRecorder::open()
{
    char stamp[32];
    time_t now = time(NULL);
    struct tm tm_utc;
    gmtime_r(&now, &tm_utc);
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%SZ", &tm_utc);

    std::unique_lock<std::mutex> lock(g_mu);
    fs::path dir = fs::path(g_conf.dir) / safe_dir_name(m_name);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        lock.unlock();
        sls_log(SLS_LOG_ERROR, "recording: cannot create '%s': %s.", dir.c_str(), ec.message().c_str());
        return false;
    }

    // A publisher that reconnects within the same second gets -1, -2, ...
    for (int i = 0; i < 100; i++) {
        std::string file = std::string(stamp) + (i ? "-" + std::to_string(i) : "") + ".ts";
        std::string path = (dir / file).string();
        int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0) {
            m_fd = fd;
            m_path = path;
            m_bytes = 0;
            g_open.insert(path);
            g_prune_now = true;
            lock.unlock();
            g_wake.notify_one();
            sls_log(SLS_LOG_INFO, "recording: started '%s'.", m_path.c_str());
            return true;
        }
        if (errno != EEXIST) {
            int err = errno;
            lock.unlock();
            sls_log(SLS_LOG_ERROR, "recording: cannot create '%s': %s.", path.c_str(), strerror(err));
            return false;
        }
    }
    lock.unlock();
    sls_log(SLS_LOG_ERROR, "recording: too many recordings named '%s*' in '%s'.", stamp, dir.c_str());
    return false;
}

void CSLSRecorder::write(const char *data, int len)
{
    if (m_fd < 0) {
        // The file is created with the first packet, so a publisher that
        // connects and sends nothing leaves no empty file.
        if (m_name.empty() || !open()) {
            m_name.clear();
            return;
        }
    }
    while (len > 0) {
        ssize_t n = ::write(m_fd, data, len);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            // Disk full or gone: keep streaming, stop recording this session.
            sls_log(SLS_LOG_ERROR, "recording: write to '%s' failed: %s; recording stopped.",
                    m_path.c_str(), n < 0 ? strerror(errno) : "wrote 0 bytes");
            close();
            return;
        }
        data += n;
        len -= n;
        m_bytes += n;
    }
}

void CSLSRecorder::close()
{
    m_name.clear();
    if (m_fd < 0) {
        return;
    }
    ::close(m_fd);
    m_fd = -1;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        g_open.erase(m_path);
    }
    sls_log(SLS_LOG_INFO, "recording: finished '%s', %lld bytes.", m_path.c_str(), (long long)m_bytes);
}

// One pass of max_days and max_gb over <dir>/<stream>/*.ts. Symlinks are
// neither followed nor deleted, so nothing outside the recording dir is touched.
static void prune(const sls_record_conf_t &conf)
{
    struct entry {
        fs::path  path;
        time_t    mtime;
        uintmax_t size;
    };
    std::vector<entry> files;
    std::vector<fs::path> dirs;
    std::error_code ec;
    fs::directory_iterator top(conf.dir, ec);
    if (ec) {
        if (ec != std::errc::no_such_file_or_directory) {
            sls_log(SLS_LOG_ERROR, "recording: cannot read '%s': %s.", conf.dir.c_str(), ec.message().c_str());
        }
        return;
    }
    for (const fs::directory_entry &d : top) {
        if (!fs::is_directory(d.symlink_status(ec))) {
            continue;
        }
        dirs.push_back(d.path());
        for (const fs::directory_entry &f : fs::directory_iterator(d.path(), ec)) {
            struct stat st;
            if (f.path().extension() == ".ts" && lstat(f.path().c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                files.push_back({f.path(), st.st_mtime, (uintmax_t)st.st_size});
            }
        }
    }

    std::sort(files.begin(), files.end(), [](const entry &a, const entry &b) { return a.mtime < b.mtime; });
    uintmax_t total = 0;
    for (const entry &f : files) {
        total += f.size;
    }
    time_t now = time(NULL);
    time_t too_old = now - (time_t)conf.max_days * 86400;
    for (const entry &f : files) {
        bool old = conf.max_days > 0 && f.mtime < too_old;
        bool over = conf.max_bytes > 0 && total > (uintmax_t)conf.max_bytes;
        if (!old && !over) {
            break;
        }
        std::unique_lock<std::mutex> lock(g_mu);
        if (g_open.count(f.path.string()) || f.mtime > now - IN_USE_SECONDS) {
            continue; // still being written
        }
        bool removed = fs::remove(f.path, ec);
        lock.unlock();
        if (removed) {
            total -= f.size;
            sls_log(SLS_LOG_INFO, "recording: deleted '%s' (%s).", f.path.c_str(),
                    old ? "older than record_max_days" : "over record_max_gb");
        } else if (ec) {
            sls_log(SLS_LOG_ERROR, "recording: cannot delete '%s': %s.", f.path.c_str(), ec.message().c_str());
        }
    }
    for (const fs::path &d : dirs) {
        std::lock_guard<std::mutex> lock(g_mu);
        fs::remove(d, ec); // only succeeds when empty
    }
}

// Runs at start, whenever a recording starts and every PRUNE_INTERVAL, off
// the epoll workers, so unlinking big files never stalls a stream.
static void prune_thread()
{
    std::unique_lock<std::mutex> lock(g_mu);
    for (;;) {
        g_wake.wait_for(lock, PRUNE_INTERVAL, [] { return g_prune_now; });
        g_prune_now = false;
        sls_record_conf_t conf = g_conf;
        if (!conf.enabled || (conf.max_days == 0 && conf.max_bytes == 0)) {
            continue;
        }
        lock.unlock();
        try {
            prune(conf);
        } catch (const std::exception &e) {
            sls_log(SLS_LOG_ERROR, "recording: cleanup of '%s' failed: %s.", conf.dir.c_str(), e.what());
        }
        lock.lock();
    }
}
