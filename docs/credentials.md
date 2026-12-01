# Credential broker

Dunlin C keeps privileged authentication outside model messages, tool arguments,
session checkpoints and event streams. `dunlin_credential_broker_v1` receives an exact
purpose and executable/argv binding, then invokes the platform's trusted credential
UI and privileged executor. The ABI has no password or token field and cannot return
one to the Agent.

Policies are `each-time`, `cache` with an explicit 1–86400 second duration, and
`manual`. Each-time mode asks the platform for every operation and revokes the
platform authorization after execution. Cache mode delegates secret storage and
expiry to the operating system broker. Manual mode performs no authorization or
execution; a shell or UI may show the exact command for the user to run separately.

The portable API does not edit sudoers, install a privileged helper, emulate UAC, or
pipe a password through stdin, argv, environment variables or logs. A POSIX adapter
should use a system-owned TTY/askpass or authorization service and execute the bound
command without returning credential material. A Windows adapter should use UAC or
Credential UI. Passwordless policy installation is an explicit system-administration
action with a narrow command allowlist and its own rollback; it is not implied by
full-access Agent mode.
