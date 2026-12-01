# DeepSeek account protocol provenance

Adapted from DeepSeek Harness, MIT, copyright DeepSeek, fixed commit
`1f81c047fc48fa190a683e469daa699857e9afe8` (`dsh-v0.2.1-rc.3`).

Sources: `packages/credentials/deepseek-account-platform/src/{index,protocol}.ts`,
`packages/credentials/deepseek-account/src/index.ts`, and
`packages/llm/llm-deepseek-account/src/index.ts`.
Reference copies, source hashes and protocol review are retained in
`reports/release-closure-20261114/deepseek-reference/`.

The C adaptation preserves PKCE S256, state and duplicate callback validation,
fixed platform/inference origins, explicit local cancellation, persistence-before-
success, account-only request headers, compare-before-removal and local-first
sign-out. Native system credential stores replace the upstream local grant file.
This adds no browser-cookie scraping, password capture or JS model loop.

Account balances, top-up webviews, bonus notifications, and the complete dynamic
Messages capability surface are not copied as account-login requirements.
Actual service admission and model compatibility must be verified independently.

Native hosts may request a static local HTTP completion page after durable vault
commit. Ubuntu uses this instead of redirecting into the official DSH desktop
app launcher. The default remains the validated official completion redirect;
callback, origin, state and PKCE validation remain unchanged.
