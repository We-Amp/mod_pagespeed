<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2026 We-Amp B.V.
-->

<script lang="ts">
  // The HTML cache page's "How quickly pages were answered": the exact share
  // of pages ready in under 100 ms leads, then speed bands per outcome and
  // visitor class, then the distributions as strips on one log axis and the
  // same figures as a table with a percentile ladder. The two outcome rows
  // hold different pages, so nothing here compares one page with and without
  // the cache. The page reads the histograms and picks the time range; this
  // card draws the distributions it is given.
  import { formatCount, formatCountOf, formatShare } from "$lib/utils/format";
  import {
    BAND_COUNT_MIN,
    BAND_SHARE_MIN,
    HTML_CACHE_LATENCY_TEXT as text,
    LATENCY_HISTOGRAMS as H,
    MS,
    formatMicros,
    formatPercentile,
    latencyLead,
    latencyPercentiles,
    sampleCount,
    shareUnder,
    speedBands,
    type LatencyPercentile,
    type LatencySample,
    type LatencySamples,
    type LatencyShare,
    type SpeedBands,
  } from "$lib/utils/html-cache-latency";
  import { OUTCOME_PARTS } from "$lib/utils/html-cache-outcomes";
  import { LATENCY_AXIS, axisX, tickLabel, type DistributionStrip } from "$lib/utils/log-bins";
  import DistributionStrips from "$lib/DistributionStrips.svelte";
  import PercentileLadder from "$lib/PercentileLadder.svelte";
  import { scrollRegion } from "$lib/utils/scroll-region";

  let {
    samples,
    agentsLabel,
    timeRange,
    range = "all",
    stale = false,
  }: {
    samples: LatencySamples | null;
    /** The agents' class name as the page shows it. */
    agentsLabel: string;
    /** The time range the figures cover ("since the web server started"). */
    timeRange: string;
    /** The page's time range toggle: the card names it, and while the window has no samples it says it is collecting them. */
    range?: "all" | "window";
    stale?: boolean;
  } = $props();

  const [SERVED, MISS, INELIGIBLE, UNCACHED] = OUTCOME_PARTS.map((p) => p.label);
  const BAND_CLS = ["band-fast", "band-ok", "band-slow", "band-vslow"] as const;
  // Under 640 px the strips and the table start closed: the bands lead.
  const wide = typeof matchMedia === "function" ? matchMedia("(min-width: 640px)").matches : true;

  const get = (name: string): LatencySample | undefined => samples?.get(name);
  const sa = $derived(get(H.servedAgent));
  const so = $derived(get(H.servedOther));
  const ma = $derived(get(H.missAgent));
  const mo = $derived(get(H.missOther));
  const total = $derived(
    [H.servedAgent, H.servedOther, H.missAgent, H.missOther, H.ineligible, H.uncached, H.markdown].reduce((sum, h) => sum + sampleCount(get(h)), 0),
  );
  const lead = $derived(latencyLead(shareUnder([sa, so], 100 * MS), shareUnder([ma, mo], 100 * MS)));

  interface BandRow {
    key: string;
    label: string;
    bands: SpeedBands;
  }
  const bandGroups = $derived(
    [
      { key: "served", label: SERVED, of: [sa, so] },
      { key: "miss", label: MISS, of: [ma, mo] },
    ].map((g) => ({
      key: g.key,
      label: g.label,
      rows: [
        { key: "all", label: text.all, bands: speedBands(g.of) },
        { key: "agents", label: agentsLabel, bands: speedBands(g.of[0]) },
        { key: "others", label: text.others, bands: speedBands(g.of[1]) },
      ] as BandRow[],
    })),
  );

  const strip = (key: string, label: string, name: string, h: LatencySample | undefined, cls: string): DistributionStrip => ({
    key,
    label,
    name,
    histogram: h ?? { buckets: [], min: null, max: null },
    unit: "us",
    cls,
  });
  const panels = $derived([
    {
      key: "agents",
      heading: agentsLabel,
      strips: [strip("served-agents", SERVED, `${SERVED}, ${agentsLabel}`, sa, "part-1"), strip("miss-agents", MISS, `${MISS}, ${agentsLabel}`, ma, "part-2")],
    },
    {
      key: "others",
      heading: text.others,
      strips: [strip("served-others", SERVED, `${SERVED}, ${text.others}`, so, "part-1"), strip("miss-others", MISS, `${MISS}, ${text.others}`, mo, "part-2")],
    },
  ]);
  const closed = $derived([
    strip("ineligible", INELIGIBLE, INELIGIBLE, get(H.ineligible), "part-neutral"),
    strip("uncached", UNCACHED, UNCACHED, get(H.uncached), "part-neutral"),
  ]);

  interface TwinRow {
    key: string;
    label: string;
    note?: string;
    sample: LatencySample | undefined;
    cls: string;
  }
  const twin = $derived([
    {
      key: "agents",
      label: agentsLabel,
      rows: [
        { key: "served-agents", label: SERVED, sample: sa, cls: "part-1" },
        { key: "miss-agents", label: MISS, sample: ma, cls: "part-2" },
      ] as TwinRow[],
    },
    {
      key: "others",
      label: text.others,
      rows: [
        { key: "served-others", label: SERVED, sample: so, cls: "part-1" },
        { key: "miss-others", label: MISS, sample: mo, cls: "part-2" },
      ] as TwinRow[],
    },
    {
      key: "not-handled",
      label: text.notHandled,
      rows: [
        { key: "ineligible", label: INELIGIBLE, sample: get(H.ineligible), cls: "part-neutral" },
        { key: "uncached", label: UNCACHED, sample: get(H.uncached), cls: "part-neutral" },
        ...(sampleCount(get(H.markdown)) > 0
          ? [{ key: "markdown", label: text.markdown, note: text.markdownNote, sample: get(H.markdown), cls: "part-neutral" }]
          : []),
      ] as TwinRow[],
    },
  ]);

  /** A band cell: the share from BAND_SHARE_MIN pages; below, the count of the whole ("32 of 32"). */
  const bandCell = (s: LatencyShare) =>
    s.whole >= BAND_SHARE_MIN ? formatShare(s.percent) : `${formatCount(s.part)} of ${formatCount(s.whole)}`;
  const valueOf = (ps: LatencyPercentile[], p: number) => ps.find((x) => x.p === p)?.value ?? null;
