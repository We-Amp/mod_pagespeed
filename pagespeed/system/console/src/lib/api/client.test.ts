// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { readFileSync } from "node:fs";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { AdminApiClient, ApiError, REQUEST_TIMEOUT_MS, recordedAnswers } from "./client";
import { NetworkError, connection } from "./connection";
import type { StatsResponse } from "./types";
import { reportedServerType, resetDialectForTesting } from "$lib/utils/dialect";

function json(status: number, body: unknown): Response {
  return new Response(JSON.stringify(body), { status, headers: { "Content-Type": "application/json" } });
}

let fetchMock: ReturnType<typeof vi.fn>;

beforeEach(() => {
  fetchMock = vi.fn();
  vi.stubGlobal("fetch", fetchMock);
  connection.reset();
});
afterEach(() => {
  vi.unstubAllGlobals();
});

describe("AdminApiClient", () => {
  it("never takes the web server from a Server header: a proxy in front writes its own", async () => {
    resetDialectForTesting();
    const answer = (status: number, server: string) =>
      new Response("{}", { status, headers: { "Content-Type": "application/json", Server: server } });
    fetchMock.mockResolvedValueOnce(answer(200, "nginx/1.26.2"));
    await new AdminApiClient("/a").getStats();
    fetchMock.mockResolvedValueOnce(answer(500, "Apache"));
    await expect(new AdminApiClient("/b").getStats()).rejects.toBeInstanceOf(ApiError);
    expect(reportedServerType()).toBeNull();
  });

  it("adds the timed counters of a per-host answer to its variables, for a reader of the recorded answer too", async () => {
    const fixture = JSON.parse(readFileSync(new URL("../../../test-fixtures/rig/stats_json.vhost-a.json", import.meta.url), "utf8")) as StatsResponse;
    expect(fixture.variables).not.toHaveProperty("num_rewrites_executed");
    const answer = { ...fixture, timed_variables: { ...fixture.timed_variables, image_rewrites_dropped_due_to_load: 6, page_load_count: 99 } };
    fetchMock.mockResolvedValueOnce(json(200, answer));
    const api = new AdminApiClient("/timed");
    const stats = await api.getStats();
    expect(stats.variables.image_rewrites_dropped_due_to_load).toBe(6);
    expect(Object.keys(stats.variables)).toEqual(expect.arrayContaining(Object.keys(fixture.timed_variables ?? {})));
    // A counter that is in both keeps its value from `variables`.
    expect(stats.variables.page_load_count).toBe(fixture.variables.page_load_count);
    expect(api.recentReply<StatsResponse>("/stats_json", 60_000)).toEqual({ data: stats });

    // An answer without them, or without variables, passes through.
    fetchMock.mockResolvedValueOnce(json(200, { variables: { a: 1 } }));
    expect(await api.getStats()).toEqual({ variables: { a: 1 } });
    fetchMock.mockResolvedValueOnce(json(200, { timed_variables: { a: 1 } }));
    expect(await api.getStats()).toEqual({ timed_variables: { a: 1 } });
  });

  it("the purge set: asked by its name, and by the old name of a module that does not know it", async () => {
    const set = "Global@Thu, 03 Dec 2026 10:00:00 GMT\nhttps://a.test/x.css@Thu, 03 Dec 2026 11:00:00 GMT\n";
    fetchMock.mockResolvedValueOnce(json(200, { purge_set: set }));
    const current = await new AdminApiClient("/pagespeed_admin").getPurgeSet();
    expect(current.global_invalidation_timestamp_ms).toBe(Date.parse("Thu, 03 Dec 2026 10:00:00 GMT"));
    expect(fetchMock).toHaveBeenCalledTimes(1);
    expect(String(fetchMock.mock.calls[0][0])).toMatch(/\/cache\?purge_set$/);

    // An older module answers purge_set with its cache listing, which has no purge set.
    fetchMock.mockReset();
    fetchMock.mockResolvedValueOnce(json(200, { caches: [], purge_enabled: true }));
    fetchMock.mockResolvedValueOnce(json(200, { purge_set: set }));
    const older = await new AdminApiClient("/pagespeed_admin").getPurgeSet();
    expect(String(fetchMock.mock.calls[1][0])).toMatch(/\/cache\?new_set=$/);
    expect(older.global_invalidation_timestamp_ms).toBe(Date.parse("Thu, 03 Dec 2026 10:00:00 GMT"));
    expect(older.purged?.map((u) => u.url)).toEqual(["https://a.test/x.css"]);
  });

  it("exposes its base path without a trailing slash", () => {
    expect(new AdminApiClient("/pagespeed_admin/").basePath).toBe("/pagespeed_admin");
  });

  it("concurrent identical GETs share one request, across client instances", async () => {
    let answer!: (r: Response) => void;
    fetchMock.mockReturnValueOnce(new Promise<Response>((r) => (answer = r)));
    const p1 = new AdminApiClient("/pagespeed_admin").daemonStats();
    const p2 = new AdminApiClient("/pagespeed_admin/").daemonStats();
    answer(json(200, { cache: { entries: 1 } }));
    const [a, b] = await Promise.all([p1, p2]);
    expect(a).toEqual({ cache: { entries: 1 } });
    expect(b).toBe(a);
    expect(fetchMock).toHaveBeenCalledTimes(1);
  });

  it("a settled GET is not reused: the next call asks again", async () => {
    fetchMock.mockImplementation(async () => json(200, { variables: {} }));
    const api = new AdminApiClient("");
    await api.getStats();
    await api.getStats();
    expect(fetchMock).toHaveBeenCalledTimes(2);
  });

  it("different URLs are different requests", async () => {
    fetchMock.mockImplementation(async () => json(200, {}));
    const api = new AdminApiClient("");
    await Promise.all([api.daemonHealth(), api.daemonStats(), api.getMessages(3), api.getMessages(4)]);
    expect(fetchMock).toHaveBeenCalledTimes(4);
  });

  it("daemonLogs asks for a full page, with the cursor when it has one", async () => {
    fetchMock.mockImplementation(async () => json(200, { entries: [] }));
    const api = new AdminApiClient("/pagespeed_global_admin");
    await api.daemonLogs();
    await api.daemonLogs(42);
    expect(fetchMock.mock.calls.map((c) => String(c[0]))).toEqual([
      "/pagespeed_global_admin/v1/daemon/logs?limit=500",
      "/pagespeed_global_admin/v1/daemon/logs?since=42&limit=500",
    ]);
  });

  it("a shared GET that fails rejects every caller", async () => {
    fetchMock.mockResolvedValueOnce(json(502, { error: "daemon_unreachable" }));
    const api = new AdminApiClient("");
    const results = await Promise.allSettled([api.daemonHealth(), api.daemonHealth()]);
    expect(results.map((r) => r.status)).toEqual(["rejected", "rejected"]);
    expect((results[0] as PromiseRejectedResult).reason).toBeInstanceOf(ApiError);
    expect(fetchMock).toHaveBeenCalledTimes(1);
  });

  it("re-arms the HTML cache breaker with a POST naming the generation and trip time", async () => {
    fetchMock.mockImplementation(async () => json(200, { success: true, outcome: "rearmed" }));
    const api = new AdminApiClient("/pagespeed_admin");
    const answer = await api.rearmHtmlCacheBreaker("18446744073709551615", 1790000000);
    expect(answer.outcome).toBe("rearmed");
    const [url, init] = fetchMock.mock.calls[0] as [string, RequestInit];
    expect(url).toBe("/pagespeed_admin/html_cache_breaker?rearm=18446744073709551615%3A1790000000");
    expect(init.method).toBe("POST");
    expect((init.headers as Record<string, string>)["X-Requested-With"]).toBe("XMLHttpRequest");
  });

  it("POSTs are never shared", async () => {
    fetchMock.mockImplementation(async () => json(200, { success: true }));
    const api = new AdminApiClient("");
    await Promise.all([api.purgeUrl("https://www.example.test/a.css"), api.purgeUrl("https://www.example.test/a.css")]);
    expect(fetchMock).toHaveBeenCalledTimes(2);
  });

  it("a network failure becomes NetworkError and marks the connection lost", async () => {
    fetchMock.mockRejectedValueOnce(new TypeError("Failed to fetch"));
    await expect(new AdminApiClient("").getStats()).rejects.toBeInstanceOf(NetworkError);
    expect(connection.view.status).toBe("reconnecting");
  });

  it("any HTTP answer marks the connection live, even an error status", async () => {
    fetchMock.mockRejectedValueOnce(new TypeError("Failed to fetch"));
    fetchMock.mockResolvedValueOnce(json(500, { error: "statistics unavailable" }));
    const api = new AdminApiClient("");
    await expect(api.getStats()).rejects.toBeInstanceOf(NetworkError);
    await expect(api.getStats()).rejects.toThrow("statistics unavailable");
    expect(connection.view.status).toBe("connected");
  });

  it("a gateway error on a module leaf marks the connection lost", async () => {
    fetchMock.mockResolvedValueOnce(new Response("<html>Bad Gateway</html>", { status: 504 }));
    await expect(new AdminApiClient("").getStats()).rejects.toBeInstanceOf(ApiError);
    expect(connection.view.status).toBe("reconnecting");
  });

  it("a request that never answers is aborted after the timeout and reported as no answer", async () => {
    vi.useFakeTimers();
    try {
      fetchMock.mockImplementation(
        (_url: string, init?: RequestInit) =>
          new Promise<Response>((_resolve, reject) => {
            init?.signal?.addEventListener("abort", () => reject(new DOMException("aborted", "AbortError")));
          }),
      );
      const pending = new AdminApiClient("").getStats();
      const outcome = expect(pending).rejects.toBeInstanceOf(NetworkError);
      await vi.advanceTimersByTimeAsync(REQUEST_TIMEOUT_MS - 1);
      expect(connection.view.status).toBe("connected");
      await vi.advanceTimersByTimeAsync(1);
      await outcome;
      expect(connection.view.status).toBe("reconnecting");
    } finally {
      vi.useRealTimers();
    }
  });

  it("headers that arrive but a body that stalls is also aborted after the timeout", async () => {
    vi.useFakeTimers();
    try {
      let errorBody!: (err: unknown) => void;
      fetchMock.mockImplementation((_url: string, init?: RequestInit) => {
        const body = new ReadableStream<Uint8Array>({
          start(controller) {
            errorBody = (err) => controller.error(err);
          },
        });
        init?.signal?.addEventListener("abort", () => errorBody(new DOMException("aborted", "AbortError")));
        return Promise.resolve(new Response(body, { status: 200 }));
      });
      const pending = new AdminApiClient("").getStats();
      const outcome = expect(pending).rejects.toBeInstanceOf(NetworkError);
      await vi.advanceTimersByTimeAsync(REQUEST_TIMEOUT_MS - 1);
      expect(connection.view.status).toBe("connected");
      await vi.advanceTimersByTimeAsync(1);
      await outcome;
      expect(connection.view.status).toBe("reconnecting");
    } finally {
      vi.useRealTimers();
    }
  });

  it("asks for the grouped message log with a window", async () => {
    fetchMock.mockResolvedValueOnce(json(200, { groups: [] }));
    await new AdminApiClient("/pagespeed_admin").getMessageGroups(900);
    expect(String(fetchMock.mock.calls[0][0])).toBe("/pagespeed_admin/message_history?grouped=1&window_s=900");
  });
});

