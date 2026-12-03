// Album art downloader with a persistent HTTP/1.1 connection.
//
// SpotifyArduino's getImage() opens a fresh TLS connection for every image and
// closes it straight afterwards. On an ESP32 the certificate chain served by
// i.scdn.co is ECDSA, and verifying it in software costs a couple of seconds.
// Reusing a keep-alive connection means that cost is only paid once instead of
// once per track.
#pragma once

#include <WiFiClientSecure.h>
#include <FS.h>

extern const uint8_t spotify_ca_bundle[] asm("_binary_x509_crt_bundle_start");

namespace AlbumArt
{

static WiFiClientSecure secureClient;
static bool clientConfigured = false;
static char currentHost[64] = {0};
static char currentPath[256] = {0};
static unsigned long lastActivityMs = 0;
static unsigned long lastPingMs = 0;

// CDN edges keep an idle keep-alive connection open for several minutes. Ping
// well inside that window so the next album art request skips the handshake.
static const unsigned long kPingIntervalMs = 60000;
// Give up on a connection that has been unused for this long (paused playback).
static const unsigned long kMaxIdleMs = 15 * 60000;

static void configure()
{
  if (!clientConfigured)
  {
    secureClient.setCACertBundle(spotify_ca_bundle);
    secureClient.setTimeout(6); // seconds
    clientConfigured = true;
  }
}

static bool parseUrl(const char *url, char *host, size_t hostLen, char *path, size_t pathLen)
{
  if (strncmp(url, "https://", 8) != 0)
    return false;

  const char *hostStart = url + 8;
  const char *slash = strchr(hostStart, '/');
  if (slash == NULL)
    return false;

  size_t hostSize = slash - hostStart;
  if (hostSize == 0 || hostSize >= hostLen)
    return false;

  memcpy(host, hostStart, hostSize);
  host[hostSize] = '\0';

  strncpy(path, slash, pathLen - 1);
  path[pathLen - 1] = '\0';
  return true;
}

static void disconnect()
{
  secureClient.stop();
  currentHost[0] = '\0';
  currentPath[0] = '\0';
  lastActivityMs = 0;
}

static bool connectHost(const char *host)
{
  unsigned long start = millis();
  if (!secureClient.connect(host, 443))
  {
    Serial.printf("album art connect %s: FAILED in %lu ms\n", host, millis() - start);
    disconnect();
    return false;
  }

  strncpy(currentHost, host, sizeof(currentHost) - 1);
  currentHost[sizeof(currentHost) - 1] = '\0';
  lastActivityMs = millis();
  lastPingMs = lastActivityMs;
  Serial.printf("album art connect %s: %lu ms\n", host, millis() - start);
  return true;
}

static bool sendRequest(const char *method, const char *host, const char *path)
{
  char request[512];
  int requestLen = snprintf(request, sizeof(request),
                            "%s %s HTTP/1.1\r\n"
                            "Host: %s\r\n"
                            "Accept: image/*\r\n"
                            "Connection: keep-alive\r\n\r\n",
                            method, path, host);
  if (requestLen <= 0 || requestLen >= (int)sizeof(request))
    return false;
  return secureClient.write((const uint8_t *)request, requestLen) == (size_t)requestLen;
}

static bool readLine(char *line, size_t lineLen)
{
  size_t used = 0;
  unsigned long start = millis();
  while (millis() - start < 3000)
  {
    int c = secureClient.read();
    if (c < 0)
    {
      if (!secureClient.connected())
        return false;
      delay(1);
      continue;
    }
    if (c == '\n')
    {
      while (used > 0 && (line[used - 1] == '\r' || line[used - 1] == ' '))
        used--;
      line[used] = '\0';
      return true;
    }
    if (used + 1 < lineLen)
      line[used++] = (char)c;
  }
  return false;
}

// Reads the status line and headers. Returns the HTTP status code or -1.
static int readHeaders(long &contentLength, bool &keepAlive)
{
  char line[192];
  if (!readLine(line, sizeof(line)))
    return -1;

  int status = 0;
  const char *firstSpace = strchr(line, ' ');
  if (firstSpace == NULL)
    return -1;
  status = atoi(firstSpace + 1);
  if (status == 0)
    return -1;

  contentLength = -1;
  keepAlive = true;
  while (readLine(line, sizeof(line)))
  {
    if (line[0] == '\0')
      break;
    if (strncasecmp(line, "Content-Length:", 15) == 0)
      contentLength = atol(line + 15);
    else if (strncasecmp(line, "Connection:", 11) == 0)
      keepAlive = strstr(line + 11, "close") == NULL;
  }
  return status;
}

// Open the TLS connection before the first image URL is known, so the initial
// album art does not have to wait for the handshake.
static void warmup()
{
  configure();
  if (!secureClient.connected())
    connectHost("i.scdn.co");
}

// Keep the connection warm between tracks and drop it when playback is idle.
static void loop()
{
  if (!secureClient.connected())
  {
    lastActivityMs = 0;
    return;
  }

  unsigned long now = millis();
  if (lastActivityMs == 0 || now - lastActivityMs > kMaxIdleMs)
  {
    disconnect();
    return;
  }

  if (currentPath[0] == '\0' || now - lastPingMs < kPingIntervalMs)
    return;

  lastPingMs = now;
  if (!sendRequest("HEAD", currentHost, currentPath))
  {
    disconnect();
    return;
  }

  long contentLength = -1;
  bool keepAlive = true;
  int status = readHeaders(contentLength, keepAlive);
  if (status < 200 || status >= 300)
  {
    Serial.printf("album art keepalive: status=%d, closing\n", status);
    disconnect();
  }
  else
  {
    lastActivityMs = millis();
    Serial.println("album art keepalive: ok");
  }
}

// Sends one image request. Streams the body to `out`, or returns it in a
// malloc'd buffer through `ramBuffer`.
static bool request(const char *url, fs::File *out, uint8_t **ramBuffer,
                    unsigned long &connectMs, size_t &downloadedBytes)
{
  char host[64];
  char path[256];
  downloadedBytes = 0;
  connectMs = 0;
  if (ramBuffer != NULL)
    *ramBuffer = NULL;
  if (!parseUrl(url, host, sizeof(host), path, sizeof(path)))
    return false;

  configure();

  if (secureClient.connected() &&
      (strcmp(host, currentHost) != 0 || millis() - lastActivityMs > kMaxIdleMs))
  {
    disconnect();
  }

  for (int attempt = 0; attempt < 2; attempt++)
  {
    if (!secureClient.connected())
    {
      unsigned long start = millis();
      if (!connectHost(host))
        continue;
      connectMs = millis() - start;
    }

    if (!sendRequest("GET", host, path))
    {
      disconnect();
      continue;
    }

    long contentLength = -1;
    bool keepAlive = true;
    int status = readHeaders(contentLength, keepAlive);

    if (status != 200 || contentLength <= 0 || contentLength > 1024 * 1024)
    {
      Serial.printf("album art GET %s: status=%d length=%ld\n", path, status, contentLength);
      disconnect();
      continue;
    }

    uint8_t *ram = NULL;
    if (ramBuffer != NULL)
    {
      ram = (uint8_t *)malloc((size_t)contentLength);
      if (ram == NULL)
      {
        Serial.printf("album art: malloc %ld failed\n", contentLength);
        disconnect();
        return false;
      }
    }

    if (out != NULL)
      out->seek(0, fs::SeekSet);

    unsigned long bodyStart = millis();
    size_t remaining = (size_t)contentLength;
    size_t written = 0;
    uint8_t buffer[1024];
    bool ok = true;
    while (remaining > 0)
    {
      size_t want = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
      uint8_t *target = ram != NULL ? ram + written : buffer;
      int read = secureClient.readBytes(target, want);
      if (read <= 0)
      {
        ok = false;
        break;
      }
      if (ram == NULL && out->write(buffer, read) != (size_t)read)
      {
        ok = false;
        break;
      }
      remaining -= read;
      written += read;
    }

    Serial.printf("album art body: %lu ms, %u bytes\n", millis() - bodyStart, (unsigned)written);

    if (ok && remaining == 0)
    {
      downloadedBytes = written;
      if (ramBuffer != NULL)
        *ramBuffer = ram;
      strncpy(currentHost, host, sizeof(currentHost) - 1);
      currentHost[sizeof(currentHost) - 1] = '\0';
      strncpy(currentPath, path, sizeof(currentPath) - 1);
      currentPath[sizeof(currentPath) - 1] = '\0';
      lastActivityMs = millis();
      if (!keepAlive)
        disconnect();
      return true;
    }

    if (ram != NULL)
      free(ram);
    disconnect();
  }

  return false;
}

// Downloads `url` into `out`. Returns true when the whole body was written.
static bool download(const char *url, fs::File &out, unsigned long &connectMs, size_t &downloadedBytes)
{
  return request(url, &out, NULL, connectMs, downloadedBytes);
}

// Downloads `url` into memory. The caller owns the returned buffer.
static bool downloadToRam(const char *url, uint8_t **buffer, size_t &bytes, unsigned long &connectMs)
{
  return request(url, NULL, buffer, connectMs, bytes);
}

} // namespace AlbumArt
