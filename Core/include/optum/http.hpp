#pragma once
#include <string>
#include <string_view>

namespace optum {

// Turns a URL (or a URL template with "{}" for unknown parts) into an external node id:
// "https://API.Example.com:443/v1/deals/{}?x=1" -> "http:api.example.com/v1/deals/{}".
// The scheme, default ports, query and fragment are dropped; the host is lower-cased; a trailing
// slash is removed. Returns "" if there's no scheme or the host itself is unknown.
std::string http_node_id(std::string_view url);

class Graph;
// Calls to a named host ("http:localhost:5000/api/orders") joined to the app's own route with the
// same path ("http:/api/orders", declared by a route decorator): the call's endpoint triggers the
// route's handlers too, inferred (the host isn't known statically). Returns the edges added.
std::size_t join_routes(Graph& g);

}  // namespace optum
