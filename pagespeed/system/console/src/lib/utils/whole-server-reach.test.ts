// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { openHref, probeReach, REACH_PROBE_INIT, reachFromAnswer, reachProbeUrl } from "./whole-server-reach";

const answer = (status: number, challenged = false) => ({ status, challenged });
const headers = (names: string[]) => ({ has: (n: string) => names.map((x) => x.toLowerCase()).includes(n.toLowerCase()) });

describe("reachFromAnswer", () => {
  it("a 403 closes; a success opens", () => {
    expect(reachFromAnswer(answer(403))).toBe("closed");
    expect(reachFromAnswer(answer(200))).toBe("open");
  });
  it("a 401 closes only without a password challenge", () => {
    expect(reachFromAnswer(answer(401))).toBe("closed");
    expect(reachFromAnswer(answer(401, true))).toBe("unknown");
  });
  it("an unfollowed redirect (status 0), a 404, a 500 or no answer keep the links", () => {
    expect(reachFromAnswer(answer(0))).toBe("unknown");
    expect(reachFromAnswer(answer(404))).toBe("unknown");
    expect(reachFromAnswer(answer(500))).toBe("unknown");
    expect(reachFromAnswer(null)).toBe("unknown");
  });
});

describe("the probe", () => {
  it("reads the whole-server configuration leaf next to a per-host console", () => {
    expect(reachProbeUrl("https://site.test/pagespeed_admin")).toBe("https://site.test/pagespeed_global_admin/config");
    expect(reachProbeUrl("/pagespeed_global_admin")).toBeNull();
    expect(reachProbeUrl("/my_admin")).toBeNull();
  });
  it("is a HEAD without credentials that follows no redirect", async () => {
    let init: RequestInit | undefined;
    await probeReach("x", async (_u, i) => ((init = i), { status: 200, headers: headers([]) }));
    expect(init).toEqual(REACH_PROBE_INIT);
    expect(init).toMatchObject({ method: "HEAD", credentials: "omit", redirect: "manual" });
  });
  it("a 403 hides the links; a 401 with a challenge does not", async () => {
    const closed = await probeReach("x", async () => ({ status: 403, headers: headers([]) }));
    expect(openHref("/pagespeed_global_admin/#/urls", closed)).toBeNull();
    const asks = await probeReach("x", async () => ({ status: 401, headers: headers(["WWW-Authenticate"]) }));
    expect(asks).toBe("unknown");
  });
  it("a failed read keeps the links", async () => {
    const reach = await probeReach("x", () => Promise.reject(new TypeError("Failed to fetch")));
    expect(reach).toBe("unknown");
    expect(openHref("/pagespeed_global_admin/#/urls", reach)).toBe("/pagespeed_global_admin/#/urls");
  });
});
