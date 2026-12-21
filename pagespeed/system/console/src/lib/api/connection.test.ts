// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import {
  ConnectionMonitor,
  NetworkError,
  OptimizerPresenceMonitor,
  isConnectionFailure,
  moduleLeafName,
  partlyConnectedText,
  PARTLY_HOLD_MS,
  optimizerPresence,
  type ConnectionView,
} from "./connection";

describe("isConnectionFailure", () => {
  it("no answer at all is a lost connection, on any path", () => {
    expect(isConnectionFailure("/stats_json", null)).toBe(true);
    expect(isConnectionFailure("/v1/daemon/health", null)).toBe(true);
  });
  it("a gateway error on a module leaf is a lost connection", () => {
    for (const status of [502, 503, 504]) expect(isConnectionFailure("/stats_json", status)).toBe(true);
  });
  it("any other answer means the server is there", () => {
    for (const status of [200, 404, 429, 500, 501]) expect(isConnectionFailure("/stats_json", status)).toBe(false);
  });
  it("the daemon proxy's own 5xx codes are panel states, not a lost connection", () => {
    for (const status of [501, 502, 503, 504]) expect(isConnectionFailure("/v1/daemon/stats", status)).toBe(false);
  });
});

describe("NetworkError", () => {
  it("says the server cannot be reached and is an Error", () => {
    const e = new NetworkError();
    expect(e).toBeInstanceOf(Error);
    expect(e).toBeInstanceOf(NetworkError);
    expect(e.message).toBe("cannot reach the server");
  });
});

describe("ConnectionMonitor", () => {
  it("starts connected", () => {
    expect(new ConnectionMonitor().view).toEqual({ status: "connected", failures: 0, lastAnsweredAt: null, notAnswering: [] });
  });

  it("the first request without an answer flips to reconnecting; an answer flips back", () => {
    const m = new ConnectionMonitor();
    m.record("/stats_json", 200, 1000);
    m.record("/stats_json", null, 2000);
    expect(m.view).toEqual({ status: "reconnecting", failures: 1, lastAnsweredAt: 1000, notAnswering: ["statistics"] });
    m.record("/v1/daemon/health", null, 3000);
    expect(m.view.failures).toBe(2);
    m.record("/stats_json", 500, 4000);
    // The server answered, without the statistics.
    expect(m.view).toEqual({ status: "connected", failures: 0, lastAnsweredAt: 4000, notAnswering: ["statistics"] });
  });

  it("statistics not answering while other reads answer: partly connected, until the statistics answer", () => {
    const m = new ConnectionMonitor();
    const seen: ConnectionView[] = [];
    m.subscribe((v) => seen.push(v));
    m.record("/pagespeed_admin/stats_json", 500, 1000);
    m.record("/pagespeed_admin/config", 200, 1500);
    expect(m.view).toMatchObject({ status: "connected", notAnswering: ["statistics"] });
    expect(seen.at(-1)?.notAnswering).toEqual(["statistics"]);
    expect(partlyConnectedText(m.view.notAnswering)).toBe("Partly connected: statistics not answering");
    // An optimizer leaf and a read made once are not followed.
    m.record("/pagespeed_admin/v1/daemon/stats", 502, 1600, JSON.stringify({ error: "daemon_unreachable" }));
    m.record("/pagespeed_admin/config", null, 1700);
    expect(m.view.notAnswering).toEqual(["statistics"]);
    m.record("/pagespeed_admin/stats_json?x=1", 200, 2000);
    expect(m.view).toMatchObject({ status: "connected", notAnswering: [] });
    expect(moduleLeafName("/pagespeed_admin/message_history")).toBeNull();
  });

  it("statistics without an answer (or a gateway's 502-504) while other reads answer: holds partly connected, no flip-flop", () => {
    for (const status of [null, 502, 503, 504]) {
      const m = new ConnectionMonitor();
      const seen: ConnectionView[] = [];
      m.subscribe((v) => seen.push(v));
      m.record("/pagespeed_admin/stats_json", status, 1000);
      // The first miss cannot tell a server that is down: it flips.
      expect(m.view.status).toBe("reconnecting");
      m.record("/pagespeed_admin/config", 200, 1500);
      expect(m.view).toMatchObject({ status: "connected", notAnswering: ["statistics"] });
      const changes = seen.length;
      // Later polls: the statistics miss again, another read answers between them.
      for (let t = 2000; t < 8000; t += 1000) {
        m.record("/pagespeed_admin/stats_json", status, t);
        expect(m.view, String(status)).toMatchObject({ status: "connected", failures: 0, notAnswering: ["statistics"] });
        m.record("/pagespeed_admin/message_history", 200, t + 500);
      }
      // Nothing changed that a listener (the announced status) would hear.
      expect(seen.length).toBe(changes);
      // A retry right after a miss, nothing between them: still partly.
      m.record("/pagespeed_admin/stats_json", status, 7_600);
      expect(m.view.status, String(status)).toBe("connected");
      // The server goes down: once nothing else has answered for the hold, a miss is not connected.
      m.record("/pagespeed_admin/stats_json", status, 7_500 + PARTLY_HOLD_MS + 1);
      expect(m.view.status).toBe("reconnecting");
    }
  });

  it("a daemon proxy 502 leaves a connected console connected", () => {
    const m = new ConnectionMonitor();
    m.record("/v1/daemon/stats", 502, 1000);
    expect(m.view.status).toBe("connected");
  });

  it("a daemon-leaf 5xx naming the proxy's own reason code answers as the proxy", () => {
    const m = new ConnectionMonitor();
    m.record("/v1/daemon/health", null, 500); // start reconnecting
    m.record("/v1/daemon/stats", 502, 2000, JSON.stringify({ error: "daemon_unreachable" }));
    expect(m.view).toEqual({ status: "connected", failures: 0, lastAnsweredAt: 2000, notAnswering: [] });
  });

  it("the logs leaf's over-cap answer is the proxy's own reason code too", () => {
    const m = new ConnectionMonitor();
    m.record("/v1/daemon/health", null, 500); // start reconnecting
    m.record("/v1/daemon/logs", 502, 2000, JSON.stringify({ error: "response_too_large" }));
    expect(m.view).toEqual({ status: "connected", failures: 0, lastAnsweredAt: 2000, notAnswering: [] });
  });

  it("a daemon-leaf 5xx with no reason code (a gateway fronting the whole server) is neutral", () => {
    const m = new ConnectionMonitor();
    m.record("/stats_json", null, 1000); // reconnecting, failures: 1
    const before = m.view;
    m.record("/v1/daemon/stats", 504, 2000, JSON.stringify({ error: "gateway timeout" }));
    expect(m.view).toEqual(before);
    m.record("/v1/daemon/health", 502, 3000); // no body at all
    expect(m.view).toEqual(before);
  });

  it("a daemon-leaf 5xx that is neutral notifies no listener", () => {
    const m = new ConnectionMonitor();
    const seen: ConnectionView[] = [];
    m.subscribe((v) => seen.push(v));
    m.record("/v1/daemon/stats", 503, 1000, JSON.stringify({ error: "not the proxy" }));
    expect(seen).toHaveLength(1); // only the subscribe-time callback
  });

  it("listeners get the current view at once, then only status or failure changes", () => {
    const m = new ConnectionMonitor();
    const seen: ConnectionView[] = [];
    const off = m.subscribe((v) => seen.push(v));
    expect(seen).toHaveLength(1);
    m.record("/stats_json", 200, 1000);
    m.record("/stats_json", 200, 2000);
    expect(seen).toHaveLength(1);
    m.record("/stats_json", null, 3000);
    expect(seen).toHaveLength(2);
    expect(seen[1].status).toBe("reconnecting");
    off();
    m.record("/stats_json", 200, 4000);
    expect(seen).toHaveLength(2);
  });

  it("reset() returns to the initial view", () => {
    const m = new ConnectionMonitor();
    m.record("/stats_json", null, 1000);
    m.reset();
    expect(m.view).toEqual({ status: "connected", failures: 0, lastAnsweredAt: null, notAnswering: [] });
  });

  it("next() settles at the next request that counts, answered or not", async () => {
    const m = new ConnectionMonitor();
    let settled = 0;
    void m.next().then(() => settled++);
    // A gateway 5xx on an optimizer leaf counts for nothing.
    m.record("/v1/daemon/health", 504, 1000, "<html>gateway</html>");
    await Promise.resolve();
    expect(settled).toBe(0);
    m.record("/stats_json", null, 2000);
    await Promise.resolve();
    expect(settled).toBe(1);
  });
});