</script>

{#snippet percentile(c: LatencyPercentile)}
  {#if c.cell.kind === "value"}
    <td class="num">{formatPercentile(c.cell.value)}</td>
  {:else if c.cell.kind === "under"}
    <td class="num coarse" title="In the bucket from 0 to {formatMicros(c.cell.limit)}: no finer value can be read">{text.under} {formatMicros(c.cell.limit)}</td>
  {:else if c.cell.kind === "range"}
    <td class="num coarse" title="In the bucket from {formatMicros(c.cell.start)} to {formatMicros(c.cell.limit)}: no finer value can be read">{formatMicros(c.cell.start)}–{formatMicros(c.cell.limit)}</td>
  {:else if c.cell.kind === "over"}
    <td class="num coarse" title="In the open top bucket: no finer value can be read">{text.over} {formatMicros(c.cell.start)}</td>
  {:else}
    <td class="num" title={text.tooFewFor(c.p)}>—</td>
  {/if}
{/snippet}

{#snippet bandBar(b: SpeedBands)}
  <span class="band-bar" aria-hidden="true" data-chart="bands">
    {#each b.counts as c, i (i)}
      {#if c > 0}<span class="bar-fill {BAND_CLS[i]}" style:flex-grow={c} data-band={i}></span>{/if}
    {/each}
  </span>
{/snippet}

<section class="daemon-section latency-card" aria-labelledby="html-cache-latency-heading" data-testid="html-cache-latency" data-window={timeRange} data-source="module">
  <h2 class="section-title" id="html-cache-latency-heading">{text.heading}</h2>
  <p class="note range-mark" data-testid="latency-range">{range === "window" ? text.viewWindow : text.viewAll}</p>
  {#if stale}<p class="note" role="status" data-testid="html-cache-latency-stale">{text.stale}</p>{/if}
  {#if samples === null || total === 0}
    <p class="note" data-testid="latency-empty">{range === "window" ? text.collecting : `${text.noSamples}.`}</p>
  {:else}
    <p class="latency-lead" data-testid="latency-lead">{lead ?? text.tooFew}</p>
    <ul class="band-legend" aria-hidden="true">
      {#each text.bands as name, i (name)}<li><span class="swatch {BAND_CLS[i]}"></span>{name}</li>{/each}
    </ul>
    <div class="fit-frame" use:scrollRegion={text.bandsCaption}>
    <table class="data-inline bands-table stack-table" data-testid="latency-bands">
      <caption class="visually-hidden">{text.bandsCaption}</caption>
      <thead>
        <tr>
          <th scope="col">{text.whoAsked}</th>
          <th scope="col" class="bar-col"><span class="visually-hidden">{text.bands.join(", ")}</span></th>
          <th scope="col" class="num">{text.under10}</th>
          <th scope="col" class="num">{text.under100}</th>
          <th scope="col" class="num">{text.over1s}</th>
          <th scope="col" class="num">{text.pages}</th>
        </tr>
      </thead>
      {#each bandGroups as g (g.key)}
        <tbody>
          <tr class="group-row"><th scope="rowgroup" colspan="6">{g.label}</th></tr>
          {#each g.rows as r (r.key)}
            {@const b = r.bands}
            <tr data-testid="latency-band-{g.key}-{r.key}" class:total-row={r.key === "all"}>
              <th scope="row">{r.label}{#if b.n >= BAND_SHARE_MIN}<span class="phone-bar">{@render bandBar(b)}</span>{/if}</th>
              {#if b.n < BAND_COUNT_MIN}
                <td class="num muted" colspan="5">{formatCountOf(b.n, "page", "pages")}</td>
              {:else}
                <td class="bar-col">{#if b.n >= BAND_SHARE_MIN}{@render bandBar(b)}{/if}</td>
                <td class="num" data-label={text.under10}>{bandCell(b.under10)}</td>
                <td class="num" data-label={text.under100}>{bandCell(b.under100)}</td>
                <td class="num" data-label={text.over1s}>{formatCount(b.over1s)}</td>
                <td class="num" data-label={text.pages}>{formatCount(b.n)}</td>
              {/if}
            </tr>
          {/each}
        </tbody>
      {/each}
    </table>
    </div>
    <p class="note" data-testid="latency-span">{text.span}</p>

    <details class="latency-block" open={wide} data-testid="latency-strips">
      <summary>{text.stripsHeading}</summary>
      <p class="note">{text.stripsIntro}</p>
      <div class="strip-grid">
        {#each panels as p (p.key)}
          <DistributionStrips strips={p.strips} heading={p.heading} describedby="html-cache-latency-table" testid="latency-strips-{p.key}" />
        {/each}
      </div>
      <p class="note">{text.stripsNote} {text.marksKey}.</p>
      <details class="latency-block" data-testid="latency-not-handled">
        <summary>{text.notHandled}</summary>
        <div class="strip-grid">
          {#each closed as s (s.key)}
            <DistributionStrips strips={[s]} describedby="html-cache-latency-table" testid="latency-strips-{s.key}" />
          {/each}
        </div>
      </details>
    </details>

    <details class="latency-block" open={wide} data-testid="latency-twin">
      <summary>{text.twinHeading}</summary>
      <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
      <div class="table-frame" role="region" aria-label={text.twinHeading} tabindex="0">
        <table class="data-inline twin-table" id="html-cache-latency-table" data-testid="html-cache-latency-table">
          <caption class="visually-hidden">{text.heading}: {text.twinHeading}</caption>
          <thead>
            <tr>
              <th scope="col">{text.outcome}</th>
              <th scope="col" class="num">{text.pages}</th>
              <th scope="col" class="ladder-col"><span class="visually-hidden">{text.ladder}</span><span class="ladder-ticks" aria-hidden="true">{#each LATENCY_AXIS.gridUs as g (g)}<span style:left="{axisX(g, LATENCY_AXIS) * 100}%">{tickLabel(g)}</span>{/each}</span></th>
              <th scope="col" class="num">p50</th>
              <th scope="col" class="num">p90</th>
              <th scope="col" class="num">p99</th>
              <th scope="col" class="num">{text.under10}</th>
              <th scope="col" class="num">{text.under100}</th>
            </tr>
          </thead>
          {#each twin as g (g.key)}
            <tbody>
              <tr class="group-row"><th scope="rowgroup" colspan="8">{g.label}</th></tr>
              {#each g.rows as r (r.key)}
                {@const n = sampleCount(r.sample)}
                {@const ps = latencyPercentiles(r.sample)}
                <tr data-testid="latency-row-{r.key}">
                  <th scope="row">{r.label}{#if r.note}<span class="row-note">{r.note}</span>{/if}</th>
                  <td class="num">{formatCount(n)}</td>
                  {#if n === 0}
                    <td class="num muted" colspan="6">{text.noSamples}</td>
                  {:else}
                    <td class="ladder-col" aria-hidden="true"><PercentileLadder p50={valueOf(ps, 50)} p90={valueOf(ps, 90)} p99={valueOf(ps, 99)} cls={r.cls} /></td>
                    {#each ps as c (c.p)}{@render percentile(c)}{/each}
                    {#if n < BAND_COUNT_MIN}
                      <td class="num" title={text.tooFewBands}>—</td>
                      <td class="num" title={text.tooFewBands}>—</td>
                    {:else}
                      <td class="num">{bandCell(shareUnder(r.sample, 10 * MS))}</td>
                      <td class="num">{bandCell(shareUnder(r.sample, 100 * MS))}</td>
                    {/if}
                  {/if}
                </tr>
              {/each}
            </tbody>
          {/each}
        </table>
      </div>
      <p class="note">{text.ladderLegend}</p>
    </details>
  {/if}
</section>

<style>
  .latency-lead {
    margin: 0 0 var(--ps-space-sm);
    font-size: var(--ps-font-size-lg, 1.125rem);
    max-width: 46rem;
  }
  .band-legend {
    display: flex;
    flex-wrap: wrap;
    gap: var(--ps-space-xs) var(--ps-space-md);
    margin: 0 0 var(--ps-space-xs);
    padding: 0;
    list-style: none;
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
  .swatch {
    display: inline-block;
    width: 0.75em;
    height: 0.75em;
    margin-right: var(--ps-space-xs);
    border-radius: 2px;
    vertical-align: baseline;
  }
  .bands-table,
  .twin-table {
    width: 100%;
  }
  .bands-table .num,
  .twin-table .num {
    white-space: nowrap;
  }
  /* A row's name keeps room for two or three words a line. */
  .bands-table tbody th[scope="row"] {
    min-width: 8rem;
  }
  /* Scrolls sideways inside itself on the narrowest screens, never the page. */
  .fit-frame {
    width: 0;
    min-width: 100%;
    overflow-x: auto;
  }
  .bands-table th[scope="row"],
  .twin-table th[scope="row"] {
    font-weight: normal;
    text-align: left;
    white-space: normal;
  }
  .total-row th[scope="row"],
  .total-row td {
    font-weight: 600;
  }
  .group-row th {
    padding-top: var(--ps-space-sm);
    font-size: var(--ps-font-size-xs);
    font-weight: 600;
    color: var(--ps-text-secondary);
    text-align: left;
  }
  .bar-col {
    width: 45%;
    min-width: 8rem;
  }
  /* The track shows in the gaps, so the bands read apart in any palette. */
  .band-bar {
    display: flex;
    gap: 2px;
    height: 14px;
    border-radius: var(--ps-border-radius);
    overflow: hidden;
    background: var(--ps-surface);
  }
  .band-bar > :global(.bar-fill) {
    flex-basis: 0;
    min-width: 3px;
  }
  .phone-bar {
    display: none;
  }
  .muted {
    color: var(--ps-text-secondary);
  }
  .coarse {
    color: var(--ps-text-secondary);
  }
  .row-note {
    display: block;
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
  .latency-block {
    margin-top: var(--ps-space-md);
  }
  .latency-block > summary {
    cursor: pointer;
    font-weight: 600;
  }
  .latency-block > :global(* + *) {
    margin-top: var(--ps-space-sm);
  }
  /* One grid for the open and the closed rows: a column has one width, so a time has one x. */
  .strip-grid {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(15rem, 1fr));
    gap: var(--ps-space-md) var(--ps-space-lg);
  }
  /* Wide enough that its four tick labels stand apart. */
  .ladder-col {
    width: 13rem;
    min-width: 13rem;
  }
  .ladder-ticks {
    position: relative;
    display: block;
    height: 1.1rem;
    font-size: var(--ps-font-size-xs);
    font-weight: normal;
    color: var(--ps-text-secondary);
    white-space: nowrap;
  }
  .ladder-ticks > span {
    position: absolute;
    transform: translateX(-50%);
  }
  .range-mark {
    margin: 0 0 var(--ps-space-xs);
  }
  @media (max-width: 639px) {
    .bands-table .bar-col {
      display: none;
    }
    /* A phone stacks each row: its name (and bar) on a line of its own, then
       its figures as name and value pairs, so every figure is on screen. */
    .stack-table,
    .stack-table tbody {
      display: block;
    }
    .stack-table thead {
      position: absolute;
      width: 1px;
      height: 1px;
      overflow: hidden;
      clip-path: inset(50%);
      white-space: nowrap;
    }
    .stack-table tbody tr {
      display: flex;
      flex-wrap: wrap;
      gap: 0 var(--ps-space-md);
      padding: var(--ps-space-xs) 0;
    }
    .stack-table tbody th {
      display: block;
      flex: 1 0 100%;
      min-width: 0;
    }
    .stack-table.bands-table tbody th[scope="row"] {
      min-width: 0;
    }
    .stack-table td.num {
      display: flex;
      flex-direction: column;
      text-align: left;
      padding-left: 0;
    }
    .stack-table td[data-label]::before {
      content: attr(data-label);
      content: attr(data-label) / "";
      font-size: var(--ps-font-size-xs);
      font-weight: normal;
      color: var(--ps-text-secondary);
    }
    .bands-table th,
    .bands-table td {
      padding-right: var(--ps-space-sm);
    }
    .phone-bar {
      display: block;
      margin-top: 2px;
    }
    .ladder-ticks {
      display: none;
    }
  }
</style>
