// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The console's one formatter set. Pure; the clock is always a parameter.
// Missing or nonsensical input renders as an em dash, never as NaN.

const countFormat = new Intl.NumberFormat("en-US");

/** n with `digits` significant digits, grouped once it outgrows the budget. */
export function formatSig(n: number, digits = 3): string {
  if (!Number.isFinite(n)) return "—";
  if (n === 0) return "0";
  const order = Math.floor(Math.log10(Math.abs(n)));
  if (order >= digits) {
    return countFormat.format(Number(n.toPrecision(digits)));
  }
  return n.toFixed(digits - 1 - order);
}

/** Bytes at 3 significant digits: 512 B, 1.50 KB, 108 KB, 2.20 MB. */
export function formatBytes(bytes: number | null | undefined): string {
  if (bytes === null || bytes === undefined || !Number.isFinite(bytes) || bytes < 0) return "—";
  // A whole count of bytes is printed whole ("50 B", not "50.0 B"); a fraction (a rate, an average) keeps its figures.
  if (bytes < 1024) return Number.isInteger(bytes) ? `${formatCount(bytes)} B` : `${formatSig(bytes)} B`;
  const units = ["KB", "MB", "GB", "TB"] as const;
  let value = bytes;
  let unit = -1;
  do {
    value /= 1024;
    unit++;
  } while (value >= 1024 && unit < units.length - 1);
  return `${formatSig(value)} ${units[unit]}`;
}

/** Bytes with a sign: a negative amount reads "−1.50 KB", not "—". */
export function formatSignedBytes(bytes: number | null | undefined): string {
  if (bytes === null || bytes === undefined || !Number.isFinite(bytes)) return "—";
  return bytes < 0 ? `−${formatBytes(-bytes)}` : formatBytes(bytes);
}

/** A byte rate: the byte formatter with "/s" ("9.82 KB/s"); "—" when there is no value. */
export function formatBytesRate(bytesPerSecond: number | null | undefined): string {
  const bytes = formatBytes(bytesPerSecond);
  return bytes === "—" ? bytes : `${bytes}/s`;
}

/** A byte rate with a sign: a negative rate reads "−1.50 KB/s", not "—". */
export function formatSignedBytesRate(bytesPerSecond: number | null | undefined): string {
  if (bytesPerSecond === null || bytesPerSecond === undefined || !Number.isFinite(bytesPerSecond)) return "—";
  return bytesPerSecond < 0 ? `−${formatBytesRate(-bytesPerSecond)}` : formatBytesRate(bytesPerSecond);
}

/** A whole percent; a real but sub-half saving is "<1%", never "0%".
 *  `amount` is the quantity behind an already-rounded percentage: when it
 *  is nonzero, a percentage that reads 0 still renders "<1%". */
export function formatPercent(percent: number | null | undefined, amount?: number): string {
  if (percent === null || percent === undefined || !Number.isFinite(percent)) return "—";
  const clamped = Math.min(100, Math.max(0, percent));
  const real = clamped > 0 || (amount !== undefined && Number.isFinite(amount) && amount > 0);
  if (real && clamped < 0.5) return "<1%";
  return `${Math.round(clamped)}%`;
}

/**
 * A share of a whole, the one form every share on the console takes. It
 * never reads 0% or 100% unless it is exactly that: with whole percents a
 * share from 99.5% up is "over 99%" and one below 1% is "under 1%"; with
 * one decimal the floor and the ceiling are "under 0.1%" and "over 99.9%".
 * Out-of-range values are clamped first; no value is "—".
 */
export function formatShare(value: number | null | undefined, decimals: 0 | 1 = 0): string {
  if (value === null || value === undefined || !Number.isFinite(value)) return "—";
  const share = Math.min(100, Math.max(0, value));
  if (share === 0 || share === 100) return `${share}%`;
  const step = decimals === 1 ? 0.1 : 1;
  if (share < step) return `under ${step.toFixed(decimals)}%`;
  if (share >= 100 - step / 2) return `over ${(100 - step).toFixed(decimals)}%`;
  return `${share.toFixed(decimals)}%`;
}

/**
 * The shares of the parts of one whole, as formatShare gives them, rounded
 * together so the whole percents sum to 100%: each part is rounded down and
 * the points left go to the largest remainders (ties to the earlier part).
 * A part below 1% still reads "under 1%" and one from 99.5% up "over 99%".
 */
export function formatShares(counts: readonly number[]): string[] {
  const v = counts.map((n) => (Number.isFinite(n) && n > 0 ? n : 0));
  const total = v.reduce((s, n) => s + n, 0);
  if (total <= 0) return v.map(() => "—");
  const exact = v.map((n) => (n / total) * 100);
  const whole = exact.map((x) => Math.floor(x));
  const left = 100 - whole.reduce((s, n) => s + n, 0);
  const order = exact.map((x, i) => i).sort((a, b) => exact[b] - whole[b] - (exact[a] - whole[a]) || a - b);
  for (const i of order.slice(0, left)) whole[i] += 1;
  return v.map((n, i) => {
    if (n === 0 || n === total) return formatShare(exact[i]);
    if (exact[i] < 1) return "under 1%";
    if (exact[i] >= 99.5) return "over 99%";
    return `${whole[i]}%`;
  });
}

/** Grouped thousands: 1,234,567. */
export function formatCount(n: number | null | undefined): string {
  if (n === null || n === undefined || !Number.isFinite(n)) return "—";
  return countFormat.format(n);
}

/** A count with its noun in the right number: "1 request", "1,204 requests". */
export function formatCountOf(n: number, one: string, many: string): string {
  return `${formatCount(n)} ${n === 1 ? one : many}`;
}

