#pragma once

#include <cstddef>
#include <cstdint>

// A file of the web UI, packed into the firmware at build time from www/ by tools/pack_www.py.
struct WebAsset {
  const char* path; // URL path, e.g. "/index.html"
  const char* contentType; // Content-Type header value
  const uint8_t* data;
  size_t size;
  const char* etag; // quoted, ready for the ETag header
  bool isGzipped; // data is gzip-compressed: send with Content-Encoding: gzip
};

// Defined in the generated WebAssets.cpp, sorted by path.
extern const WebAsset kWebAssets[];
extern const size_t kWebAssetCount;
