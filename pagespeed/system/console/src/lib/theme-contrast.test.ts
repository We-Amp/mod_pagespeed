// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Text in the console meets WCAG AA (4.5:1) in both colour schemes, and no
// component uses a colour token as text that cannot meet it.

import { readFileSync, readdirSync, statSync } from "node:fs";
import { join, relative } from "node:path";
import { fileURLToPath } from "node:url";
import { describe, expect, it } from "vitest";
import { SERIES_DASHES, SERIES_TOKENS } from "./utils/chart-style";
import { SPLIT_PART } from "./utils/savings";
import { colorDistance, contrastRatio, themeTokens, type Vision } from "./utils/contrast";

const LIB = fileURLToPath(new URL(".", import.meta.url));
const SRC = join(LIB, "..");
const css = readFileSync(join(LIB, "theme.css"), "utf8");
const tokens = themeTokens(css);

const AA = 4.5;
const SURFACES = ["--ps-bg", "--ps-bg-secondary", "--ps-surface"];
const TEXT = [
  "--ps-text",
  "--ps-text-secondary",
  "--ps-warning-text",
  "--ps-success-text",
  "--ps-error",
  "--ps-primary",
];
// Table headers and the neutral badge sit on the tertiary background.
const ON_TERTIARY = ["--ps-text", "--ps-text-secondary"];
// Inverse text on filled buttons and badges.
const FILLED = ["--ps-primary", "--ps-error", "--ps-success-text"];
// Fixed-background badges (the Logs page's "Fatal" tag, the warning fill's
// black text, and the on-image label chips — a fixed dark scrim behind
// white text): the pairing does not vary with the colour scheme, but is
// still checked against both schemes' token sets, so a future edit that
// made one half scheme-dependent without the other would be caught.
const FIXED_BADGES: ReadonlyArray<readonly [fg: string, bg: string]> = [
  ["--ps-severity-fatal-text", "--ps-severity-fatal-bg"],
  ["--ps-warning-contrast-text", "--ps-warning"],
  ["--ps-on-scrim", "--ps-scrim"],
];
// The top bar is its own band, not --ps-primary: in dark mode the primary
// turns pale blue, which made the band glare and dropped the badge below AA.
const TOPBAR_PAIRS: ReadonlyArray<readonly [fg: string, bg: string]> = [
  ["--ps-topbar-fg", "--ps-topbar-bg"],
  ["--ps-topbar-fg-muted", "--ps-topbar-bg"],
];
// One level palette shared by the module's messages and the optimizer log.
// Every pairing is an existing token pair; this pins it in both schemes.
const LEVEL_BADGE_PAIRS: ReadonlyArray<readonly [fg: string, bg: string]> = [
  ["--ps-text-inverse", "--ps-error"],
  ["--ps-warning-contrast-text", "--ps-warning"],
  ["--ps-severity-fatal-text", "--ps-severity-fatal-bg"],
  ["--ps-text-secondary", "--ps-bg-tertiary"],
];

/** color-mix(in srgb, tint p%, base) over two #rrggbb colours. */
function mix(tint: string, percent: number, base: string): string {
  const rgb = (hex: string) => [1, 3, 5].map((i) => parseInt(hex.slice(i, i + 2), 16));
  const p = percent / 100;
  const [a, b] = [rgb(tint), rgb(base)];
  return `#${a.map((v, i) => Math.round(v * p + b[i] * (1 - p)).toString(16).padStart(2, "0")).join("")}`;
}

// Every tinted badge (FormatBadge, QualityBadge, ContentClassBadge, and the
// pages' category and state tags): its text is the plain text token; the
// colour lives on a 12% color-mix tint over the card (and on the border).
// The pairing must hold AA in both schemes -- a status token as the text
// colour did not (the tint is too close to it in the light scheme).
const BADGE_TINTS = {
  "badge-tint-primary": "--ps-primary",
  "badge-tint-secondary": "--ps-secondary",
  "badge-tint-ok": "--ps-success",
  "badge-tint-warning": "--ps-warning",
  "badge-tint-error": "--ps-error",
} as const;
const BADGE_CLASSES = Object.keys(BADGE_TINTS) as (keyof typeof BADGE_TINTS)[];
// The filled badges: a state worth seeing from afar.
const BADGE_SOLID = [".badge-solid-ok", ".badge-solid-warning", ".badge-solid-error"];

/** The token a theme rule's property takes, from its block in theme.css. */
function declaredToken(selector: string, property: string): string {
  const block = new RegExp(`^\\${selector}\\s*\\{([^}]*)\\}`, "m").exec(css);
  const token = block && new RegExp(`(?:^|[;\\s])${property}:\\s*var\\((--ps-[\\w-]+)\\)`).exec(block[1]);
  expect(token, `${selector} ${property} token`).not.toBeNull();
  return (token as RegExpExecArray)[1];
}

// --ps-muted-opacity per scheme: the first declaration is the light value,
// the second the dark override.
const MUTED_OPACITY = (() => {
  const values = [...css.matchAll(/--ps-muted-opacity:\s*([\d.]+)\s*;/g)].map((m) => Number(m[1]));
  return { light: values[0], dark: values[1] ?? values[0] };
})();

