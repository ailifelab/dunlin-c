// Run the pinned original retry executor at its agent/request-error boundary.
// The host injects the failed model attempts and implements the projection contract.
import { readFileSync } from "node:fs";
import { pathToFileURL } from "node:url";
import assert from "node:assert/strict";

const [, , source, inputs] = process.argv;
const { apply } = await import(pathToFileURL(source));
const cases = readFileSync(inputs, "utf8").trim().split("\n").map((line) => JSON.parse(line));
const policy = Object.freeze({
  mode: "normal", maxRetries: 5, initialDelayMs: 500, maxDelayMs: 10000, jitterRatio: 0.1,
  retryableCodes: ["EMPTY_RESPONSE", "RATE_LIMIT", "SERVER", "TIMEOUT", "TRANSPORT"],
});

for (const fixture of cases) {
  let projection, handler, teardown;
  const context = {
    sessionProjections: {
      register(value) { projection = value; },
      stateOf(session, key) { assert.equal(key, "llmRetry"); return session.projection; },
    },
    on(name, callback) {
      assert.equal(name, "agent/request-error");
      handler = callback;
      return () => {};
    },
    effect(factory) { teardown = factory(); },
  };
  apply(context, {}, { random: () => 0.5 });
  const cancelled = new AbortController();
  const scheduled = [];
  const started = [];
  const waits = [];
  const session = {
    projection: projection.init(),
    append(type, data) {
      this.projection = projection.apply(this.projection, { type, data });
      if (type === "llm/retry") {
        scheduled.push(data.retry);
        waits.push(data.delayMs);
        if (fixture.cancel) setTimeout(() => cancelled.abort(), 120);
      } else {
        assert.equal(type, "llm/retry-started");
        started.push(data.retry);
      }
    },
  };
  let attempts = 0;
  let accepted = false;
  try {
    for (;;) {
      attempts++;
      if (attempts === fixture.success_at) { accepted = true; break; }
      assert(attempts <= 8, "retry failed to terminate");
      const failure = { code: fixture.code, message: "fixture provider response" };
      if (fixture.retry_after_ms !== undefined) failure.providerRetryAfterMs = fixture.retry_after_ms;
      const decision = await handler({
        agent: { session }, turn: 1, step: 1, provider: "fixture", failure,
        retryPolicy: fixture.policy ? { ...policy, ...fixture.policy } : policy,
        signal: cancelled.signal,
      }, async () => undefined);
      if (decision?.kind !== "retry") break;
    }
  } finally {
    await teardown();
  }
  const comparedWaits = fixture.code === "EMPTY_RESPONSE" ? waits.map((ms) => {
    assert(ms >= 450 && ms <= 550);
    return "initial-window";
  }) : waits;
  console.log(JSON.stringify({ id: fixture.id, accepted, attempts, scheduled, started, waits: comparedWaits }));
}
