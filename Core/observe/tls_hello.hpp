#pragma once
// The hello that opens a TLS connection (ClientHello), read from the bytes a client writes before any
// encryption: the server name it asks for (SNI) and the protocols it offers (ALPN). It is how an
// encrypted connection is named when its plaintext can't be read: by any library or runtime (Go,
// Node, Java, a browser), since the hello itself is never encrypted (TLS 1.2 and 1.3; Encrypted
// Client Hello, still rare, would hide the name, and is reported as no name).

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace optum_observe {

struct ClientHello {
  std::string server_name;         // empty: none given (a connection by address)
  std::vector<std::string> alpn;   // "h2", "http/1.1"...
};

enum class HelloRead { not_tls, need_more, ok };

// Reads a ClientHello from the start of a connection's written bytes.
inline HelloRead read_client_hello(std::string_view b, ClientHello& out) {
  auto u8 = [&](size_t i) { return static_cast<uint8_t>(b[i]); };
  auto u16 = [&](size_t i) { return static_cast<size_t>(u8(i) << 8 | u8(i + 1)); };
  if (b.size() < 6) return b.empty() || u8(0) == 0x16 ? HelloRead::need_more : HelloRead::not_tls;
  if (u8(0) != 0x16 || u8(1) != 0x03 || u8(5) != 0x01) return HelloRead::not_tls;  // handshake record, ClientHello
  const size_t record = u16(3);
  if (b.size() < 5 + record) return HelloRead::need_more;  // one record; a hello split over several is rare
  const std::string_view h = b.substr(5, record);
  auto hu8 = [&](size_t i) { return static_cast<uint8_t>(h[i]); };
  auto hu16 = [&](size_t i) { return static_cast<size_t>(hu8(i) << 8 | hu8(i + 1)); };
  size_t p = 4 + 2 + 32;  // type and length, version, random
  if (p + 1 > h.size()) return HelloRead::not_tls;
  p += 1 + hu8(p);  // session id
  if (p + 2 > h.size()) return HelloRead::not_tls;
  p += 2 + hu16(p);  // cipher suites
  if (p + 1 > h.size()) return HelloRead::not_tls;
  p += 1 + hu8(p);  // compression methods
  if (p + 2 > h.size()) return HelloRead::ok;  // no extensions: no name
  const size_t end = std::min(h.size(), p + 2 + hu16(p));
  p += 2;
  while (p + 4 <= end) {
    const size_t type = hu16(p), len = hu16(p + 2);
    const size_t d = p + 4;
    if (d + len > end) break;
    if (type == 0 && len >= 5) {  // server_name: a list; the first host name
      const size_t name_len = hu16(d + 3);
      if (hu8(d + 2) == 0 && d + 5 + name_len <= d + len) out.server_name = std::string(h.substr(d + 5, name_len));
    } else if (type == 16 && len >= 2) {  // ALPN
      for (size_t q = d + 2; q < d + len;) {
        const size_t n = hu8(q);
        if (q + 1 + n > d + len) break;
        out.alpn.emplace_back(h.substr(q + 1, n));
        q += 1 + n;
      }
    }
    p = d + len;
  }
  return HelloRead::ok;
}

}  // namespace optum_observe