// Dark mode's planes, as pairs that sit next to each other on screen, with
// the least contrast between them that still reads as two planes. A frame
// is a line, not an area, so it needs more.
const DARK_PLANES: ReadonlyArray<readonly [name: string, a: string, b: string, floor: number]> = [
  ["page and sidebar", "--ps-bg", "--ps-bg-secondary", 1.1],
  ["page and card", "--ps-bg", "--ps-surface", 1.1],
  ["card and zebra row", "--ps-surface", "--ps-bg-secondary", 1.1],
  ["card and header band", "--ps-surface", "--ps-bg-tertiary", 1.1],
  ["card and row divider", "--ps-surface", "--ps-border-light", 1.1],
  ["card and hovered row", "--ps-surface", "--ps-surface-hover", 1.1],
  ["card and frame", "--ps-surface", "--ps-border", 1.4],
];

const CHART_SERIES = ["--ps-chart-1", "--ps-chart-2", "--ps-chart-3", "--ps-chart-4"];
// The two planes a chart is drawn on: the card and the page.
const PLANES = ["--ps-surface", "--ps-bg"];
// The floor of a relief fill (see the chart palette's relief rule).
const RELIEF_FLOOR = 2;

/** The hue of a #rrggbb colour, in degrees. */
function hue(hex: string): number {
  const [r, g, b] = [1, 3, 5].map((i) => parseInt(hex.slice(i, i + 2), 16) / 255);
  const max = Math.max(r, g, b);
  const min = Math.min(r, g, b);
  if (max === min) return 0;
  const d = max - min;
  const h = max === r ? ((g - b) / d) % 6 : max === g ? (b - r) / d + 2 : (r - g) / d + 4;
  return (h * 60 + 360) % 360;
}
const VISIONS: readonly Vision[] = ["normal", "deuteranope", "protanope"];
// Two thin lines closer than this read as one colour.
const SERIES_APART = 20;

function svelteFiles(dir: string): string[] {
  const out: string[] = [];
  for (const name of readdirSync(dir)) {
    const path = join(dir, name);
    if (statSync(path).isDirectory()) out.push(...svelteFiles(path));
    else if (name.endsWith(".svelte")) out.push(path);
  }
  return out;
}

describe("contrastRatio", () => {
  it("matches the WCAG definition", () => {
    expect(contrastRatio("#000000", "#ffffff")).toBeCloseTo(21, 1);
    expect(contrastRatio("#a8a29e", "#ffffff")).toBeCloseTo(2.52, 2);
    expect(contrastRatio("#ffffff", "#a8a29e")).toBeCloseTo(2.52, 2);
  });
});

describe("colorDistance", () => {
  it("is the CIE76 distance: 0 for one colour, 100 from black to white", () => {
    expect(colorDistance("#1d4ed8", "#1d4ed8")).toBe(0);
    for (const vision of ["normal", "deuteranope", "protanope"] as const) {
      expect(colorDistance("#000000", "#ffffff", vision)).toBeCloseTo(100, 0);
    }
  });
  it("brings red and green together for a red-green colour-blind reader", () => {
    const [red, green] = ["#d93025", "#1e8e3e"];
    const normal = colorDistance(red, green);
    expect(normal).toBeGreaterThan(80);
    expect(colorDistance(red, green, "deuteranope")).toBeLessThan(normal / 2);
    expect(colorDistance(red, green, "protanope")).toBeLessThan(normal / 2);
  });
});

