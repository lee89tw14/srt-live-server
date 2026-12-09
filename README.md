# SRT Live Server

## Overview

SRT Live Server (sls) is a low latency streaming server that is using SRT (Secure Reliable Transport). This fork includes a secure REST API with authentication, SQLite database storage, and rate limiting for production use.

## Features

- **SRT Protocol Support**: Low latency streaming with SRT
- **Secure REST API**: Authentication with API keys and rate limiting
- **SQLite Database**: Persistent storage for stream IDs and configuration
- **Access Logging**: Complete audit trail of API usage
- **Docker Support**: Easy deployment with docker-compose
- **Dynamic end-to-end Latency**: Latency can be determined by the client

## Quick Start with Docker

1. Clone the repository:
```bash
git clone https://github.com/lee89tw14/srt-live-server.git
cd srt-live-server
```

2. Start with docker-compose:
```bash
docker-compose up -d
```

3. Check the logs for the admin API key:
```bash
docker-compose logs | grep "admin API key"
```

You'll see something like:
```
Generated default admin API key: AbCdEfGhIjKlMnOpQrStUvWxYz123456
IMPORTANT: Save this key securely. It will not be shown again.
```

## Configuration

### Ports

- `4000/udp`: Player port (SRT output)
- `4001/udp`: Publisher port (SRT input)
- `4002/udp`: Publisher port for an SRTLA receiver such as `srtla_rec` (`listen_publisher_srtla`; not published by `docker-compose.yml`)
- `8080/tcp`: HTTP API port

### Recording

With recording on, every publish session is written to one file, `<record_path>/<player ID>/<UTC start time>.ts`, for example `/var/lib/sls/recordings/play_abc/20261209-154049Z.ts`. The file holds exactly the bytes the publisher sent, in order, without remuxing, so it is as good as the stream that reached the server. A session that sends no data leaves no file. Packets that never reached the server, even after SRT retransmission, are missing from the file as well.

| `sls.conf` (`srt` block) | Environment variable (overrides) | Default in the shipped `sls.conf` | Meaning |
|---|---|---|---|
| `record` | `SLS_RECORD` | `off` | `on` or `off` |
| `record_path` | `SLS_RECORD_DIR` | `/var/lib/sls/recordings` | absolute path; one subdirectory per player ID |
| `record_max_days` | `SLS_RECORD_MAX_DAYS` | `7` | delete recordings older than this; `0` keeps them |
| `record_max_gb` | `SLS_RECORD_MAX_GB` | `50` | delete the oldest recordings while the total is above this many GiB; `0` is no cap |

A background thread deletes old recordings at start, when a session starts and every 10 minutes. It never deletes a file that is still being written, and it does not follow symlinks. If the disk fills up, recording stops for that session with an error in the log, and the stream itself goes on.

Earlier versions had `record_hls`, `record_hls_segment_duration` and `record_hls_path_prefix`, which cut the stream into HLS segments. They were removed in 1.5.4, and `sls` refuses to start with them in `sls.conf`.

## API Usage

See [API.md](API.md) for complete API documentation.

### Quick Examples

1. **Add a stream mapping**:
```bash
curl -X POST -H "Authorization: Bearer YOUR_API_KEY" \
  -H "Content-Type: application/json" \
  -d '{"publisher":"studio","player":"live"}' \
  http://hostname:8080/api/stream-ids
```

2. **List all streams**:
```bash
curl -H "Authorization: Bearer YOUR_API_KEY" \
  http://hostname:8080/api/stream-ids
```

3. **Get stream statistics**:
```bash
curl http://hostname:8080/stats/live
```

The stats endpoint returns publisher metrics. When using SRTLA (link aggregation), per-peer connection stats are included:

```json
{
  "status": "ok",
  "publisher": {
    "bitrate": 8000,
    "throughput": 8300,
    "rtt": 15.5,
    "buffer": 2920,
    "dropped_pkts": 30,
    "uptime": 3600,
    "latency": 3000,
    "peers": [
      {
        "connection_id": "a3f2b1c0",
        "bitrate": 5000,
        "throughput": 5200,
        "jitter": 1.2,
        "uptime": 3600
      },
      {
        "connection_id": "7e4d9f12",
        "bitrate": 3000,
        "throughput": 3100,
        "jitter": 4.8,
        "uptime": 3580
      }
    ]
  }
}
```

| Field | Description |
|-------|-------------|
| `connection_id` | Anonymized identifier per SRTLA connection (stable per session) |
| `bitrate` | Usable payload bitrate in kbps for this connection (updated every 1s) |
| `throughput` | Total network throughput in kbps including retransmissions; `publisher.throughput` is the sum across all connections |
| `jitter` | Smoothed network jitter in milliseconds (RFC 3550 EWMA, lower = more stable) |
| `uptime` | Connection uptime in seconds |

The `peers` array is only present when SRTLA connections are active.

> **Deprecated:** The `legacy=1` query parameter returns the old stats format (under `publishers.live`, without `peers`) for compatibility with older clients such as NOALBS < 2.14.0. It is deprecated and will be removed in a future release — migrate to the default format above. Responses to `legacy=1` requests include a `Deprecation: true` header.

## Streaming URLs

### Publisher (Input)
```
srt://hostname:4001?streamid=publisher_id
```

### Player (Output)
```
srt://hostname:4000?streamid=player_id
```

## Security Considerations

1. **Protect the Admin API Key**: It is printed once, on first start. More keys can be created with `POST /api/keys`; the API cannot list or revoke keys
2. **Use HTTPS**: In production, use a reverse proxy with SSL/TLS
3. **Network Security**: Restrict API access to trusted networks
4. **Regular Backups**: Backup the SQLite database regularly
5. **Monitor Logs**: Check access logs for suspicious activity


## Test video feed:

Create publisher and player id using the api:

```bash
curl -X POST -H "Authorization: Bearer YOUR_API_KEY" \
  -H "Content-Type: application/json" \
  -d '{"publisher":"publisher_id","player":"player_id"}' \
  http://hostname:8080/api/stream-ids
```

```
ffmpeg -re -f lavfi -i testsrc2=size=640x360:rate=25 -f lavfi -i sine=frequency=1000:sample_rate=48000 -c:v libx264 -preset ultrafast -tune zerolatency -c:a aac -f mpegts "srt://hostname:4001?streamid=publisher_id"
```

Receive it with OBS or VLC: `srt://hostname:4000?streamid=player_id`

## Support

The issue tracker of this fork is disabled. Open a pull request on GitHub for fixes.

## License

This project is licensed under the MIT License - see the LICENSE file for details.
