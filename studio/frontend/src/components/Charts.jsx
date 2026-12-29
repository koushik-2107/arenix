import { memo, useId, useState } from 'react';

function smoothPath(pts) {
  if (pts.length === 0) return '';
  if (pts.length === 1) return `M${pts[0].x.toFixed(1)},${pts[0].y.toFixed(1)}`;
  let d = `M${pts[0].x.toFixed(1)},${pts[0].y.toFixed(1)}`;
  for (let i = 0; i < pts.length - 1; i++) {
    const p0 = pts[Math.max(0, i - 1)];
    const p1 = pts[i];
    const p2 = pts[i + 1];
    const p3 = pts[Math.min(pts.length - 1, i + 2)];
    const cp1x = p1.x + (p2.x - p0.x) / 6;
    const loY = Math.min(p1.y, p2.y);
    const hiY = Math.max(p1.y, p2.y);
    const cp1y = Math.max(loY, Math.min(hiY, p1.y + (p2.y - p0.y) / 6));
    const cp2x = p2.x - (p3.x - p1.x) / 6;
    const cp2y = Math.max(loY, Math.min(hiY, p2.y - (p3.y - p1.y) / 6));
    d += ` C${cp1x.toFixed(1)},${cp1y.toFixed(1)} ${cp2x.toFixed(1)},${cp2y.toFixed(1)} ${p2.x.toFixed(1)},${p2.y.toFixed(1)}`;
  }
  return d;
}

function niceAxisMax(raw) {
  const minVal = Math.max(4, raw);
  const rawStep = minVal / 4;
  const pow = Math.pow(10, Math.floor(Math.log10(rawStep)));
  const norm = rawStep / pow;
  let step;
  if (norm <= 1) step = 1;
  else if (norm <= 2) step = 2;
  else if (norm <= 2.5) step = 2.5;
  else if (norm <= 5) step = 5;
  else step = 10;
  return step * pow * 4;
}

export const MiniSpark = memo(function MiniSpark({ values, color = 'var(--series-1)', max = null }) {
  const gradId = useId();
  const w = 160;
  const h = 36;
  if (!values || values.length < 2) {
    return (
      <svg viewBox={`0 0 ${w} ${h}`} className="w-full h-9 opacity-30" aria-hidden="true">
        <line x1="0" y1={h - 6} x2={w} y2={h - 6} stroke={color} strokeWidth="1.5" strokeDasharray="3 4" />
      </svg>
    );
  }
  const hi = max !== null ? Math.max(max, ...values, 1) : Math.max(...values, 1);
  const lo = Math.min(...values, 0);
  const span = Math.max(1, hi - lo);
  const pts = values.map((v, i) => ({
    x: (i / (values.length - 1)) * w,
    y: h - 4 - ((v - lo) / span) * (h - 9),
  }));
  const d = smoothPath(pts);
  const area = `${d} L${w},${h} L0,${h} Z`;
  return (
    <svg viewBox={`0 0 ${w} ${h}`} className="w-full h-9 block" preserveAspectRatio="none" aria-hidden="true">
      <defs>
        <linearGradient id={gradId} x1="0" y1="0" x2="0" y2="1">
          <stop offset="0%" stopColor={color} stopOpacity="0.22" />
          <stop offset="100%" stopColor={color} stopOpacity="0" />
        </linearGradient>
      </defs>
      <path d={area} fill={`url(#${gradId})`} />
      <path d={d} fill="none" stroke={color} strokeWidth="1.8" strokeLinecap="round" vectorEffect="non-scaling-stroke" />
    </svg>
  );
});

