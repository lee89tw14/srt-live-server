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

#ifndef _SLSRecorder_INCLUDE_
#define _SLSRecorder_INCLUDE_

#include <cstdint>
#include <string>

// Recording settings, read at start (and on reload) from sls.conf and
// SLS_RECORD* env vars.
#define SLS_RECORD_DEFAULT_DIR "/var/lib/sls/recordings"

struct sls_record_conf_t {
    bool        enabled   = false;
    std::string dir       = SLS_RECORD_DEFAULT_DIR;
    int         max_days  = 0;   // delete recordings older than this; 0 = keep
    int64_t     max_bytes = 0;   // delete oldest beyond this total; 0 = no cap
};

// Sets the process-wide settings and, once recording is on, starts the
// cleanup thread. Returns false, after logging why, when a setting from
// sls.conf or an SLS_RECORD* env var is invalid.
bool sls_record_configure(const char *conf_record, const char *conf_dir, int conf_max_days, int conf_max_gb);
sls_record_conf_t sls_record_conf();

// Writes one publish session to <dir>/<name>/<UTC start time>.ts, exactly the
// bytes the publisher sent, in order.
class CSLSRecorder
{
public:
    CSLSRecorder() = default;
    CSLSRecorder(const CSLSRecorder &) = delete;
    CSLSRecorder &operator=(const CSLSRecorder &) = delete;
    ~CSLSRecorder();
    // Arms the recorder; the file is created when the first packet arrives.
    void start(const std::string &name);
    void write(const char *data, int len);
    void close();

private:
    bool open();

    std::string m_name;   // empty: not recording
    int         m_fd = -1;
    std::string m_path;
    int64_t     m_bytes = 0;
};

#endif