describe("OptimizerPresenceMonitor", () => {
  const NOT_CONFIGURED = JSON.stringify({ error: "daemon_not_configured" });

  it("is unknown until a daemon leaf answers, then follows the answers", () => {
    const m = new OptimizerPresenceMonitor();
    const seen: string[] = [];
    m.subscribe((p) => seen.push(p));
    m.record("/stats_json", 200);
    m.record("/v1/daemon/health", null);
    expect(seen).toEqual(["unknown"]);
    m.record("/v1/daemon/health", 503, NOT_CONFIGURED);
    m.record("/v1/daemon/stats", 503, NOT_CONFIGURED);
    expect(seen).toEqual(["unknown", "none"]);
    m.record("/v1/daemon/health", 200, "{}");
    expect(seen).toEqual(["unknown", "none", "present"]);
  });

  it("an optimizer configured later un-mutes on the next read, even one that does not answer", () => {
    const m = new OptimizerPresenceMonitor();
    const seen: string[] = [];
    m.subscribe((p) => seen.push(p));
    m.record("/v1/daemon/health", 503, NOT_CONFIGURED);
    m.record("/v1/daemon/logs", 502, JSON.stringify({ error: "daemon_unreachable" }));
    expect(seen).toEqual(["unknown", "none", "present"]);
  });

  it("a 503 without the proxy's code, or a 404 for one entry, says nothing", () => {
    const m = new OptimizerPresenceMonitor();
    const seen: string[] = [];
    m.subscribe((p) => seen.push(p));
    m.record("/v1/daemon/health", 503, "<html>gateway</html>");
    m.record("/v1/daemon/cache/alternates?url=x", 404, "{}");
    expect(seen).toEqual(["unknown"]);
  });

  it("the connection monitor feeds the shared one", () => {
    optimizerPresence.reset();
    const seen: string[] = [];
    const off = optimizerPresence.subscribe((p) => seen.push(p));
    new ConnectionMonitor().record("/v1/daemon/health", 503, 0, NOT_CONFIGURED);
    off();
    optimizerPresence.reset();
    expect(seen).toEqual(["unknown", "none"]);
  });
});