export const SmoothAreaChart = memo(function SmoothAreaChart({
  points,
  series,
  yMax = null,
  unit = '',
  ariaLabel,
}) {
  const uid = useId();
  const [hoverIdx, setHoverIdx] = useState(null);

  const w = 640;
  const h = 216;
  const padL = 44;
  const padR = 14;
  const padT = 16;
  const padB = 26;
  const innerW = w - padL - padR;
  const innerH = h - padT - padB;

  const rawMax =
    yMax !== null
      ? yMax
      : Math.max(10, ...points.flatMap((p) => series.map((s) => Number(p[s.key] || 0))));
  const niceMax = yMax !== null ? yMax : niceAxisMax(rawMax);

  const getPts = (key) =>
    points.map((p, i) => ({
      x: padL + (points.length > 1 ? (i / (points.length - 1)) * innerW : innerW),
      y: padT + innerH - (Math.min(niceMax, Math.max(0, Number(p[key] || 0))) / niceMax) * innerH,
    }));

  const activeIdx = hoverIdx !== null && points[hoverIdx] ? hoverIdx : points.length > 0 ? points.length - 1 : null;
  const activePt = activeIdx !== null ? points[activeIdx] : null;
  const activeX =
    activeIdx !== null && points.length > 1 ? padL + (activeIdx / (points.length - 1)) * innerW : null;

  return (
    <div className="space-y-3">
      <div className="flex flex-wrap items-center justify-between gap-2 text-xs">
        <div className="flex flex-wrap items-center gap-4">
          {series.map((s) => (
            <div key={s.key} className="inline-flex items-center gap-2">
              <span className="w-2 h-2 rounded-full" style={{ backgroundColor: s.color }} />
              <span className="text-[var(--ink-2)]">{s.label}</span>
              <span className="font-semibold font-mono tabular-nums text-[var(--ink)]">
                {activePt ? `${Number(activePt[s.key] || 0).toFixed(s.decimals ?? 1)}${unit}` : '—'}
              </span>
            </div>
          ))}
        </div>
        <span className="text-[11px] font-mono tabular-nums text-[var(--ink-3)]">
          {activePt ? (hoverIdx !== null ? `Sample #${activeIdx + 1}` : 'Latest reading') : 'Waiting…'}
        </span>
      </div>

      <svg
        viewBox={`0 0 ${w} ${h}`}
        className="w-full h-auto block select-none"
        role="img"
        aria-label={ariaLabel}
        onMouseLeave={() => setHoverIdx(null)}
        onMouseMove={(e) => {
          if (points.length < 2) return;
          const rect = e.currentTarget.getBoundingClientRect();
          const relX = ((e.clientX - rect.left) / rect.width) * w - padL;
          const t = Math.max(0, Math.min(1, relX / innerW));
          setHoverIdx(Math.round(t * (points.length - 1)));
        }}
      >
        <defs>
          {series.map((s, si) => (
            <linearGradient key={s.key} id={`${uid}-g-${si}`} x1="0" y1="0" x2="0" y2="1">
              <stop offset="0%" stopColor={s.color} stopOpacity={s.area ? '0.18' : '0'} />
              <stop offset="100%" stopColor={s.color} stopOpacity="0" />
            </linearGradient>
          ))}
        </defs>

        {[0, 0.25, 0.5, 0.75, 1].map((t) => {
          const val = niceMax * t;
          const y = padT + innerH - t * innerH;
          return (
            <g key={t}>
              <line
                x1={padL}
                y1={y}
                x2={w - padR}
                y2={y}
                stroke="var(--grid)"
                strokeWidth="1"
                strokeDasharray={t === 0 ? undefined : '3 4'}
              />
              <text
                x={padL - 9}
                y={y + 3.5}
                textAnchor="end"
                fontSize="10"
                fill="var(--ink-3)"
                className="font-mono tabular-nums"
              >
                {val.toFixed(0)}
                {unit}
              </text>
            </g>
          );
        })}

        {points.length >= 2 ? (
          <>
            {series.map((s, si) => {
              const pts = getPts(s.key);
              const d = smoothPath(pts);
              const area = `${d} L${pts[pts.length - 1].x.toFixed(1)},${padT + innerH} L${pts[0].x.toFixed(1)},${padT + innerH} Z`;
              return (
                <g key={s.key}>
                  {s.area && <path d={area} fill={`url(#${uid}-g-${si})`} />}
                  <path
                    d={d}
                    fill="none"
                    stroke={s.color}
                    strokeWidth={s.dashed ? '1.75' : '2.25'}
                    strokeDasharray={s.dashed ? '4 4' : undefined}
                    strokeLinecap="round"
                  />
                </g>
              );
            })}

            {activeX !== null && (
              <line
                x1={activeX}
                y1={padT}
                x2={activeX}
                y2={padT + innerH}
                stroke="var(--ring-strong)"
                strokeWidth="1"
                strokeDasharray="2 3"
              />
            )}

            {activeIdx !== null &&
              series.map((s) => {
                const pt = getPts(s.key)[activeIdx];
                if (!pt) return null;
                return (
                  <g key={`${s.key}-dot`}>
                    <circle cx={pt.x} cy={pt.y} r="5.5" fill={s.color} fillOpacity="0.18" />
                    <circle cx={pt.x} cy={pt.y} r="3.2" fill={s.color} stroke="var(--surface)" strokeWidth="1.5" />
                  </g>
                );
              })}
          </>
        ) : (
          <text
            x={padL + innerW / 2}
            y={padT + innerH / 2}
            textAnchor="middle"
            fontSize="12"
            fill="var(--ink-3)"
          >
            Collecting live samples…
          </text>
        )}
      </svg>
    </div>
  );
});

