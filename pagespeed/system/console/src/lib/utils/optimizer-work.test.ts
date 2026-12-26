// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// What each row counts is read from the optimizer's source (pagespeed-optimizer,
// src/worker/), not from the JSON names:
// - by_type.<type>.count: optimized copies written, one per variant write
//   (worker.cc:4056-4057 images, :4557 CSS/JS, :7929 HTML); time_us: wall time
//   of every notification of that type, written or not (worker.cc:9104-9128).
// - by_format: images written per output format (worker.cc:4062-4075).
// - image_jobs.duration_ms.decoded: one image notification or warm-up that
//   reached the decode, start to end (worker.h:262-269, worker.cc:258-272).
// - image_size_refused: a WebP or AVIF not smaller than the original-format
//   image of its slot (worker.h:424-429); image_no_savings_skipped: variants
//   with no size saving (worker.h:413-414); ssimulacra2.declines: variants
//   refused by the quality check, a decision (worker.h:346-351);
//   alternates.writes_fenced: a write dropped because a purge came after the
//   work started, benign (worker.h:298-304); subresource_refusals: answers not
//   used in shared output, by reason (api_handlers.cc:227-235,
//   browser/agent_fetcher.h:114-120).
// - cache_read_failures: source reads that failed after every retry
//   (worker.cc:593-646); alternates.write_failures: hard cache write failures
//   (worker.h:294-297); notifications.rejected_*: refused notifications, by
//   cause (worker.h:136-191); browser.chrome_crashes (browser_analysis_manager.h:137).
// - notifications.skipped_dedup / skipped_inflight: already processed / in
//   progress (worker.h:116-135).
// - health ready: a worker thread is free (api_handlers.cc:66), so "not
//   ready" is every worker thread busy, not "starting".
// - browser_sandbox (browser/browser_sandbox.h:35-40) and syscall_filter
//   (worker/syscall_filter.h:46-56) wire strings.

import { describe, expect, it } from "vitest";
import live from "../../../test-fixtures/rig/daemon_stats.global.json";
import type { DaemonStatsResponse } from "$lib/api/types";
import {
  counterValue,
  formatJobMs,
  formatMicros,
  formatsLine,
  healthWord,
  imageJobRows,
  P90_MIN_JOBS,
  notificationsLine,
  sandboxText,
  syscallFilterText,
  workView,
} from "./optimizer-work";

describe("workView on a live answer", () => {
  const view = workView(live);

  it("lists copies written and time spent per type, in a fixed order", () => {
    expect(view.byType.map((r) => [r.label, r.written, r.timeUs])).toEqual([
      ["HTML pages rewritten", 0, 0],
      ["CSS", 12, 36218],
      ["JavaScript", 10, 20431],
      ["Images", 54, 32316070],
    ]);
  });

  it("lists the formats written", () => {
    expect(formatsLine(view.formats)).toBe("Images written as WebP 18, AVIF 12, JPEG 12, PNG 4.");
  });

  it("declined rows come from the fields the answer has; missing ones are hidden", () => {
    expect(view.declined.map((r) => [r.key, r.value])).toEqual([
      // Refused less rescued: 8 - 2 WebP, 8 - 0 AVIF.
      ["size-webp", 6],
      ["size-avif", 8],
      ["no-savings", 2],
      ["quality", 2],
      ["fenced", 0],
    ]);
  });

  it("trouble rows: the read and write failures and the refusals the answer reports", () => {
    expect(view.trouble.map((r) => r.key)).toEqual([
      "read-failures",
      "write-failures",
      "rejected-version",
      "rejected-malformed",
      "rejected-sentinel",
      "rejected-option-context",
    ]);
    expect(view.trouble.every((r) => r.value === 0)).toBe(true);
  });

  it("a purge-fenced write is a decline, never trouble", () => {
    expect(view.trouble.some((r) => r.key === "fenced")).toBe(false);
  });

  it("says the notifications as one line", () => {
    expect(notificationsLine(live)).toBe("471 requests reported by the web server since the optimizer started: 56 handled, 415 already handled, 0 skipped, already being optimized.");
  });
});

describe("workView edge cases", () => {
  it("nothing reported: every table is empty", () => {
    expect(workView({})).toEqual({ byType: [], formats: [], declined: [], trouble: [] });
    expect(workView(null)).toEqual({ byType: [], formats: [], declined: [], trouble: [] });
  });

  it("an untrusted value that is not a finite, non-negative number hides its row", () => {
    const view = workView({
      cache_read_failures: "10" as unknown as number,
      image_no_savings_skipped: -1,
      alternates: { write_failures: Number.NaN },
      browser: { chrome_crashes: 2 },
      subresource_refusals: { cookie: 3 },
    });
    expect(view.trouble.map((r) => [r.key, r.value])).toEqual([["browser-crashes", 2]]);
    expect(view.declined.map((r) => [r.key, r.value])).toEqual([["cookie", 3]]);
  });

  it("a type without a time keeps its count", () => {
    expect(workView({ by_type: { css: { count: 3 } } }).byType).toEqual([{ key: "css", label: "CSS", written: 3, timeUs: null }]);
  });

  it("counterValue accepts only finite, non-negative numbers", () => {
    expect(counterValue(0)).toBe(0);
    expect(counterValue(Infinity)).toBeNull();
    expect(counterValue(null)).toBeNull();
  });
});