describe("theme tokens", () => {
  for (const scheme of ["light", "dark"] as const) {
    const t = tokens[scheme];
    it(`${scheme}: every text token passes AA on every surface`, () => {
      for (const fg of TEXT) {
        for (const bg of SURFACES) {
          expect(contrastRatio(t[fg], t[bg]), `${fg} on ${bg}`).toBeGreaterThanOrEqual(AA);
        }
      }
    });
    it(`${scheme}: text on the tertiary background passes AA`, () => {
      for (const fg of ON_TERTIARY) {
        expect(contrastRatio(t[fg], t["--ps-bg-tertiary"]), fg).toBeGreaterThanOrEqual(AA);
      }
    });
    it(`${scheme}: inverse text on filled controls passes AA`, () => {
      for (const bg of FILLED) {
        expect(contrastRatio(t["--ps-text-inverse"], t[bg]), `inverse on ${bg}`).toBeGreaterThanOrEqual(AA);
      }
    });
    it(`${scheme}: the severity rules are one set, each visible on every surface`, () => {
      expect(t["--ps-severity-error"]).toBe(t["--ps-error"]);
      expect(t["--ps-severity-info"]).toBe(t["--ps-text-secondary"]);
      // Warning: the text colour in light (darker than the fill, 5.7:1), the fill in dark.
      expect(t["--ps-severity-warning"]).toBe(scheme === "light" ? t["--ps-warning-text"] : t["--ps-warning"]);
      for (const level of ["--ps-severity-info", "--ps-severity-warning", "--ps-severity-error"]) {
        for (const bg of SURFACES) {
          expect(contrastRatio(t[level], t[bg]), `${level} on ${bg}`).toBeGreaterThanOrEqual(3);
        }
      }
      if (scheme === "light") {
        expect(contrastRatio(t["--ps-severity-warning"], t["--ps-bg"])).toBeGreaterThanOrEqual(5.7);
      }
      expect(css).toMatch(/--ps-severity-rule-width:\s*3px;/);
    });
    it(`${scheme}: text on a fixed-background badge passes AA`, () => {
      for (const [fg, bg] of FIXED_BADGES) {
        expect(contrastRatio(t[fg], t[bg]), `${fg} on ${bg}`).toBeGreaterThanOrEqual(AA);
      }
    });
    it(`${scheme}: top bar text passes AA on its band`, () => {
      for (const [fg, bg] of TOPBAR_PAIRS) {
        expect(contrastRatio(t[fg], t[bg]), `${fg} on ${bg}`).toBeGreaterThanOrEqual(AA);
      }
      // The scope chip sits on a 15% white overlay over the band.
      expect(css).toMatch(/^\.topbar-chip\s*\{[^}]*background:\s*rgba\(255, 255, 255, 0\.15\)/m);
      const chipBg = mix("#ffffff", 15, t["--ps-topbar-bg"]);
      expect(contrastRatio(t[declaredToken(".topbar-chip", "color")], chipBg), "scope chip").toBeGreaterThanOrEqual(AA);
    });
    it(`${scheme}: the connection dot is visible on the band`, () => {
      // The ring (reconnecting) is drawn by its border; the disc and the square by their fill.
      for (const [cls, prop] of [
        [".status-dot-bar-ok", "background"],
        [".status-dot-bar-warning", "border-color"],
        [".status-dot-bar-paused", "background"],
      ]) {
        const dot = declaredToken(cls, prop);
        expect(dot).toMatch(/^--ps-topbar-/);
        expect(contrastRatio(t[dot], t["--ps-topbar-bg"]), `${cls} (${dot}) on the band`).toBeGreaterThanOrEqual(3);
      }
    });
    it(`${scheme}: the shared level badges pass AA in both schemes`, () => {
      for (const [fg, bg] of LEVEL_BADGE_PAIRS) {
        expect(contrastRatio(t[fg], t[bg]), `${fg} on ${bg}`).toBeGreaterThanOrEqual(AA);
      }
    });
    it(`${scheme}: a control's edge is visible (3:1) on the page and card planes and on its own fill`, () => {
      for (const bg of SURFACES) {
        expect(contrastRatio(t["--ps-border-control"], t[bg]), `--ps-border-control on ${bg}`).toBeGreaterThanOrEqual(3);
      }
    });
    it(`${scheme}: text passes AA on a hovered row or control`, () => {
      for (const fg of ["--ps-text", "--ps-text-secondary"]) {
        expect(contrastRatio(t[fg], t["--ps-surface-hover"]), fg).toBeGreaterThanOrEqual(AA);
      }
    });
    it(`${scheme}: the current navigation item's text passes AA on its tint`, () => {
      expect(contrastRatio(t["--ps-primary"], t["--ps-primary-light"])).toBeGreaterThanOrEqual(AA);
    });
    it(`${scheme}: every text token passes AA on the muted card, dimmed as it is drawn`, () => {
      // The card is --ps-bg-secondary at --ps-muted-opacity over the page,
      // text and background alike.
      const percent = MUTED_OPACITY[scheme] * 100;
      const bg = mix(t["--ps-bg-secondary"], percent, t["--ps-bg"]);
      for (const fg of TEXT) {
        expect(contrastRatio(mix(t[fg], percent, t["--ps-bg"]), bg), fg).toBeGreaterThanOrEqual(AA);
      }
    });
    it(`${scheme}: badge text passes AA on its colour-mix tint`, () => {
      for (const cls of BADGE_CLASSES) {
        const tint = BADGE_TINTS[cls];
        const bg = mix(t[tint], 12, t["--ps-surface"]);
        expect(contrastRatio(t["--ps-text"], bg), `.${cls}: --ps-text on 12% ${tint}`).toBeGreaterThanOrEqual(AA);
      }
    });
    it(`${scheme}: a filled badge's text passes AA on its fill`, () => {
      for (const cls of BADGE_SOLID) {
        const [fg, bg] = [declaredToken(cls, "color"), declaredToken(cls, "background")];
        expect(contrastRatio(t[fg], t[bg]), `${cls}: ${fg} on ${bg}`).toBeGreaterThanOrEqual(AA);
      }
    });
    it(`${scheme}: a neutral or outlined badge's text passes AA where it sits`, () => {
      const neutral = [declaredToken(".badge", "color"), declaredToken(".badge", "background")];
      expect(contrastRatio(t[neutral[0]], t[neutral[1]]), ".badge").toBeGreaterThanOrEqual(AA);
      const outline = declaredToken(".badge-outline-warning", "color");
      for (const bg of SURFACES) {
        expect(contrastRatio(t[outline], t[bg]), `.badge-outline-warning on ${bg}`).toBeGreaterThanOrEqual(AA);
      }
    });
  }
  it("defines no tertiary text colour", () => {
    expect(tokens.light["--ps-text-tertiary"]).toBeUndefined();
  });
  it("the logo accent stays visible on the dark top bar", () => {
    // The chevron and blinking cursor are decorative marks on the band;
    // their fill is a token that must clear AA in dark, where a fill tuned
    // for a light band disappeared. Light keeps its long-standing accent,
    // decorative and exempt from the text floor.
    expect(
      contrastRatio(tokens.dark["--ps-topbar-accent"], tokens.dark["--ps-topbar-bg"]),
    ).toBeGreaterThanOrEqual(AA);
  });
});

