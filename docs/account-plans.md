# Desktop account connections

Account connections belong to the shared native C service in
`modules/plan_account/`, with Keychain / Secret Service adapters in the native
clients. Tokens are stored by the selected local identity, outside configuration
exports and evidence. A new authorization does not replace a working connection
until its identity and token response have been validated.

## DeepSeek / DSH

The fixed DSH baseline is `1f81c047fc48fa190a683e469daa699857e9afe8`.
Its DeepSeek account adapter uses the DeepSeek origin, Messages-compatible
`https://api.deepseek.com/anthropic` and `x-dsh-auth-token`. The account model
catalog uses `https://api.deepseek.com/models`. The `/anthropic` path describes
the request format; the service remains DeepSeek. UI labels must say DeepSeek /
DSH explicitly. This account route is distinct from API-key authentication.

## Kimi Code

The native implementation follows the device authorization and refresh flow in
MoonshotAI/kimi-code commit `f082f04a093a3e71a2263c5461d52507dc31f83a`,
especially `packages/oauth/src/oauth.ts`. It uses the published public device
client, `auth.kimi.com`, and the Kimi Code endpoint
`https://api.kimi.com/coding/v1`. The user completes authorization in Kimi's
official browser page. Eligibility and available Code allowance depend on the
actual account membership; a Kimi account alone does not prove access.

## ChatGPT / Codex plans

The native implementation follows OpenAI's official direct Sign in with ChatGPT
flow for local and open-source applications:

- [Registration and sign-in](https://developers.openai.com/siwc/token-sharing-open-source/sign-in)
- [Models and inference](https://developers.openai.com/siwc/token-sharing-open-source/models-and-inference)

Initial registration uses `dynamic_agent_client` and Dunlin's own application
name and stable host identifier. The issued client ID is retained before code
exchange. Each attempt uses a new loopback listener, state, nonce and PKCE
verifier. OIDC signatures, issuer, audience, expiry and nonce are validated.
`chatgpt.tokens.use.direct` permission is required for plan inference. Model
choices come from the signed-in account's public model catalog. Requests use the
public Responses endpoint with `store:false`, `stream:true`; only a completed
terminal event establishes successful inference.

For provenance, the inspected OpenAI development-kit revision was
`0a36fefeb913055c8c7a1a29b63d82b96b2e841a`. This is an independent native C
implementation of the documented flow. Dunlin does not import another client's
credential files.

## Failure, cancellation and validation limits

Expired access tokens are refreshed under an identity-specific process lock.
Credential references survive refresh and change on a new sign-in. Cancellation
preserves the prior connection. Invalid authorization, missing plan permission,
quota failure and unavailable model catalogs must surface an error; these routes
never switch to API-key billing automatically. Local logout removes the local
credential; remote revocation remains available on the provider's account page.

Controlled OAuth / signed-token fixtures establish protocol and failure behavior.
They do not establish real membership eligibility, live model compatibility or
actual quota consumption. Those require user-controlled official sign-in and a
successful real inference result. See the current validation ledger for evidence.

## Device polling recovery

Kimi device authorization keeps the same challenge while the transport is
unavailable or HTTP408/429/5xx has no OAuth error code. Polling backs off from the
current interval and remains bounded by the provider's actual expiry. A
`slow_down` response adds five seconds; crossing sixty seconds is not expiry.
Other OAuth error codes stop polling. See
[RFC8628 section3.5](https://www.rfc-editor.org/rfc/rfc8628.html#section-3.5).
Cancellation observed before credential commit stops retries and rejects late
HTTP results; successful token persistence is the commit point. This policy does
not retry OpenAI's one-shot code exchange, model inference or tools.

Native state may include `pollHTTPStatus` and an allowlisted `pollError` from the
last device poll. These are diagnostics, not authorization; HTTP200 alone is not
success. Remote descriptions/bodies, device codes and credentials are excluded.
Linux records terminal diagnostics using only these fields and a fixed provider
label; it keeps retry feedback in the account window rather than asking for a
new login after one failed poll.

A known vault-load failure pauses Kimi token redemption at the current interval
and displays the storage error ahead of network retry feedback. Unlocking the
vault resumes the same unexpired grant. Availability can change after this
preflight: a subsequent token validation or vault-write failure remains terminal.

The optional account component depends on POSIX files/locks/loopback sockets and
clock, json-c, the strict Compact JSON helper, content hashing, model capability
mapping, libcurl and OpenSSL. Native vault/browser/window services are injected by
hosts. The independent C++ host compiles the unchanged component sources, injects
vault/HTTP and redirects only the account translation unit's OS clock boundary
for deterministic tests. This does not establish an embedded/Windows port or a
public runtime clock-injection API. macOS pinned curl additionally links the
platform trust frameworks; no Dunlin app or native vault is linked into that
independent host.