describe("notificationsLine", () => {
  it("absent when the received count is not reported", () => {
    expect(notificationsLine({})).toBeNull();
    expect(notificationsLine({ notifications: {} })).toBeNull();
  });
  it("handled never goes below zero", () => {
    expect(notificationsLine({ notifications: { received: 1, skipped_dedup: 3 } })).toBe(
      "1 request reported by the web server since the optimizer started: 0 handled, 3 already handled, 0 skipped, already being optimized.",
    );
  });
  it("a message refused after it was counted is not handled, and is named", () => {
    const notifications = { received: 471, skipped_dedup: 415, skipped_inflight: 2, rejected_module_render: 5, rejected_hostname: 1, rejected_version: 9 };
    expect(notificationsLine({ notifications })).toBe(
      "471 requests reported by the web server since the optimizer started: 48 handled, 415 already handled, 2 skipped, already being optimized, 6 refused.",
    );
  });
});

describe("declined image copies", () => {
  const refused = { image_size_refused: { webp: 8, avif: 3 } };
  const value = (stats: DaemonStatsResponse, key: string) => workView(stats).declined.find((r) => r.key === key)?.value;
  it("count the refusals less the rescues when rescues are reported", () => {
    expect(value({ ...refused, image_budget_rescued: { webp: 2 } }, "size-webp")).toBe(6);
    expect(value({ ...refused, image_budget_rescued: { webp: 2 } }, "size-avif")).toBe(3);
    expect(value({ ...refused, image_budget_rescued: { avif: 5 } }, "size-avif")).toBe(0);
  });
  it("keep the plain count from an optimizer that reports no rescues", () => {
    expect(value(refused, "size-webp")).toBe(8);
  });
  it("compare the copy with the original", () => {
    expect(workView(refused).declined.map((r) => r.label)).toEqual([
      "WebP copies not kept: not smaller than the original",
      "AVIF copies not kept: not smaller than the original",
    ]);
  });
});

describe("imageJobRows", () => {
  it("a row per kind with its jobs, mean, median, 90th percentile and longest", () => {
    const rows = imageJobRows({
      image_jobs: {
        duration_ms: {
          decoded: { count: 200, sum: 90_000, max: 2_400, p50: 420, p90: 1_300, p99: 2_000 },
          skipped: { count: 9, sum: 45, max: 12, p50: 3, p90: 9, p99: 12 },
        },
      },
    });
    expect(rows).toEqual([
      { key: "decoded", label: "Jobs that reached the decode step (all the image's variants)", jobs: 200, mean: 450, p50: 420, p90: 1_300, max: 2_400 },
      {
        key: "skipped",
        label: "Jobs that ended before decoding (for example already done, unsupported type, or unreadable source)",
        jobs: 9,
        mean: 5,
        p50: 3,
        // Under 100 jobs: no 90th percentile.
        p90: null,
        max: 12,
      },
    ]);
  });
  it("the 90th percentile from 100 jobs, a dash below", () => {
    const at = (count: number) => imageJobRows({ image_jobs: { duration_ms: { decoded: { count, p90: 800 } } } })[0].p90;
    expect(at(P90_MIN_JOBS - 1)).toBeNull();
    expect(at(P90_MIN_JOBS)).toBe(800);
  });
  it("no mean without a sum; no row with no job or no summary", () => {
    expect(imageJobRows({ image_jobs: { duration_ms: { decoded: { count: 3, p50: 5 } } } })[0].mean).toBeNull();
    expect(imageJobRows({ image_jobs: { duration_ms: { decoded: { count: 0, sum: 0 } } } })).toEqual([]);
    expect(imageJobRows(live)).toEqual([]);
    expect(imageJobRows(null)).toEqual([]);
  });
});

describe("formatting", () => {
  it("microsecond totals", () => {
    expect(formatMicros(36218)).toBe("36 ms");
    expect(formatMicros(32316070)).toBe("32 s");
  });
  it("job milliseconds", () => {
    expect(formatJobMs(3)).toBe("3 ms");
    expect(formatJobMs(1500)).toBe("1.5 s");
    expect(formatJobMs(125_000)).toBe("2 min 5 s");
  });
});

describe("health rows", () => {
  it("health in words", () => {
    expect(healthWord("ok", true)).toBe("Healthy, ready");
    expect(healthWord("ok", undefined)).toBe("Healthy, ready");
    expect(healthWord("ok", false)).toBe("Healthy, every worker thread busy");
    expect(healthWord("degraded", true)).toBe("Failing");
    expect(healthWord(undefined, true)).toBeNull();
  });
  it("the browser sandbox; no row while browser analysis is off", () => {
    expect(sandboxText("on")).toBe("on");
    expect(sandboxText("off")).toContain("without a sandbox");
    expect(sandboxText("unavailable")).toContain("browser analysis does not run");
    expect(sandboxText("disabled")).toBeNull();
    expect(sandboxText(undefined)).toBeNull();
  });
  it("the system call filter", () => {
    expect(syscallFilterText("filtered")).toBe("on");
    expect(syscallFilterText("none")).toBe("off");
    expect(syscallFilterText("unknown")).toBe("unknown");
    expect(syscallFilterText(7)).toBeNull();
  });
});