describe("daemonCacheUrls", () => {
  it("asks for one host's URLs through the hostname parameter, encoded", async () => {
    fetchMock.mockImplementation(() => Promise.resolve(json(200, { urls: [] })));
    const api = new AdminApiClient("/pagespeed_global_admin");
    await api.daemonCacheUrls(50, 50, "www.example.test");
    expect(fetchMock.mock.calls[0][0]).toBe(
      "/pagespeed_global_admin/v1/daemon/cache/urls?offset=50&limit=50&hostname=www.example.test",
    );
    await api.daemonCacheUrls(0, 50);
    expect(fetchMock.mock.calls[1][0]).toBe("/pagespeed_global_admin/v1/daemon/cache/urls?limit=50");
  });
});

describe("the answers kept for reuse", () => {
  it("stay bounded however many URLs that differ in a query value are read", async () => {
    fetchMock.mockImplementation(() => Promise.resolve(json(200, { variables: {}, messages: [] })));
    const api = new AdminApiClient("/bounded_admin");
    const before = recordedAnswers();
    for (let i = 0; i < 200; i++) {
      await api.getGraphs({ start: i, end: i + 60_000 });
      await api.getMessages(i);
      await api.getStats();
    }
    // One slot for the latest history answer and one for /stats_json, on this admin path.
    expect(recordedAnswers() - before).toBeLessThanOrEqual(2);
    expect(api.recentReply("/stats_json", 60_000)).toBeDefined();
    expect(api.recentReply("/message_history?since=5", 60_000)).toBeUndefined();
    expect(api.latestHistoryAnswer()).toBeDefined();
  });
});
