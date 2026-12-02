# graphql_json: Optum's own client for a GraphQL API (in-house). Copied into generated services.
import requests


class GraphQLRefused(Exception):
    """The server refused the operation inside an HTTP 200 (GraphQL's "errors")."""


def graphql_json(url, body, auth=None, headers=None):
    """One operation ({"query", "variables"[, "operationName"]}); the whole answer ({"data": ...}), or
    GraphQLRefused when it holds errors: a refusal comes back as HTTP 200, so the status alone would
    take it for success."""
    r = requests.post(url, auth=auth, json=body, headers=headers, timeout=60)
    r.raise_for_status()
    answer = r.json() if r.content else {}
    if isinstance(answer, dict) and answer.get("errors"):
        raise GraphQLRefused("; ".join(str(e.get("message", e)) for e in answer["errors"]))
    return answer