export const ModernBarChart = memo(function ModernBarChart({ workloads }) {
  const [hovered, setHovered] = useState(null);
  if (!workloads || workloads.length === 0) {
    return (
      <div className="py-16 text-center rounded-xl bg-[var(--surface-muted)]/60">
        <p className="text-sm font-semibold text-[var(--ink)]">No benchmark data yet</p>
        <p className="text-xs text-[var(--ink-3)] mt-1">
          Choose a workload and click <strong>Run benchmark</strong> to measure real latencies.
        </p>
      </div>
    );
  }

  const w = 940;
  const h = 264;
  const padL = 52;
  const padR = 16;
  const padT = 24;
  const padB = 46;
  const innerW = w - padL - padR;
  const innerH = h - padT - padB;
  const maxVal = Math.max(
    5,
    ...workloads.flatMap((x) => [x.arenix_median_ns || 0, x.pmr_median_ns || 0, x.malloc_median_ns || 0])
  );
  const niceMax = niceAxisMax(maxVal);
  const groupW = innerW / workloads.length;
  const barW = Math.min(30, groupW / 4.1);

  const shortNames = {
    a: 'Allocation',
    b: 'Short-Lived',
    c: 'Mixed / Align',
    d: 'Bulk Reset',
    e: 'Checkpoint',
    f: 'Growth',
  };

  return (
    <div className="space-y-4">
      <div className="flex flex-wrap items-center justify-between gap-3">
        <div className="flex flex-wrap items-center gap-5 text-xs text-[var(--ink-2)]">
          <span className="inline-flex items-center gap-2 font-medium">
            <span className="w-2.5 h-2.5 rounded-full bg-[var(--series-1)]" />
            Arenix <span className="text-[var(--ink-3)] font-normal">(lower is faster)</span>
          </span>
          <span className="inline-flex items-center gap-2 font-medium">
            <span className="w-2.5 h-2.5 rounded-full bg-[var(--series-2)]" />
            std::pmr
          </span>
          <span className="inline-flex items-center gap-2 font-medium">
            <span className="w-2.5 h-2.5 rounded-full bg-[var(--series-3)]" />
            malloc + free
          </span>
        </div>

        {hovered && (
          <div className="inline-flex flex-wrap items-center gap-3 text-[11.5px] font-mono tabular-nums px-3 py-1 rounded-full bg-[var(--surface-muted)] text-[var(--ink)]">
            <span className="font-sans font-semibold">WL-{hovered.id.toUpperCase()}</span>
            <span className="text-[var(--accent-ink)] font-semibold">{Number(hovered.arenix_median_ns).toFixed(2)} ns</span>
            <span className="text-[var(--ink-2)]">{Number(hovered.pmr_median_ns).toFixed(2)} ns pmr</span>
            <span className="text-[var(--ink-2)]">{Number(hovered.malloc_median_ns).toFixed(2)} ns malloc</span>
          </div>
        )}
      </div>

      <div className="overflow-x-auto no-scrollbar">
      <svg
        viewBox={`0 0 ${w} ${h}`}
        className="w-full min-w-[580px] h-auto block"
        role="img"
        aria-label="Benchmark latency comparison chart"
        onMouseLeave={() => setHovered(null)}
      >
        {[0, 0.25, 0.5, 0.75, 1].map((t) => {
          const val = niceMax * t;
          const y = padT + innerH - t * innerH;
          return (
            <g key={t}>
              <line
                x1={padL}
                y1={y}
                x2={w - padR}
                y2={y}
                stroke="var(--grid)"
                strokeWidth="1"
                strokeDasharray={t === 0 ? undefined : '3 4'}
              />
              <text
                x={padL - 9}
                y={y + 3.5}
                textAnchor="end"
                fontSize="10.5"
                fill="var(--ink-3)"
                className="font-mono tabular-nums"
              >
                {val.toFixed(0)} ns
              </text>
            </g>
          );
        })}

        {workloads.map((wl, idx) => {
          const gx = padL + idx * groupW + groupW / 2;
          const dim = hovered && hovered.id !== wl.id;
          const series = [
            { key: 'arenix', val: wl.arenix_median_ns, color: 'var(--series-1)' },
            { key: 'pmr', val: wl.pmr_median_ns, color: 'var(--series-2)' },
            { key: 'malloc', val: wl.malloc_median_ns, color: 'var(--series-3)' },
          ];
          return (
            <g
              key={wl.id}
              onMouseEnter={() => setHovered(wl)}
              className="cursor-pointer"
              style={{ opacity: dim ? 0.35 : 1, transition: 'opacity 150ms ease' }}
            >
              {series.map((s, si) => {
                const bh = Math.max(4, (s.val / niceMax) * innerH);
                const bx = gx + (si - 1.5) * (barW + 4) + 2;
                const by = padT + innerH - bh;
                return (
                  <g key={s.key}>
                    <rect x={bx} y={by} width={barW} height={bh} rx="4" fill={s.color} />
                    <text
                      x={bx + barW / 2}
                      y={by - 6}
                      textAnchor="middle"
                      fontSize="9.5"
                      fontWeight="500"
                      fill="var(--ink-3)"
                      className="font-mono tabular-nums"
                    >
                      {Number(s.val).toFixed(1)}
                    </text>
                  </g>
                );
              })}
              <text x={gx} y={h - 24} textAnchor="middle" fontSize="11.5" fontWeight="600" fill="var(--ink)">
                WL-{wl.id.toUpperCase()}
              </text>
              <text x={gx} y={h - 9} textAnchor="middle" fontSize="10.5" fill="var(--ink-3)">
                {shortNames[String(wl.id).toLowerCase()] || wl.name.slice(0, 14)}
              </text>
            </g>
          );
        })}
      </svg>
      </div>
    </div>
  );
});