/** A span of time in the console's sentences: "12 s" / "5 min" / "3 h" / "2 d" (rounded down). */
export function formatSpan(seconds: number): string {
  const s = Math.floor(Math.max(0, seconds));
  if (s < 60) return `${s} s`;
  const m = Math.floor(s / 60);
  if (m < 60) return `${m} min`;
  const h = Math.floor(m / 60);
  return h < 24 ? `${h} h` : `${Math.floor(h / 24)} d`;
}

/**
 * A recorded span as a heading states it, rounded to the nearest minute under
 * an hour, the nearest 10 minutes under a day and the nearest hour from a day
 * on: "About 1 h 40 min", "About 2 d 3 h". "About" marks a rounded span; an
 * exact one has none ("59 min", "1 h"). Under 30 s: "Under 1 min", which is
 * also what a negative or non-finite span gives. The span is first rounded to
 * whole seconds, so a fraction of a second is not counted as rounding:
 * 3599.6 s is "1 h", without "About".
 */
export function formatHistorySpan(seconds: number): string {
  const s = Math.round(Number.isFinite(seconds) ? Math.max(0, seconds) : 0);
  const step = (v: number) => (v < 3_600 ? 60 : v < 86_400 ? 600 : 3_600);
  const near = (unit: number) => Math.round(s / unit) * unit;
  let rounded = near(step(s));
  // Rounding up into the next band (59 min 40 s, 23 h 58 min) rounds again at that band's step.
  if (step(rounded) !== step(s)) rounded = near(step(rounded));
  if (rounded === 0) return "Under 1 min";
  const d = Math.floor(rounded / 86_400);
  const h = Math.floor((rounded % 86_400) / 3_600);
  const m = Math.floor((rounded % 3_600) / 60);
  const parts = [d > 0 ? `${d} d` : "", h > 0 ? `${h} h` : "", m > 0 ? `${m} min` : ""].filter((p) => p !== "");
  return `${rounded === s ? "" : "About "}${parts.join(" ")}`;
}

/** "12 s ago" / "5 min ago" / "3 h ago" / "2 d ago"; pair with formatIsoTitle. */
export function formatRelative(ms: number, now: number): string {
  return `${formatSpan((now - ms) / 1000)} ago`;
}

/** The ISO string shown as the tooltip behind a relative time. */
export function formatIsoTitle(ms: number): string {
  return new Date(ms).toISOString();
}

/** The one duration format, the two largest units: "1.8 s" / "12 s" / "41 min 9 s" / "12 h 58 min" / "2 h" / "3 d 7 h". */
export function formatDuration(seconds: number | null | undefined): string {
  if (seconds === null || seconds === undefined || !Number.isFinite(seconds) || seconds < 0) {
    return "—";
  }
  // Under ten seconds a tenth matters ("1.8 s", never "1 s"); a whole second reads without ".0".
  if (seconds < 10) {
    const tenths = Math.round(seconds * 10) / 10;
    return tenths < 10 ? `${Number.isInteger(tenths) ? tenths : tenths.toFixed(1)} s` : "10 s";
  }
  const total = Math.floor(seconds);
  const d = Math.floor(total / 86400);
  const h = Math.floor((total % 86400) / 3600);
  const m = Math.floor((total % 3600) / 60);
  const s = total % 60;
  const two = (big: number, bigUnit: string, small: number, smallUnit: string) =>
    small > 0 ? `${big} ${bigUnit} ${small} ${smallUnit}` : `${big} ${bigUnit}`;
  if (d > 0) return two(d, "d", h, "h");
  if (h > 0) return two(h, "h", m, "min");
  if (m > 0) return two(m, "min", s, "s");
  return `${s} s`;
}

/** Local wall-clock time "10:25:51" ("10:25" without seconds); an em dash when there is no time. */
export function formatClock(ms: number, seconds = true): string {
  if (!Number.isFinite(ms) || ms <= 0) return "—";
  const d = new Date(ms);
  if (Number.isNaN(d.getTime())) return "—";
  const pad = (n: number) => n.toString().padStart(2, "0");
  const hm = `${pad(d.getHours())}:${pad(d.getMinutes())}`;
  return seconds ? `${hm}:${pad(d.getSeconds())}` : hm;
}

/**
 * A sentence cut where it names an option: the parts between backticks are
 * option names, set in mono (CopyText). Text without backticks is one part.
 */
export function codeSegments(text: string): { text: string; code: boolean }[] {
  return text
    .split("`")
    .map((part, i) => ({ text: part, code: i % 2 === 1 }))
    .filter((part) => part.text !== "");
}

/** "UTC+01:00": the viewer's offset at `ms`, which the log times are shown in. */
export function localZoneText(ms: number): string {
  const offset = -new Date(ms).getTimezoneOffset();
  const sign = offset < 0 ? "−" : "+";
  const abs = Math.abs(offset);
  return `UTC${sign}${String(Math.floor(abs / 60)).padStart(2, "0")}:${String(abs % 60).padStart(2, "0")}`;
}

/** A moment in the reader's time zone: "2026-12-20 08:19:09" ("—" for none); pair with formatIsoTitle for UTC on hover. */
export function formatLocalDateTime(ms: number): string {
  if (!Number.isFinite(ms) || ms <= 0) return "—";
  const d = new Date(ms);
  const pad = (n: number) => n.toString().padStart(2, "0");
  return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())} ${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`;
}

/** An image or encoding format as its own name spells it: "WebP", "AVIF", "JPEG"; an unknown one in capitals. */
export function formatName(format: string): string {
  const f = format.toLowerCase();
  if (f === "webp") return "WebP";
  if (f === "jpg") return "JPEG";
  return format.toUpperCase();
}