describe("dark planes", () => {
  const t = tokens.dark;
  it("dark planes stay apart", () => {
    for (const [name, a, b, floor] of DARK_PLANES) {
      expect(contrastRatio(t[a], t[b]), name).toBeGreaterThanOrEqual(floor);
    }
  });
  it("the planes get lighter in one order: page, sidebar, card, band, hover, frame", () => {
    const order = ["--ps-bg", "--ps-bg-secondary", "--ps-surface", "--ps-bg-tertiary", "--ps-surface-hover", "--ps-border"];
    const light = order.map((token) => contrastRatio(t[token], "#000000"));
    expect([...light].sort((x, y) => x - y)).toEqual(light);
  });
  it("secondary text is quieter than primary text, on every plane", () => {
    for (const bg of ["--ps-bg", "--ps-bg-secondary", "--ps-surface", "--ps-bg-tertiary", "--ps-surface-hover"]) {
      const [primary, secondary] = ["--ps-text", "--ps-text-secondary"].map((fg) => contrastRatio(t[fg], t[bg]));
      expect(primary / secondary, bg).toBeGreaterThanOrEqual(1.5);
    }
  });
});

// The chart palette. Canvas colours are invisible to the browser checks,
// so every property a series colour needs is pinned here.
describe("chart palette", () => {
  for (const scheme of ["light", "dark"] as const) {
    const t = tokens[scheme];
    it(`${scheme}: every series and the grid is a colour the test can read`, () => {
      for (const token of [...CHART_SERIES, "--ps-chart-grid"]) {
        expect(t[token], token).toMatch(/^#[0-9a-f]{6}$/i);
      }
    });
    it(`${scheme}: every series passes 3:1 on the card and the muted card`, () => {
      for (const series of CHART_SERIES) {
        for (const bg of ["--ps-surface", "--ps-bg-secondary"]) {
          expect(contrastRatio(t[series], t[bg]), `${series} on ${bg}`).toBeGreaterThanOrEqual(3);
        }
      }
    });
    // Slots 1 to 3 are the parts that can touch (a segmented bar): every
    // pair stays apart. Slot 4 is only ever a fourth line, which has its own
    // dash pattern, so it is checked against its neighbour in the order.
    it(`${scheme}: every pair of the first three series stays apart, also for red-green colour-blind readers`, () => {
      const touching = CHART_SERIES.slice(0, 3);
      for (const vision of VISIONS) {
        for (const [i, a] of touching.entries()) {
          for (const b of touching.slice(i + 1)) {
            expect(colorDistance(t[a], t[b], vision), `${a} and ${b}, ${vision}`).toBeGreaterThanOrEqual(SERIES_APART);
          }
        }
      }
    });
    it(`${scheme}: neighbouring series stay apart, also for red-green colour-blind readers`, () => {
      for (const vision of VISIONS) {
        for (let i = 1; i < CHART_SERIES.length; i++) {
          const [a, b] = [CHART_SERIES[i - 1], CHART_SERIES[i]];
          expect(colorDistance(t[a], t[b], vision), `${a} and ${b}, ${vision}`).toBeGreaterThanOrEqual(SERIES_APART);
        }
      }
    });
    // Slot 4 is apart from slot 1 for normal vision, not for red-green colour-blind readers:
    // a fourth line is told from the first by its dash pattern.
    it(`${scheme}: the fourth series stays apart from the first for normal vision, and its dash differs`, () => {
      expect(colorDistance(t["--ps-chart-1"], t["--ps-chart-4"], "normal")).toBeGreaterThanOrEqual(SERIES_APART);
      expect(SERIES_DASHES[3]).not.toEqual(SERIES_DASHES[0]);
      expect(SERIES_DASHES[3].length).toBeGreaterThan(0);
    });
    it(`${scheme}: the first series stays apart from the compression green`, () => {
      for (const vision of VISIONS) {
        expect(colorDistance(t["--ps-chart-1"], t["--ps-split-encoded"], vision), vision).toBeGreaterThanOrEqual(SERIES_APART);
      }
    });
    it(`${scheme}: no series can be taken for a status colour`, () => {
      for (const series of CHART_SERIES) {
        for (const status of ["--ps-success", "--ps-warning", "--ps-error"]) {
          expect(colorDistance(t[series], t[status]), `${series} and ${status}`).toBeGreaterThanOrEqual(SERIES_APART);
        }
      }
    });
    it(`${scheme}: the grid is fainter than every series`, () => {
      const grid = contrastRatio(t["--ps-chart-grid"], t["--ps-surface"]);
      for (const series of CHART_SERIES) {
        expect(grid, series).toBeLessThan(contrastRatio(t[series], t["--ps-surface"]));
      }
    });
    it(`${scheme}: the neutral and the reference line pass 3:1 on the card and the page`, () => {
      for (const token of ["--ps-chart-neutral", "--ps-chart-ref"]) {
        expect(t[token], token).toMatch(/^#[0-9a-f]{6}$/i);
        for (const bg of PLANES) {
          expect(contrastRatio(t[token], t[bg]), `${token} on ${bg}`).toBeGreaterThanOrEqual(3);
        }
      }
    });
    // Relief rule: the second neutral and the two light band steps sit below
    // 3:1 on purpose (the least important part of a whole; a lighter step of
    // a series). They are legal only as fills with a 2 px surface gap, a
    // legend or row label, and a table beside the chart, and never as the
    // only mark in a chart. They are pinned at their own floor.
    it(`${scheme}: the relief fills stay at their own floor (2:1) on the card and the page`, () => {
      const relief: [string, string][] = [
        ["--ps-chart-neutral-2", t["--ps-chart-neutral-2"]],
        ["10-100 ms band", mix(t["--ps-chart-1"], 42, t["--ps-surface"])],
        ["100 ms to 1 s band", mix(t["--ps-chart-2"], 48, t["--ps-surface"])],
      ];
      for (const [name, fill] of relief) {
        for (const bg of PLANES) {
          expect(contrastRatio(fill, t[bg]), `${name} on ${bg}`).toBeGreaterThanOrEqual(RELIEF_FLOOR);
        }
      }
    });
    it(`${scheme}: the four speed bands are four steps, fast to slow, apart from their neighbours`, () => {
      const bands = [
        t["--ps-chart-1"],
        mix(t["--ps-chart-1"], 42, t["--ps-surface"]),
        mix(t["--ps-chart-2"], 48, t["--ps-surface"]),
        t["--ps-chart-2"],
      ];
      for (let i = 1; i < bands.length; i++) {
        expect(bands[i], `band ${i}`).not.toBe(bands[i - 1]);
      }
      // The two middle steps are close in lightness: the 100 ms limit is
      // carried by the change of hue, the gap and the row label, so their
      // distance is checked for normal vision only.
      expect(colorDistance(bands[1], bands[2]), "10-100 ms and 100 ms to 1 s").toBeGreaterThanOrEqual(SERIES_APART);
      for (const vision of VISIONS) {
        expect(colorDistance(bands[0], bands[1], vision), `fast steps, ${vision}`).toBeGreaterThanOrEqual(SERIES_APART);
        expect(colorDistance(bands[2], bands[3], vision), `slow steps, ${vision}`).toBeGreaterThanOrEqual(SERIES_APART);
      }
    });
  }
  it("keeps one hue order in both schemes: a series is the same colour, lighter or darker", () => {
    for (const series of CHART_SERIES) {
      const delta = Math.abs(hue(tokens.light[series]) - hue(tokens.dark[series]));
      expect(Math.min(delta, 360 - delta), series).toBeLessThanOrEqual(30);
    }
  });
});

describe("type roles", () => {
  const role = (name: string) => new RegExp(`--ps-type-${name}:\\s*([^;]+);`).exec(css)?.[1];
  const rem = (name: string) => {
    const value = role(name);
    expect(value, name).toMatch(/^[\d.]+rem$/);
    return parseFloat(value as string);
  };
  it("declares a size for every role, in rem", () => {
    for (const name of ["title", "section", "card-title", "body", "label", "metric", "hero-metric"]) {
      expect(rem(`${name}-size`), name).toBeGreaterThan(0);
    }
  });
  it("orders the roles: label, body, card title, section, metric", () => {
    const sizes = ["label", "body", "card-title", "section", "metric"].map((name) => rem(`${name}-size`));
    expect([...sizes].sort((a, b) => a - b)).toEqual(sizes);
    expect(rem("hero-metric-size")).toBeGreaterThan(rem("metric-size"));
    expect(rem("title-size")).toBeGreaterThan(rem("section-size"));
  });
  it("body text is 14 px and labels are 12 px", () => {
    expect(rem("body-size")).toBe(0.875);
    expect(rem("label-size")).toBe(0.75);
  });
  it("the metric classes take their size from the roles", () => {
    expect(css).toMatch(/\.metric-value\s*\{[^}]*font-size:\s*var\(--ps-type-metric-size\)/);
    expect(css).toMatch(/\.metric-label\s*\{[^}]*font-size:\s*var\(--ps-type-label-size\)/);
  });
  it("the text face is the system's own: no web font is named", () => {
    expect(css).toMatch(/--ps-font-family:\s*system-ui,/);
  });
});

describe("type scale", () => {
  it("monospace falls back to the system stack, never Courier", () => {
    expect(css).toContain(
      "--ps-font-mono: ui-monospace, 'SF Mono', 'JetBrains Mono', Menlo, Consolas, monospace;",
    );
  });
  it("defines the metric classes once, with tabular digits", () => {
    for (const cls of [".metric-value", ".metric-label", ".metric-context"]) {
      expect(css).toContain(cls);
    }
    expect(css).toContain("font-variant-numeric: tabular-nums");
  });
  it("charts read their axis and grid colours from theme tokens", () => {
    const chart = readFileSync(join(SRC, "lib/TimeSeriesChart.svelte"), "utf8");
    expect(chart).toContain('cssVar("--ps-text-secondary"');
    expect(chart).toContain('cssVar("--ps-chart-grid"');
    expect(chart).toContain('cssVar("--ps-border"');
  });
  it("chart series take the pinned chart palette, in its order", () => {
    expect([...SERIES_TOKENS]).toEqual(CHART_SERIES);
  });
  it("under forced colours a chart draws in the user's system colours", () => {
    const chart = readFileSync(join(SRC, "lib/TimeSeriesChart.svelte"), "utf8");
    for (const keyword of ["CanvasText", "GrayText", "Highlight"]) {
      expect(chart).toContain(`systemColour("${keyword}")`);
    }
  });
  // Canvas and SVG colours are out of reach of the component colour check
  // above: the chart code names tokens and system colours, never a hex.
  it("the chart code names no hex colour", () => {
    for (const file of ["lib/TimeSeriesChart.svelte", "pages/Savings.svelte", "lib/utils/chart-style.ts"]) {
      const source = readFileSync(join(SRC, file), "utf8").replace(/\/\*[\s\S]*?\*\/|\/\/.*$/gm, "");
      expect(source.match(/#[0-9a-f]{3,8}\b/gi) ?? [], file).toEqual([]);
    }
  });
});

describe("level badges", () => {
  it("the one palette is defined once, globally, from tokens", () => {
    for (const cls of [".level-badge-error", ".level-badge-warning", ".level-badge-fatal", ".level-badge-info"]) {
      expect(css).toContain(cls);
    }
    expect(css).toMatch(/\.level-badge-fatal\s*\{[^}]*--ps-severity-fatal-bg/);
    expect(css).toMatch(/\.level-badge-info,\s*\.level-badge-debug/);
  });
  it("no page ships its own level colours", () => {
    // Logs shows the module's messages and the optimizer log alike.
    for (const page of ["Logs"]) {
      const src = readFileSync(join(SRC, "pages", `${page}.svelte`), "utf8");
      expect(src, page).toContain("level-badge");
      expect(src, page).not.toMatch(/#8b0000/);
    }
  });
});

// The shared notice: its text on its own background, and the leading rule
// that carries the state. The rule is a mark, not text, so it needs 3:1
// against the notice and against the page and card the notice sits on.
describe("notices", () => {
  const declared = (selector: string, property: string): string => {
    const block = new RegExp(`\\${selector}\\s*\\{([^}]*)\\}`).exec(css);
    const token = block && new RegExp(`(?:^|[;\\s])${property}:[^;]*var\\((--ps-[\\w-]+)\\)`).exec(block[1]);
    expect(token, `${selector} ${property} token`).not.toBeNull();
    return (token as RegExpExecArray)[1];
  };
  const background = declared(".notice", "background");
  const text = declared(".notice", "color");
  const variants = [".notice", ".notice-info", ".notice-warning", ".notice-error"];
  const rules = variants.map((v) => declared(v, v === ".notice" ? "border-inline-start" : "border-inline-start-color"));
  for (const scheme of ["light", "dark"] as const) {
    const t = tokens[scheme];
    it(`${scheme}: notice text and links pass AA on the notice`, () => {
      for (const fg of [text, "--ps-text-secondary", "--ps-primary"]) {
        expect(contrastRatio(t[fg], t[background]), `${fg} on ${background}`).toBeGreaterThanOrEqual(AA);
      }
    });
    it(`${scheme}: every notice's leading rule is visible on the notice and around it`, () => {
      for (const [i, rule] of rules.entries()) {
        for (const bg of [background, "--ps-bg", "--ps-surface"]) {
          expect(contrastRatio(t[rule], t[bg]), `${variants[i]} rule (${rule}) on ${bg}`).toBeGreaterThanOrEqual(3);
        }
      }
    });
  }
  it("never draws the rule in a status fill colour", () => {
    // The warning and success fills are too light to see on a light notice;
    // the rule uses the colours that pass as text.
    expect(rules).not.toContain("--ps-warning");
    expect(rules).not.toContain("--ps-success");
  });
});

// The health strip (a page's opening sentence) and the status dot. The
// strip's text sits on its own band; its leading rule and the dot are marks
// that repeat the state in colour, so they need 3:1 against what they sit on.
describe("health strip and status dot", () => {
  const declared = (selector: string, property: string): string => {
    const block = new RegExp(`\\${selector}\\s*\\{([^}]*)\\}`).exec(css);
    const token = block && new RegExp(`(?:^|[;\\s])${property}:[^;]*var\\((--ps-[\\w-]+)\\)`).exec(block[1]);
    expect(token, `${selector} ${property} token`).not.toBeNull();
    return (token as RegExpExecArray)[1];
  };
  const band = declared(".health-strip", "background");
  const text = declared(".health-strip", "color");
  const levels = [".health-strip", ".health-strip-ok", ".health-strip-info", ".health-strip-warning", ".health-strip-error"];
  const rules = levels.map((v) => declared(v, v === ".health-strip" ? "border-inline-start" : "border-inline-start-color"));
  const dotClasses = [".status-dot", ".status-dot-ok", ".status-dot-info", ".status-dot-warning", ".status-dot-error"];
  const dots = dotClasses.map((v) => declared(v, "background"));
  for (const scheme of ["light", "dark"] as const) {
    const t = tokens[scheme];
    it(`${scheme}: the sentence, its secondary line and a link pass AA on the strip`, () => {
      for (const fg of [text, "--ps-text-secondary", "--ps-primary"]) {
        expect(contrastRatio(t[fg], t[band]), `${fg} on ${band}`).toBeGreaterThanOrEqual(AA);
      }
    });
    it(`${scheme}: every level's leading rule is visible on the strip and on the page`, () => {
      for (const [i, rule] of rules.entries()) {
        for (const bg of [band, "--ps-bg"]) {
          expect(contrastRatio(t[rule], t[bg]), `${levels[i]} rule (${rule}) on ${bg}`).toBeGreaterThanOrEqual(3);
        }
      }
    });
    it(`${scheme}: every status dot is visible on the strip, the card and the muted card`, () => {
      const percent = MUTED_OPACITY[scheme] * 100;
      const muted = mix(t["--ps-bg-secondary"], percent, t["--ps-bg"]);
      for (const [i, dot] of dots.entries()) {
        for (const bg of [band, "--ps-surface"]) {
          expect(contrastRatio(t[dot], t[bg]), `${dotClasses[i]} (${dot}) on ${bg}`).toBeGreaterThanOrEqual(3);
        }
        expect(contrastRatio(mix(t[dot], percent, t["--ps-bg"]), muted), `${dotClasses[i]} on the muted card`).toBeGreaterThanOrEqual(3);
      }
    });
  }
  it("never draws a rule or a dot in a status fill colour", () => {
    for (const token of [...rules, ...dots]) {
      expect(token).not.toBe("--ps-warning");
      expect(token).not.toBe("--ps-success");
    }
  });
  it("the tile's figure is plain text at the hero size, never a link colour", () => {
    const value = /\.stat-tile-value\s*\{([^}]*)\}/.exec(css);
    expect(value).not.toBeNull();
    expect((value as RegExpExecArray)[1]).toContain("color: var(--ps-text);");
    expect((value as RegExpExecArray)[1]).toContain("font-size: var(--ps-type-hero-metric-size);");
    expect((value as RegExpExecArray)[1]).toContain("font-variant-numeric: tabular-nums;");
  });
  it("the card and the muted card are declared once, in the theme", () => {
    expect(css.match(/^\.card\s*\{/gm)).toHaveLength(1);
    expect(css.match(/^\.card-muted\s*\{/gm)).toHaveLength(1);
    const muted = /^\.card-muted\s*\{([^}]*)\}/m.exec(css);
    expect((muted as RegExpExecArray)[1]).toContain("dashed");
  });
});

// Forced colours replace author colours at paint time. The marks that
// survive are declared once, on state attributes and shared classes, so a
// page restyle cannot drop them (e2e/forced-colors.mock.spec.ts checks the
// painted result).
describe("forced colours", () => {
  it("has one block, in the theme, keyed on state and shared classes", () => {
    expect(css.match(/@media\s*\(forced-colors:\s*active\)/g)).toHaveLength(1);
    const block = css.slice(css.search(/@media\s*\(forced-colors:\s*active\)/));
    for (const selector of ['[aria-current="page"]', '[aria-selected="true"]', '[aria-pressed="true"]', ".bar-fill", ".status-dot", ".health-strip", ".card-muted", ".chart-swatch"]) {
      expect(block, selector).toContain(selector);
    }
  });
  it("no component declares its own forced-colours rules", () => {
    const own = svelteFiles(SRC)
      .filter((f) => /@media[^{]*forced-colors/.test(readFileSync(f, "utf8")))
      .map((f) => relative(SRC, f));
    expect(own).toEqual([]);
  });
});

// The savings split's stacked bar: each share is a .bar-fill with the part
// class of its share (SPLIT_PART), the same class its legend swatch takes.
// Each fill must stand out from the bar's track (which also shows as the gap
// between two shares) and from the card behind it, the muted per-host card
// included. Under forced colours each part has its own pattern.
describe("savings split bar", () => {
  const savings = readFileSync(join(SRC, "pages/Savings.svelte"), "utf8");
  const background = (source: string, selector: string): string => {
    const block = new RegExp(`(?<![\\w-])\\${selector}\\s*\\{([^}]*)\\}`).exec(source);
    const token = block && /background:\s*var\((--ps-[\w-]+)\)/.exec(block[1]);
    expect(token, `${selector} background token`).not.toBeNull();
    return (token as RegExpExecArray)[1];
  };
  const order = Object.values(SPLIT_PART).map((part) => `.${part}`);
  const fills = order.map((selector) => background(css, selector));
  const track = background(savings, ".split-bar");
  for (const scheme of ["light", "dark"] as const) {
    const t = tokens[scheme];
    it(`${scheme}: every share passes 4.5:1 on the track and the card`, () => {
      for (const [i, fill] of fills.entries()) {
        for (const bg of [track, "--ps-surface", "--ps-bg-secondary"]) {
          expect(contrastRatio(t[fill], t[bg]), `${order[i]} (${fill}) on ${bg}`).toBeGreaterThanOrEqual(AA);
        }
      }
    });
    it(`${scheme}: no share is drawn in the text colour, and no two share a fill`, () => {
      expect(fills).not.toContain("--ps-text");
      expect(new Set(fills.map((fill) => t[fill])).size).toBe(fills.length);
    });
  }
  it("separates two shares with a gap in the track colour", () => {
    expect(savings).toMatch(/\.split-bar\s*\{[^}]*\bgap:\s*[1-9]/);
  });
  it("draws every share and its swatch with the share's part class", () => {
    expect(savings).toMatch(/class="bar-fill \{SPLIT_PART\[seg\.key\]\}"/);
    expect(savings.match(/class="split-swatch \{SPLIT_PART\[s\.segments\[\d\]\.key\]\}"/g)).toHaveLength(3);
  });
  it("gives each part its own pattern under forced colours, outranking the plain mark rule", () => {
    const forced = /@media \(forced-colors: active\) \{([\s\S]*)\}\s*$/.exec(css)?.[1] ?? "";
    expect(forced).toMatch(/\.bar-fill[^{]*\{[^}]*forced-color-adjust:\s*none/);
    const ruleFor = (part: string) => {
      const rule = new RegExp(`span\\.${part}\\b[^{]*\\{([^}]*)\\}`).exec(forced);
      expect(rule, part).not.toBeNull();
      return (rule as RegExpExecArray)[1].replace(/\s+/g, " ");
    };
    const patterns = Object.values(SPLIT_PART).map((part) => /background:([^;]*)/.exec(ruleFor(part))?.[1].trim());
    expect(new Set(patterns).size).toBe(patterns.length);
    // The four bands and the four parts have four different patterns.
    const parts = ["part-1", "part-2", "part-3", "part-4"].map((part) => /background:([^;]*)/.exec(ruleFor(part))?.[1].trim());
    expect(new Set(parts).size).toBe(4);
    const bands = ["band-fast", "band-ok", "band-slow", "band-vslow"].map((band) => /background:([^;]*)/.exec(ruleFor(band))?.[1].trim());
    expect(new Set(bands).size).toBe(4);
    // The bands take the parts' patterns in the same order.
    expect(bands).toEqual(parts);
  });
});

describe("components", () => {
  const files = svelteFiles(SRC);
  const offenders = (pattern: RegExp) =>
    files.filter((f) => pattern.test(readFileSync(f, "utf8"))).map((f) => relative(SRC, f));

  it("never use the tertiary text colour", () => {
    expect(offenders(/--ps-text-tertiary/)).toEqual([]);
  });
  it("never use the warning or success colour as a text colour", () => {
    expect(offenders(/(^|[^-])color:\s*var\(--ps-(warning|success)\)/m)).toEqual([]);
  });
  it("never put white text on a status colour, whichever property comes first", () => {
    const whiteOnStatus = (css: string) =>
      [...css.matchAll(/\{([^{}]*)\}/g)].some(
        ([, block]) =>
          /(^|[^-])color:\s*#fff(fff)?\s*;/m.test(block) &&
          /background(-color)?:\s*var\(--ps-(error|success|warning)\)/.test(block),
      );
    expect(files.filter((f) => whiteOnStatus(readFileSync(f, "utf8"))).map((f) => relative(SRC, f))).toEqual([]);
  });
  it("never hard-code a hex colour as a text colour: it must go through a theme token", () => {
    expect(offenders(/(^|[^-])color:\s*#[0-9a-fA-F]{3,8}\b/m)).toEqual([]);
  });
  it("never hard-code a hex colour as a background colour: it must go through a theme token", () => {
    expect(offenders(/(^|[^-])background(-color)?:\s*#[0-9a-fA-F]{3,8}\b/m)).toEqual([]);
  });
  it("gives every tinted badge the plain text colour, its tint mixed over the card", () => {
    // Binds the theme's tint classes to the pairings BADGE_TINTS checks above.
    for (const cls of BADGE_CLASSES) {
      const block = new RegExp(`^\\.${cls}\\s*\\{([^}]*)\\}`, "m").exec(css);
      expect(block, cls).not.toBeNull();
      const body = (block as RegExpExecArray)[1];
      expect(body, cls).toContain("color: var(--ps-text);");
      expect(body, cls).toContain(`color-mix(in srgb, var(${BADGE_TINTS[cls]}) 12%, var(--ps-surface))`);
    }
    // The badge components declare no colours of their own: they pick a tint.
    for (const file of ["lib/FormatBadge.svelte", "lib/QualityBadge.svelte", "lib/ContentClassBadge.svelte"]) {
      const source = readFileSync(join(SRC, file), "utf8");
      expect(source, file).toMatch(/badge-tint-/);
      const style = /<style[^>]*>([\s\S]*?)<\/style>/.exec(source)?.[1] ?? "";
      expect(style, file).not.toMatch(/color-mix|(^|[^-])color:|border-color:/m);
    }
  });
});
