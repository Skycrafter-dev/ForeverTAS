# Self-contained local workerd fixture. No external fetch binding; all state
# and rate-limit buckets disappear when this process exits.
using W = import "/workerd/workerd.capnp";
const fixture :W.Config = (
  services = [
    (name = "relay", worker = (
      compatibilityDate = "2025-09-01", globalOutbound = "blocked",
      modules = [(name = "relay.mjs", esModule = embed "relay.mjs")],
      durableObjectStorage = (inMemory = void),
      durableObjectNamespaces = [
        (className = "Room", uniqueKey = "fixture-room", enableSql = true),
        (className = "Group", uniqueKey = "fixture-group", enableSql = true),
        (className = "Shard", uniqueKey = "fixture-shard", enableSql = true),
        (className = "Together", uniqueKey = "fixture-together", enableSql = true)],
      bindings = [
        (name = "ROOMS", durableObjectNamespace = "Room"),
        (name = "GROUPS", durableObjectNamespace = "Group"),
        (name = "SHARDS", durableObjectNamespace = "Shard"),
        (name = "TOGETHER", durableObjectNamespace = "Together"),
        (name = "LIMIT_NEW", wrapped = (
          moduleName = "cloudflare-internal:ratelimit:module", innerBindings = [
            (name = "namespaceId", text = "LIMIT_NEW"), (name = "limit", json = "20"), (name = "period", json = "60")])),
        (name = "LIMIT_CONNECT", wrapped = (
          moduleName = "cloudflare-internal:ratelimit:module", innerBindings = [
            (name = "namespaceId", text = "LIMIT_CONNECT"), (name = "limit", json = "600"), (name = "period", json = "60")]))
      ])),
    (name = "blocked", worker = (compatibilityDate = "2025-09-01", modules = [
      (name = "blocked.mjs", esModule = "export default {fetch(){return new Response('No outbound network',{status:403})}}")]))
  ],
  extensions = [(modules = [(name = "cloudflare-internal:ratelimit:module", internal = true,
                             esModule = embed "ratelimit.mjs")])],
  sockets = [(name = "broker", address = "127.0.0.1:0", http = (), service = "relay")]
);