export const ScalingChart = memo(function ScalingChart({ scaling }) {
  if (!scaling || scaling.length === 0) {
    return (
      <div className="py-10 text-center rounded-xl bg-[var(--surface-muted)]/60">
        <p className="text-sm font-semibold text-[var(--ink)]">No multi-core scaling data yet</p>
        <p className="text-xs text-[var(--ink-3)] mt-1">
          Run <strong>All (A–G)</strong> or <strong>G · Multi-Core</strong> to measure <code>ThreadLocalRegion</code> scaling.
        </p>
      </div>
    );
  }

  const w = 820;
  const h = 232;
  const padL = 62;
  const padR = 20;
  const padT = 22;
  const padB = 44;
  const innerW = w - padL - padR;
  const innerH = h - padT - padB;
  const maxOps = niceAxisMax(
    Math.max(100, ...scaling.flatMap((p) => [p.arenix_m_ops || 0, p.malloc_m_ops || 0]))
  );
  const groupW = innerW / scaling.length;
  const barW = Math.min(46, groupW / 3.2);

  return (
    <div className="space-y-3">
      <div className="flex flex-wrap items-center gap-5 text-xs text-[var(--ink-2)]">
        <span className="inline-flex items-center gap-2 font-medium">
          <span className="w-2.5 h-2.5 rounded-full bg-[var(--series-1)]" />
          ThreadLocalRegion <span className="text-[var(--ink-3)] font-normal">(M allocs/s, higher is better)</span>
        </span>
        <span className="inline-flex items-center gap-2 font-medium">
          <span className="w-2.5 h-2.5 rounded-full bg-[var(--series-3)]" />
          malloc + free
        </span>
      </div>

      <div className="overflow-x-auto no-scrollbar">
        <svg viewBox={`0 0 ${w} ${h}`} className="w-full min-w-[520px] h-auto block" role="img" aria-label="Multi-threaded scaling throughput chart">
          {[0, 0.25, 0.5, 0.75, 1].map((t) => {
            const val = maxOps * t;
            const y = padT + innerH - t * innerH;
            return (
              <g key={t}>
                <line x1={padL} y1={y} x2={w - padR} y2={y} stroke="var(--grid)" strokeWidth="1" strokeDasharray={t === 0 ? undefined : '3 4'} />
                <text x={padL - 9} y={y + 3.5} textAnchor="end" fontSize="10" fill="var(--ink-3)" className="font-mono tabular-nums">
                  {val >= 1000 ? `${(val / 1000).toFixed(1)}G` : `${val.toFixed(0)}M`}
                </text>
              </g>
            );
          })}

          {scaling.map((pt, idx) => {
            const gx = padL + idx * groupW + groupW / 2;
            const arxH = Math.max(4, ((pt.arenix_m_ops || 0) / maxOps) * innerH);
            const mlcH = Math.max(4, ((pt.malloc_m_ops || 0) / maxOps) * innerH);
            const bx1 = gx - barW - 4;
            const bx2 = gx + 4;
            return (
              <g key={pt.threads}>
                <rect x={bx1} y={padT + innerH - arxH} width={barW} height={arxH} rx="5" fill="var(--series-1)" />
                <text x={bx1 + barW / 2} y={padT + innerH - arxH - 6} textAnchor="middle" fontSize="9.5" fontWeight="600" fill="var(--ink-2)" className="font-mono tabular-nums">
                  {Number(pt.arenix_m_ops || 0).toFixed(0)}M
                </text>
                <rect x={bx2} y={padT + innerH - mlcH} width={barW} height={mlcH} rx="5" fill="var(--series-3)" />
                <text x={bx2 + barW / 2} y={padT + innerH - mlcH - 6} textAnchor="middle" fontSize="9.5" fontWeight="500" fill="var(--ink-3)" className="font-mono tabular-nums">
                  {Number(pt.malloc_m_ops || 0).toFixed(0)}M
                </text>
                <text x={gx} y={h - 22} textAnchor="middle" fontSize="11.5" fontWeight="600" fill="var(--ink)">
                  {pt.threads} {pt.threads === 1 ? 'thread' : 'threads'}
                </text>
                <text x={gx} y={h - 7} textAnchor="middle" fontSize="10" fill="var(--ink-3)" className="font-mono tabular-nums">
                  {Number(pt.arenix_efficiency_pct || 0).toFixed(0)}% eff
                </text>
              </g>
            );
          })}
        </svg>
      </div>
    </div>
  );
});
