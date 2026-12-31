import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  Activity,
  ArrowUpRight,
  Check,
  CheckCircle2,
  ChevronRight,
  Command,
  Container,
  Copy,
  Database,
  Download,
  FileCode2,
  FileSpreadsheet,
  FileText,
  Gauge,
  HardDrive,
  Layers,
  Moon,
  Play,
  Search,
  ShieldCheck,
  Square,
  Sun,
  Trash2,
  X,
  Zap,
} from 'lucide-react';
import { MiniSpark, ModernBarChart, ScalingChart, SmoothAreaChart } from './components/Charts.jsx';
import CommandPalette from './components/CommandPalette.jsx';
import { api, buildConsoleText, fmtBytes } from './utils.js';

// Verified reference results from docs/benchmarks.md (GCC 13.3.0, i7-13620H, Release, 50k iters, 7 reps).
const PAPER_REFERENCE = [
  { id: 'a', name: 'Allocation Heavy', defaultNs: 1.69, minimalNs: 0.97, pmrNs: 3.59, mallocNs: 26.04 },
  { id: 'b', name: 'Short-Lived Objects', defaultNs: 1.68, minimalNs: 0.60, pmrNs: 1.56, mallocNs: 10.12 },
  { id: 'c', name: 'Mixed-Size & Alignment', defaultNs: 2.38, minimalNs: 1.62, pmrNs: 7.88, mallocNs: 30.71 },
  { id: 'd', name: 'Bulk Reset', defaultNs: 1.68, minimalNs: 0.60, pmrNs: 1.57, mallocNs: 10.05 },
  { id: 'e', name: 'Checkpoint & Rollback', defaultNs: 2.99, minimalNs: 1.39, pmrNs: 2.43, mallocNs: 9.29 },
  { id: 'f', name: 'Capacity Growth', defaultNs: 2.47, minimalNs: 1.80, pmrNs: 8.05, mallocNs: 30.15 },
];

const TABS = [
  { id: 'overview', label: 'Overview' },
  { id: 'memory', label: 'Memory Map' },
  { id: 'benchmarks', label: 'Benchmarks' },
  { id: 'checks', label: 'Health Checks' },
  { id: 'runtime', label: 'Cache & Runtime' },
];

const STATUS_STYLE = {
  OK: { dot: 'bg-emerald-500', text: 'text-emerald-700 dark:text-emerald-400', label: 'Healthy' },
  WARNING: { dot: 'bg-amber-500', text: 'text-amber-700 dark:text-amber-400', label: 'Warning' },
  CRITICAL: { dot: 'bg-rose-500', text: 'text-rose-700 dark:text-rose-400', label: 'Critical' },
  UNKNOWN: { dot: 'bg-neutral-400 dark:bg-neutral-500', text: 'text-[var(--ink-3)]', label: 'Restricted' },
};

function useTheme() {
  const [theme, setTheme] = useState(() => {
    try {
      const saved = localStorage.getItem('arenix-theme');
      if (saved === 'light' || saved === 'dark') return saved;
    } catch {}
    if (typeof window !== 'undefined' && window.matchMedia?.('(prefers-color-scheme: dark)').matches) {
      return 'dark';
    }
    return 'light';
  });

  useEffect(() => {
    document.documentElement.classList.toggle('dark', theme === 'dark');
    try {
      localStorage.setItem('arenix-theme', theme);
    } catch {}
  }, [theme]);

  return [theme, setTheme];
}

function StatusPill({ status }) {
  const st = STATUS_STYLE[status] || STATUS_STYLE.UNKNOWN;
  return (
    <span className={`inline-flex items-center gap-1.5 text-xs font-medium whitespace-nowrap ${st.text}`}>
      <span className={`w-1.5 h-1.5 rounded-full ${st.dot}`} />
      {st.label}
    </span>
  );
}

export default function App() {
  const [theme, setTheme] = useTheme();
  const [tab, setTab] = useState('overview');
  const [data, setData] = useState(null);
  const [trend, setTrend] = useState([]);
  const [intervalMs, setIntervalMs] = useState(2000);
  const [lastUpdated, setLastUpdated] = useState('Connecting…');
  const [toast, setToast] = useState(null);
  const [checkFilter, setCheckFilter] = useState('all');
  const [checkSearch, setCheckSearch] = useState('');
  const [selectedBlock, setSelectedBlock] = useState(null);
  const [wlPick, setWlPick] = useState('all');
  const [policy, setPolicy] = useState('geometric2x');
  const [iters, setIters] = useState('50000');
  const [reps, setReps] = useState('7');
  const [useBenchCache, setUseBenchCache] = useState(true);
  const [benchBusy, setBenchBusy] = useState(false);
  const [lastBenchCache, setLastBenchCache] = useState(null);
  const [copied, setCopied] = useState(false);
  const [netMeta, setNetMeta] = useState({ serverMs: null, cache: 'INIT' });
  const [paletteOpen, setPaletteOpen] = useState(false);
  const [streamMode, setStreamMode] = useState('Poll');
  const [benchMode, setBenchMode] = useState('live');
  const [flashSlabs, setFlashSlabs] = useState(false);

  const etagRef = useRef(null);
  const abortRef = useRef(null);
  const prevSlabSigRef = useRef(null);
  const toastTimerRef = useRef(null);
  const flashTimerRef = useRef(null);

  useEffect(() => {
    return () => {
      if (toastTimerRef.current) window.clearTimeout(toastTimerRef.current);
      if (flashTimerRef.current) window.clearTimeout(flashTimerRef.current);
    };
  }, []);

  const notify = useCallback((text, isError = false) => {
    if (toastTimerRef.current) window.clearTimeout(toastTimerRef.current);
    setToast({ text, isError });
    toastTimerRef.current = window.setTimeout(() => setToast(null), 4200);
  }, []);

  const applySnapshot = useCallback((next) => {
    if (!next) return;
    setData(next);
    setLastUpdated(new Date().toLocaleTimeString());
    const s = next.primary?.stats;
    const m = next.primary?.metrics || {};
    const hm = next.host_memory || {};
    if (s) {
      const sig = `${s.active_blocks}:${s.rollbacks}:${s.growth_events}`;
      if (prevSlabSigRef.current && prevSlabSigRef.current !== sig) {
        if (flashTimerRef.current) window.clearTimeout(flashTimerRef.current);
        setFlashSlabs(true);
        flashTimerRef.current = window.setTimeout(() => setFlashSlabs(false), 950);
      }
      prevSlabSigRef.current = sig;
    }
    if (s && s.total_capacity > 0) {
      const util = (s.used_bytes / s.total_capacity) * 100;
      const pad = s.used_bytes > 0 ? (s.alignment_padding / s.used_bytes) * 100 : 0;
      setTrend((prev) => [
        ...prev.slice(-49),
        {
          util,
          pad,
          hostPct: Number(hm.used_pct || 0),
          allocNs: Number(m.alloc_ns || 0),
          pmrNs: Number(m.pmr_alloc_ns || 0),
        },
      ]);
    }
  }, []);

  const poll = useCallback(
    async (forceFresh = false) => {
      if (abortRef.current) abortRef.current.abort();
      const ctrl = new AbortController();
      abortRef.current = ctrl;
      try {
        const { data: next, meta } = await api('/api/status', {
          etag: forceFresh ? null : etagRef.current,
          signal: ctrl.signal,
        });
        if (meta.etag) etagRef.current = meta.etag;
        setNetMeta({ serverMs: meta.serverMs, cache: meta.cache });
        setLastUpdated(new Date().toLocaleTimeString());
        if (meta.notModified || !next) return;
        applySnapshot(next);
      } catch (err) {
        if (err?.name === 'AbortError') return;
        setLastUpdated(`Offline: ${err.message}`);
      }
    },
    [applySnapshot]
  );

  // Global Ctrl+K / Cmd+K shortcut for Command Palette
  useEffect(() => {
    const onKey = (e) => {
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'k') {
        e.preventDefault();
        setPaletteOpen((v) => !v);
      }
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, []);

  // Prefer live SSE (/api/stream) with automatic fallback to interval polling.
  useEffect(() => {
    poll(true);
    if (intervalMs <= 0) {
      setStreamMode('Paused');
      return () => abortRef.current?.abort();
    }

    let es = null;
    let pollTimer = null;
    let closed = false;

    const startPolling = () => {
      if (pollTimer || closed) return;
      setStreamMode('Poll');
      pollTimer = window.setInterval(() => {
        if (document.visibilityState === 'visible') poll(false);
      }, intervalMs);
    };

    if (typeof EventSource !== 'undefined') {
      try {
        es = new EventSource('/api/stream');
        es.addEventListener('status', (ev) => {
          if (closed) return;
          try {
            const parsed = JSON.parse(ev.data);
            setStreamMode('SSE');
            setNetMeta((prev) => ({ ...prev, cache: 'SSE' }));
            applySnapshot(parsed);
          } catch {}
        });
        es.onerror = () => {
          if (es) {
            es.close();
            es = null;
          }
          startPolling();
        };
      } catch {
        startPolling();
      }
    } else {
      startPolling();
    }

    const onVis = () => {
      if (document.visibilityState === 'visible') poll(false);
    };
    document.addEventListener('visibilitychange', onVis);
    return () => {
      closed = true;
      if (es) es.close();
      if (pollTimer) window.clearInterval(pollTimer);
      document.removeEventListener('visibilitychange', onVis);
      abortRef.current?.abort();
    };
  }, [intervalMs, poll, applySnapshot]);

  const summary = data?.summary || {};
  const cache = data?.cache || {};
  const tmpfsDir = cache.tmpfs_dir || '/tmp/arenix-cache';
  const liveRunning = Boolean(summary.live_session);
  const hostMem = data?.host_memory || {};
  const cg = data?.cgroup_memory || {};
  const primary = data?.primary || null;
  const stats = primary?.stats || null;
  const regionUtil = stats && stats.total_capacity > 0 ? (stats.used_bytes / stats.total_capacity) * 100 : null;
  const padPct = stats && stats.used_bytes > 0 ? (stats.alignment_padding / stats.used_bytes) * 100 : null;
  const allocNs = Number(primary?.metrics?.alloc_ns || 0);
  const mallocSpeedup = allocNs > 0 ? Number(primary?.metrics?.malloc_alloc_ns || 0) / allocNs : 0;
  const pmrSpeedup = allocNs > 0 ? Number(primary?.metrics?.pmr_alloc_ns || 0) / allocNs : 0;
  const allChecks = data?.checks || [];
  const events = primary?.events ? [...primary.events].reverse() : [];
  const benchMeta = data?.benchmark?.metadata || {};
  const benchWorkloads = data?.benchmark?.workloads || [];
  const benchScaling = data?.benchmark?.scaling || [];
  const hasMimalloc = Boolean(benchMeta.mimalloc_available);
  const hasJemalloc = Boolean(benchMeta.jemalloc_available);

  const padBadge =
    padPct === null
      ? { label: 'Idle', cls: 'bg-[var(--surface-muted)] text-[var(--ink-2)]' }
      : padPct >= 15
        ? { label: 'High', cls: 'bg-rose-50 text-rose-700 dark:bg-rose-500/15 dark:text-rose-300' }
        : padPct >= 5
          ? { label: 'Elevated', cls: 'bg-amber-50 text-amber-700 dark:bg-amber-500/15 dark:text-amber-300' }
          : { label: 'Optimal', cls: 'bg-emerald-50 text-emerald-700 dark:bg-emerald-500/15 dark:text-emerald-300' };

  const filteredChecks = useMemo(() => {
    let list = allChecks;
    if (checkFilter === 'ok') list = list.filter((c) => c.status === 'OK');
    if (checkFilter === 'issues') list = list.filter((c) => c.status !== 'OK');
    const q = checkSearch.trim().toLowerCase();
    if (q) {
      list = list.filter(
        (c) =>
          c.service.toLowerCase().includes(q) ||
          c.detail.toLowerCase().includes(q) ||
          c.metric.toLowerCase().includes(q)
      );
    }
    return list;
  }, [allChecks, checkFilter, checkSearch]);

  const activeBlock = useMemo(() => {
    if (!primary?.blocks?.length) return null;
    if (selectedBlock === null) return primary.blocks[0];
    return primary.blocks.find((b) => b.index === selectedBlock) || primary.blocks[0];
  }, [primary, selectedBlock]);

  const consoleText = useMemo(
    () => buildConsoleText(primary, data?.primary_alive, data?.primary_age_ms || 0, data?.perf),
    [primary, data]
  );

  const allocSpark = useMemo(() => trend.map((p) => p.allocNs), [trend]);
  const utilSpark = useMemo(() => trend.map((p) => p.util), [trend]);
  const hostSpark = useMemo(() => trend.map((p) => p.hostPct), [trend]);
  const padSpark = useMemo(() => trend.map((p) => p.pad), [trend]);

  const toggleLive = useCallback(async () => {
    try {
      if (liveRunning) {
        await api('/api/session/stop', { method: 'POST', body: '{}' });
        notify('Live collector paused.');
      } else {
        await api('/api/session/start', {
          method: 'POST',
          body: JSON.stringify({
            workload: 'mixed',
            policy,
            allocs: 100000,
            capacity: 65536,
            interval_ms: 1000,
          }),
        });
        notify('Live collector started.');
      }
      poll(true);
    } catch (err) {
      notify(err.message, true);
    }
  }, [liveRunning, policy, notify, poll]);

  const runBench = useCallback(async () => {
    setBenchBusy(true);
    try {
      const { meta } = await api('/api/bench/run', {
        method: 'POST',
        body: JSON.stringify({
          workload: wlPick,
          policy,
          iters: Number(iters),
          reps: Number(reps),
          capacity: 65536,
          force: !useBenchCache,
        }),
      });
      setLastBenchCache(meta);
      notify(
        meta.cache === 'TMPFS-HIT'
          ? `Served from RAM tmpfs cache in ${(meta.serverMs ?? 0).toFixed(2)} ms.`
          : `Benchmark run complete and cached to ${tmpfsDir}.`
      );
      poll(true);
    } catch (err) {
      notify(err.message, true);
    } finally {
      setBenchBusy(false);
    }
  }, [wlPick, policy, iters, reps, useBenchCache, tmpfsDir, notify, poll]);

  const clearCache = useCallback(async () => {
    try {
      const { data: res } = await api('/api/cache/clear', { method: 'POST', body: '{}' });
      etagRef.current = null;
      setLastBenchCache(null);
      notify(`Cleared TTL cache and ${res.removed_files || 0} cached benchmark artifact(s).`);
      poll(true);
    } catch (err) {
      notify(err.message, true);
    }
  }, [notify, poll]);

  const exportBench = useCallback(
    async (format, copyOnly = false) => {
      try {
        const resp = await fetch('/api/bench/export', {
          method: 'POST',
          credentials: 'same-origin',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ format }),
        });
        if (!resp.ok) {
          const err = await resp.json().catch(() => ({}));
          throw new Error(err.error || `HTTP ${resp.status}`);
        }
        const text = await resp.text();
        if (copyOnly) {
          await navigator.clipboard.writeText(text);
          notify(`Copied ${format.toUpperCase()} benchmark table to clipboard.`);
        } else {
          const ext = format === 'markdown' ? 'md' : format === 'latex' ? 'tex' : 'csv';
          const blob = new Blob([text], { type: 'text/plain;charset=utf-8' });
          const url = URL.createObjectURL(blob);
          const a = document.createElement('a');
          a.href = url;
          a.download = `arenix-benchmarks.${ext}`;
          document.body.appendChild(a);
          a.click();
          a.remove();
          URL.revokeObjectURL(url);
          notify(`Downloaded arenix-benchmarks.${ext}.`);
        }
      } catch (err) {
        notify(err.message, true);
      }
    },
    [notify]
  );

  const paletteActions = useMemo(
    () => [
      { id: 'tab-overview', label: 'Go to Overview', group: 'Navigate', icon: Activity, run: () => setTab('overview') },
      { id: 'tab-memory', label: 'Go to Memory Map', group: 'Navigate', icon: Layers, run: () => setTab('memory') },
      { id: 'tab-bench', label: 'Go to Benchmarks', group: 'Navigate', icon: Gauge, run: () => setTab('benchmarks') },
      { id: 'tab-checks', label: 'Go to Health Checks', group: 'Navigate', icon: CheckCircle2, run: () => setTab('checks') },
      { id: 'tab-runtime', label: 'Go to Cache & Runtime', group: 'Navigate', icon: Database, run: () => setTab('runtime') },
      {
        id: 'act-bench',
        label: 'Run Benchmarks (A–G)',
        group: 'Action',
        icon: Zap,
        keywords: 'benchmark speed measure',
        run: () => {
          setTab('benchmarks');
          runBench();
        },
      },
      {
        id: 'act-live',
        label: liveRunning ? 'Pause live collector' : 'Start live collector',
        group: 'Action',
        icon: liveRunning ? Square : Play,
        run: toggleLive,
      },
      {
        id: 'act-theme',
        label: `Switch to ${theme === 'dark' ? 'light' : 'dark'} theme`,
        group: 'Appearance',
        icon: theme === 'dark' ? Sun : Moon,
        run: () => setTheme(theme === 'dark' ? 'light' : 'dark'),
      },
      { id: 'exp-csv', label: 'Export benchmarks as CSV', group: 'Export', icon: FileSpreadsheet, run: () => exportBench('csv') },
      { id: 'exp-md', label: 'Copy benchmarks as Markdown', group: 'Export', icon: FileText, run: () => exportBench('markdown', true) },
      { id: 'exp-tex', label: 'Download benchmarks as LaTeX', group: 'Export', icon: FileCode2, run: () => exportBench('latex') },
      { id: 'act-clear', label: 'Clear TTL & tmpfs caches', group: 'Cache', icon: Trash2, run: clearCache },
    ],
    [liveRunning, theme, setTheme, runBench, toggleLive, exportBench, clearCache]
  );

  const payloadBytes = stats ? Math.max(0, stats.used_bytes - stats.alignment_padding) : 0;
  const totalCap = stats ? Math.max(1, stats.total_capacity) : 1;

  const renderChecksCard = (rows, showFilters = true) => (
    <div className="tw-card overflow-hidden">
      <div className="px-6 py-4 flex flex-wrap items-center justify-between gap-3 border-b border-[var(--divider)]">
        <div>
          <h2 className="text-[15px] font-semibold tracking-[-0.015em]">Service Health</h2>
          <p className="text-xs text-[var(--ink-3)] mt-0.5 tabular-nums">
            {summary.ok ?? 0} healthy &middot; {summary.warning ?? 0} warning &middot; {summary.unknown ?? 0} restricted
          </p>
        </div>
        {showFilters && (
          <div className="flex flex-wrap items-center gap-2.5">
            <div className="relative">
              <Search className="w-3.5 h-3.5 text-[var(--ink-3)] absolute left-3 top-1/2 -translate-y-1/2 pointer-events-none" />
              <input
                type="search"
                value={checkSearch}
                onChange={(e) => setCheckSearch(e.target.value)}
                placeholder="Search checks…"
                aria-label="Search health checks"
                className="tw-control h-8 pl-8 pr-3 text-xs w-48 focus:outline-none focus:ring-2 focus:ring-[var(--accent)]"
              />
            </div>
            <div className="tw-seg inline-flex text-xs font-medium">
              {[
                ['all', 'All'],
                ['ok', 'Healthy'],
                ['issues', 'Attention'],
              ].map(([id, lbl]) => (
                <button
                  key={id}
                  type="button"
                  aria-pressed={checkFilter === id}
                  onClick={() => setCheckFilter(id)}
                  className={`min-h-[28px] px-3 py-1 cursor-pointer transition-all ${
                    checkFilter === id ? 'tw-seg-active' : 'text-[var(--ink-3)] hover:text-[var(--ink)]'
                  }`}
                >
                  {lbl}
                </button>
              ))}
            </div>
          </div>
        )}
      </div>

      <div className="overflow-x-auto">
        <table className="w-full text-left border-collapse">
          <thead>
            <tr className="text-[11px] font-medium uppercase tracking-wider text-[var(--ink-3)] border-b border-[var(--divider)]">
              <th scope="col" className="py-3 px-6">Service</th>
              <th scope="col" className="py-3 px-4">Status</th>
              <th scope="col" className="py-3 px-4">Reading</th>
              <th scope="col" className="py-3 px-6">Details</th>
            </tr>
          </thead>
          <tbody className="divide-y divide-[var(--divider)] text-[13px]">
            {rows.length === 0 ? (
              <tr>
                <td colSpan={4} className="py-10 text-center text-sm text-[var(--ink-3)]">
                  {data ? 'No checks match your filter.' : 'Loading telemetry…'}
                </td>
              </tr>
            ) : (
              rows.map((c) => (
                <tr key={c.service} className="hover:bg-[var(--surface-hover)] transition-colors">
                  <td className="py-3.5 px-6 font-mono text-xs font-medium text-[var(--ink)] whitespace-nowrap">
                    {c.service}
                  </td>
                  <td className="py-3.5 px-4">
                    <StatusPill status={c.status} />
                  </td>
                  <td className="py-3.5 px-4 font-mono text-xs tabular-nums text-[var(--ink)] whitespace-nowrap">
                    {c.metric}
                  </td>
                  <td className="py-3.5 px-6 text-xs text-[var(--ink-2)] max-w-md">{c.detail}</td>
                </tr>
              ))
            )}
          </tbody>
        </table>
      </div>
    </div>
  );

  const renderMemorySection = () => (
    <div className="space-y-6">
      <div className="tw-card overflow-hidden">
        <div className="px-6 py-5 border-b border-[var(--divider)] flex flex-wrap items-end justify-between gap-4">
          <div>
            <h2 className="text-[15px] font-semibold tracking-[-0.015em]">Region Slab Allocation</h2>
            <p className="text-xs text-[var(--ink-3)] mt-0.5">
              Contiguous 64-byte cache-line-aligned blocks. Select any slab to inspect its exact address and offset.
            </p>
          </div>
          {stats && (
            <div className="flex flex-wrap items-baseline gap-6 tabular-nums">
              <div>
                <div className="text-[11px] font-medium text-[var(--ink-3)]">Allocated</div>
                <div className="text-lg font-semibold tracking-[-0.02em]">{fmtBytes(stats.used_bytes)}</div>
              </div>
              <div>
                <div className="text-[11px] font-medium text-[var(--ink-3)]">Padding</div>
                <div className="text-lg font-semibold tracking-[-0.02em] text-amber-700 dark:text-amber-400">
                  {fmtBytes(stats.alignment_padding)}
                </div>
              </div>
              <div>
                <div className="text-[11px] font-medium text-[var(--ink-3)]">Available</div>
                <div className="text-lg font-semibold tracking-[-0.02em] text-[var(--ink-2)]">
                  {fmtBytes(stats.remaining_bytes)}
                </div>
              </div>
            </div>
          )}
        </div>

        <div className="p-6 space-y-5">
          {stats && (
            <div className="space-y-2.5">
              <div className="h-3.5 w-full rounded-full bg-[var(--surface-muted)] overflow-hidden flex">
                <div
                  className="h-full bg-[var(--series-1)] transition-all duration-300"
                  style={{ width: `${((payloadBytes / totalCap) * 100).toFixed(2)}%` }}
                />
                <div
                  className="h-full bg-[var(--series-pad)] transition-all duration-300"
                  style={{ width: `${((stats.alignment_padding / totalCap) * 100).toFixed(2)}%` }}
                />
              </div>
              <div className="flex flex-wrap items-center gap-5 text-xs text-[var(--ink-2)]">
                <span className="inline-flex items-center gap-2">
                  <span className="w-2.5 h-2.5 rounded-full bg-[var(--series-1)]" />
                  Payload ({((payloadBytes / totalCap) * 100).toFixed(1)}%)
                </span>
                <span className="inline-flex items-center gap-2">
                  <span className="w-2.5 h-2.5 rounded-full bg-[var(--series-pad)]" />
                  Alignment Padding ({((stats.alignment_padding / totalCap) * 100).toFixed(1)}%)
                </span>
                <span className="inline-flex items-center gap-2">
                  <span className="w-2.5 h-2.5 rounded-full bg-[var(--surface-muted)] ring-1 ring-[var(--ring-strong)]" />
                  Free Tail ({((stats.remaining_bytes / totalCap) * 100).toFixed(1)}%)
                </span>
              </div>
            </div>
          )}

          <div className="space-y-2">
            {!primary?.blocks?.length ? (
              <p className="text-sm text-[var(--ink-3)] py-8 text-center">
                No active slabs yet. Start the live collector to inspect real backing blocks.
              </p>
            ) : (
              primary.blocks.map((b) => {
                const cap = Math.max(1, Number(b.capacity || 1));
                const used = Number(b.offset || 0);
                const pad = Math.min(used, Number(b.padding || 0));
                const payloadPct = (Math.max(0, used - pad) / cap) * 100;
                const padPct = (pad / cap) * 100;
                const sel = activeBlock?.index === b.index;
                return (
                  <button
                    key={b.index}
                    type="button"
                    aria-pressed={sel}
                    onClick={() => setSelectedBlock(b.index)}
                    className={`w-full flex flex-col gap-2 sm:grid sm:grid-cols-[84px_1fr_165px] sm:items-center sm:gap-4 px-3.5 py-2.5 rounded-xl text-left cursor-pointer transition-all ${
                      flashSlabs ? 'tw-flash ' : ''
                    }${
                      sel
                        ? 'bg-[var(--accent-soft)] ring-1 ring-[var(--accent)]/40'
                        : 'hover:bg-[var(--surface-muted)]/70'
                    }`}
                  >
                    <div className="flex items-center justify-between sm:contents">
                      <span className="font-mono text-xs font-semibold tabular-nums flex items-center gap-1.5 whitespace-nowrap">
                        <span>B{b.index}</span>
                        {b.is_current && (
                          <span className="text-[9.5px] px-1.5 py-0.5 rounded-md bg-[var(--accent)] text-white font-sans font-semibold">
                            HEAD
                          </span>
                        )}
                        {b.is_oversized && (
                          <span className="text-[9.5px] px-1.5 py-0.5 rounded-md bg-violet-600 text-white font-sans font-semibold">
                            OVR
                          </span>
                        )}
                      </span>
                      <span className="font-mono text-xs tabular-nums text-right text-[var(--ink-2)] whitespace-nowrap sm:order-3">
                        {fmtBytes(used)} <span className="text-[var(--ink-3)]">/ {fmtBytes(cap)}</span>
                      </span>
                    </div>
                    <div className="h-2.5 w-full rounded-full bg-[var(--surface-muted)] overflow-hidden flex sm:order-2">
                      <div
                        style={{ width: `${payloadPct.toFixed(2)}%` }}
                        className={`h-full transition-all duration-300 ${
                          b.is_oversized ? 'bg-[var(--series-ovr)]' : 'bg-[var(--series-1)]'
                        }`}
                      />
                      <div
                        style={{ width: `${padPct.toFixed(2)}%` }}
                        className="h-full bg-[var(--series-pad)] transition-all duration-300"
                      />
                    </div>
                  </button>
                );
              })
            )}
          </div>

          {activeBlock && (
            <div className="grid grid-cols-2 sm:grid-cols-3 lg:grid-cols-6 gap-3 pt-2">
              {[
                ['Selected Slab', `B${activeBlock.index}${activeBlock.is_current ? ' (active)' : ''}`],
                ['Base Address', activeBlock.base_addr],
                ['Capacity', fmtBytes(activeBlock.capacity)],
                ['Used Bytes', fmtBytes(activeBlock.offset)],
                ['Padding', fmtBytes(activeBlock.padding || 0)],
                ['Free Tail', fmtBytes(Math.max(0, activeBlock.capacity - activeBlock.offset))],
              ].map(([k, v]) => (
                <div key={k} className="rounded-xl bg-[var(--surface-muted)]/75 px-3.5 py-2.5">
                  <div className="text-[11px] font-medium text-[var(--ink-3)]">{k}</div>
                  <div className="font-mono text-xs font-semibold tabular-nums text-[var(--ink)] mt-0.5 truncate">
                    {v}
                  </div>
                </div>
              ))}
            </div>
          )}
        </div>
      </div>

      <div className="grid grid-cols-1 lg:grid-cols-2 gap-6">
        <div className="tw-card overflow-hidden flex flex-col">
          <div className="px-6 py-4 border-b border-[var(--divider)] flex items-center justify-between">
            <div>
              <h2 className="text-[15px] font-semibold tracking-[-0.015em]">CLI Readout</h2>
              <p className="text-xs text-[var(--ink-3)]">Copyable plain-text snapshot from arenix-stat</p>
            </div>
            <button
              type="button"
              onClick={async () => {
                try {
                  await navigator.clipboard.writeText(consoleText);
                  setCopied(true);
                  window.setTimeout(() => setCopied(false), 1600);
                } catch {}
              }}
              className="tw-btn-secondary h-8 px-3 text-xs font-medium inline-flex items-center gap-1.5 cursor-pointer"
            >
              {copied ? <Check className="w-3.5 h-3.5 text-emerald-500" /> : <Copy className="w-3.5 h-3.5" />}
              {copied ? 'Copied' : 'Copy'}
            </button>
          </div>
          <pre className="p-4 xl:p-5 text-[10.5px] xl:text-[11.5px] leading-relaxed font-mono tabular-nums overflow-x-auto text-[var(--ink-2)] bg-[var(--surface-muted)]/40 flex-1">
            {consoleText}
          </pre>
        </div>

        <div className="tw-card overflow-hidden flex flex-col">
          <div className="px-6 py-4 border-b border-[var(--divider)] flex items-center justify-between">
            <div>
              <h2 className="text-[15px] font-semibold tracking-[-0.015em]">Lifecycle Events</h2>
              <p className="text-xs text-[var(--ink-3)]">Recent 32 transitions from the ring buffer</p>
            </div>
            <span className="text-xs font-mono tabular-nums text-[var(--ink-3)]">{events.length} / 32</span>
          </div>
          <div className="overflow-y-auto max-h-72">
            <table className="w-full text-left border-collapse text-xs">
              <thead className="sticky top-0 bg-[var(--surface)] border-b border-[var(--divider)] text-[11px] font-medium uppercase tracking-wider text-[var(--ink-3)]">
                <tr>
                  <th scope="col" className="py-2.5 px-6">Seq</th>
                  <th scope="col" className="py-2.5 px-4">Transition</th>
                  <th scope="col" className="py-2.5 px-4 text-right">Size</th>
                  <th scope="col" className="py-2.5 px-6 text-right">Slabs</th>
                </tr>
              </thead>
              <tbody className="divide-y divide-[var(--divider)] font-mono tabular-nums">
                {events.length === 0 ? (
                  <tr>
                    <td colSpan={4} className="py-10 text-center font-sans text-sm text-[var(--ink-3)]">
                      No events captured yet.
                    </td>
                  </tr>
                ) : (
                  events.map((ev) => (
                    <tr key={ev.seq} className="hover:bg-[var(--surface-hover)]">
                      <td className="py-2.5 px-6 text-[var(--ink-3)]">#{ev.seq}</td>
                      <td className="py-2.5 px-4 font-sans font-medium text-[var(--ink)]">
                        {String(ev.kind).toLowerCase().replace(/^./, (c) => c.toUpperCase())}
                      </td>
                      <td className="py-2.5 px-4 text-right text-[var(--ink-2)]">{fmtBytes(ev.bytes)}</td>
                      <td className="py-2.5 px-6 text-right text-[var(--ink-3)]">{ev.blocks}</td>
                    </tr>
                  ))
                )}
              </tbody>
            </table>
          </div>
        </div>
      </div>
    </div>
  );

  const renderBenchmarks = () => {
    const p50Vals = benchWorkloads.map((w) => Number(w.arenix_p50_ns ?? w.arenix_median_ns ?? 0));
    const p95Vals = benchWorkloads.map((w) => Number(w.arenix_p95_ns ?? w.arenix_max_ns ?? 0));
    const p99Vals = benchWorkloads.map((w) => Number(w.arenix_p99_ns ?? w.arenix_max_ns ?? 0));
    const avg = (arr) => (arr.length ? arr.reduce((a, b) => a + b, 0) / arr.length : 0);

    return (
      <div className="space-y-6">
        <div className="tw-card overflow-hidden">
          <div className="px-6 py-5 border-b border-[var(--divider)] flex flex-wrap items-center justify-between gap-4">
            <div>
              <div className="flex flex-wrap items-center gap-3">
                <h2 className="text-[15px] font-semibold tracking-[-0.015em]">Workloads A–G Benchmark Lab</h2>
                <div className="tw-seg inline-flex text-[11px] font-medium">
                  <button
                    type="button"
                    aria-pressed={benchMode === 'live'}
                    onClick={() => setBenchMode('live')}
                    className={`min-h-[28px] px-3 py-1 cursor-pointer transition-all ${
                      benchMode === 'live' ? 'tw-seg-active' : 'text-[var(--ink-3)] hover:text-[var(--ink)]'
                    }`}
                  >
                    Measured
                  </button>
                  <button
                    type="button"
                    aria-pressed={benchMode === 'paper'}
                    onClick={() => setBenchMode('paper')}
                    className={`min-h-[28px] px-3 py-1 cursor-pointer transition-all ${
                      benchMode === 'paper' ? 'tw-seg-active' : 'text-[var(--ink-3)] hover:text-[var(--ink)]'
                    }`}
                  >
                    Paper Mode
                  </button>
                </div>
              </div>
              <p className="text-xs text-[var(--ink-3)] mt-1 font-mono">
                {benchWorkloads.length > 0
                  ? `${benchMeta.cpu || 'CPU'} · ${benchMeta.compiler || 'C++'} · ${benchMeta.build_type || 'Release'}`
                  : 'Measure Arenix against std::pmr, malloc+free, and multi-core ThreadLocalRegion scaling'}
                {lastBenchCache && ` · ${lastBenchCache.cache}${lastBenchCache.serverMs !== null ? ` (${lastBenchCache.serverMs.toFixed(2)} ms)` : ''}`}
              </p>
            </div>

            <div className="grid grid-cols-2 sm:flex sm:flex-wrap sm:items-center gap-2 text-xs w-full xl:w-auto">
              <select aria-label="Workload" value={wlPick} onChange={(e) => setWlPick(e.target.value)} className="tw-control h-8 px-2.5 min-w-0">
                <option value="all">All (A–G)</option>
                <option value="a">A · Allocation Heavy</option>
                <option value="b">B · Short-Lived</option>
                <option value="c">C · Mixed / Align</option>
                <option value="d">D · Bulk Reset</option>
                <option value="e">E · Checkpoint</option>
                <option value="f">F · Growth</option>
                <option value="g">G · Multi-Core</option>
              </select>
              <select aria-label="Policy" value={policy} onChange={(e) => setPolicy(e.target.value)} className="tw-control h-8 px-2.5 min-w-0">
                <option value="geometric2x">geometric2x</option>
                <option value="fixed">fixed</option>
                <option value="none">none</option>
              </select>
              <select aria-label="Iterations" value={iters} onChange={(e) => setIters(e.target.value)} className="tw-control h-8 px-2.5 font-mono min-w-0">
                <option value="20000">20k iters</option>
                <option value="50000">50k iters</option>
                <option value="100000">100k iters</option>
              </select>
              <select aria-label="Repetitions" value={reps} onChange={(e) => setReps(e.target.value)} className="tw-control h-8 px-2.5 font-mono min-w-0">
                <option value="3">3 reps</option>
                <option value="5">5 reps</option>
                <option value="7">7 reps</option>
              </select>
              <label className="inline-flex items-center gap-1.5 text-xs text-[var(--ink-2)] px-1 sm:px-2 cursor-pointer whitespace-nowrap">
                <input type="checkbox" checked={useBenchCache} onChange={(e) => setUseBenchCache(e.target.checked)} className="accent-[var(--accent)] rounded" />
                tmpfs cache
              </label>
              <button
                type="button"
                disabled={benchBusy}
                onClick={runBench}
                className="tw-btn-primary h-8 px-3.5 text-xs font-semibold disabled:opacity-50 cursor-pointer whitespace-nowrap"
              >
                {benchBusy ? 'Running…' : 'Run benchmark'}
              </button>
            </div>
          </div>

          <div className="p-6 space-y-6">
            {benchWorkloads.length > 0 && (
              <div className={`flex flex-wrap items-center gap-4 pb-4 border-b border-[var(--divider)] ${benchMode === 'live' ? 'justify-between' : 'justify-end'}`}>
                {benchMode === 'live' && (
                  <div className="flex flex-wrap items-center gap-2.5 text-xs font-mono tabular-nums">
                    {[
                      ['p50 mean', avg(p50Vals)],
                      ['p95 mean', avg(p95Vals)],
                      ['p99 mean', avg(p99Vals)],
                    ].map(([lbl, v]) => (
                      <span key={lbl} className="inline-flex items-center gap-2 px-3 py-1.5 rounded-full bg-[var(--surface-muted)]">
                        <span className="font-sans text-[var(--ink-3)] font-medium">{lbl}</span>
                        <span className="font-semibold text-[var(--ink)]">{v.toFixed(2)} ns</span>
                      </span>
                    ))}
                  </div>
                )}
                <div className="flex flex-wrap items-center gap-2">
                  <button type="button" onClick={() => exportBench('csv')} className="tw-btn-secondary h-8 px-3 text-xs font-medium inline-flex items-center gap-1.5 cursor-pointer">
                    <FileSpreadsheet className="w-3.5 h-3.5" /> CSV
                  </button>
                  <button type="button" onClick={() => exportBench('markdown', true)} className="tw-btn-secondary h-8 px-3 text-xs font-medium inline-flex items-center gap-1.5 cursor-pointer">
                    <FileText className="w-3.5 h-3.5" /> Copy MD
                  </button>
                  <button type="button" onClick={() => exportBench('latex')} className="tw-btn-secondary h-8 px-3 text-xs font-medium inline-flex items-center gap-1.5 cursor-pointer">
                    <FileCode2 className="w-3.5 h-3.5" /> LaTeX
                  </button>
                </div>
              </div>
            )}

            {benchMode === 'paper' ? (
              <div className="space-y-4">
                <p className="text-xs text-[var(--ink-2)]">
                  Verified reference sweep from <code className="font-mono">docs/benchmarks.md</code> — GCC 13.3.0, C++20 Release, 13th Gen i7-13620H, 1 warmup + 7 reps (50k iters, <code className="font-mono">geometric2x</code>). <code className="font-mono">ARENIX_MINIMAL_STATS=ON</code> wins <strong>6/6 workloads</strong>.
                </p>
                <div className="overflow-x-auto">
                  <table className="w-full text-left border-collapse text-xs tabular-nums whitespace-nowrap">
                    <thead>
                      <tr className="text-[11px] font-medium uppercase tracking-wider text-[var(--ink-3)] border-b border-[var(--divider)]">
                        <th scope="col" className="py-3 pr-4">Workload</th>
                        <th scope="col" className="py-3 px-4 text-right">Default (ns)</th>
                        <th scope="col" className="py-3 px-4 text-right">MinimalStats (ns)</th>
                        <th scope="col" className="py-3 px-4 text-right">std::pmr (ns)</th>
                        <th scope="col" className="py-3 px-4 text-right">malloc (ns)</th>
                        <th scope="col" className="py-3 px-4 text-right">vs std::pmr</th>
                        <th scope="col" className="py-3 pl-4 text-right">vs malloc</th>
                      </tr>
                    </thead>
                    <tbody className="divide-y divide-[var(--divider)] font-mono">
                      {PAPER_REFERENCE.map((row) => (
                        <tr key={row.id} className="hover:bg-[var(--surface-hover)]">
                          <td className="py-3.5 pr-4 font-sans font-medium text-[var(--ink)]">
                            <span className="font-mono text-[var(--ink-3)] mr-2">{row.id.toUpperCase()}</span>
                            {row.name}
                          </td>
                          <td className="py-3.5 px-4 text-right text-[var(--ink-2)]">{row.defaultNs.toFixed(2)}</td>
                          <td className="py-3.5 px-4 text-right font-semibold text-[var(--accent-ink)]">{row.minimalNs.toFixed(2)}</td>
                          <td className="py-3.5 px-4 text-right text-[var(--ink-2)]">{row.pmrNs.toFixed(2)}</td>
                          <td className="py-3.5 px-4 text-right text-[var(--ink-2)]">{row.mallocNs.toFixed(2)}</td>
                          <td className="py-3.5 px-4 text-right font-semibold text-emerald-700 dark:text-emerald-400">
                            {(row.pmrNs / row.minimalNs).toFixed(2)}x faster
                          </td>
                          <td className="py-3.5 pl-4 text-right font-semibold">{(row.mallocNs / row.minimalNs).toFixed(1)}x</td>
                        </tr>
                      ))}
                    </tbody>
                  </table>
                </div>
              </div>
            ) : (
              <>
                <ModernBarChart workloads={benchWorkloads} hasScalingOnly={benchScaling.length > 0} />
                {benchWorkloads.length > 0 && (
                  <div className="overflow-x-auto border-t border-[var(--divider)] -mx-6 px-6 pt-4">
                    <table className="w-full text-left border-collapse text-xs tabular-nums whitespace-nowrap">
                      <thead>
                        <tr className="text-[11px] font-medium uppercase tracking-wider text-[var(--ink-3)] border-b border-[var(--divider)]">
                          <th scope="col" className="py-3 pr-4">Workload</th>
                          <th scope="col" className="py-3 px-4 text-right">Arenix median</th>
                          <th scope="col" className="py-3 px-4 text-right">p95 / p99</th>
                          <th scope="col" className="py-3 px-4 text-right">Stddev</th>
                          <th scope="col" className="py-3 px-4 text-right">std::pmr</th>
                          <th scope="col" className="py-3 px-4 text-right">malloc</th>
                          {hasMimalloc && <th scope="col" className="py-3 px-4 text-right">mimalloc</th>}
                          {hasJemalloc && <th scope="col" className="py-3 px-4 text-right">jemalloc</th>}
                          <th scope="col" className="py-3 px-4 text-right">vs malloc</th>
                          <th scope="col" className="py-3 pl-4 text-right">Winner</th>
                        </tr>
                      </thead>
                      <tbody className="divide-y divide-[var(--divider)] font-mono">
                        {benchWorkloads.map((wl) => (
                          <tr key={wl.id} className="hover:bg-[var(--surface-hover)] transition-colors">
                            <td className="py-3.5 pr-4 font-sans font-medium text-[var(--ink)]">
                              <span className="font-mono text-[var(--ink-3)] mr-2">{wl.id.toUpperCase()}</span>
                              {wl.name}
                            </td>
                            <td className="py-3.5 px-4 text-right font-semibold text-[var(--accent-ink)]">
                              {Number(wl.arenix_median_ns).toFixed(2)} ns
                            </td>
                            <td className="py-3.5 px-4 text-right text-[var(--ink-3)]">
                              {Number(wl.arenix_p95_ns ?? wl.arenix_max_ns).toFixed(2)} / {Number(wl.arenix_p99_ns ?? wl.arenix_max_ns).toFixed(2)}
                            </td>
                            <td className="py-3.5 px-4 text-right text-[var(--ink-3)]">
                              {Number(wl.arenix_stddev_ns).toFixed(2)}
                            </td>
                            <td className="py-3.5 px-4 text-right text-[var(--ink-2)]">{Number(wl.pmr_median_ns).toFixed(2)} ns</td>
                            <td className="py-3.5 px-4 text-right text-[var(--ink-2)]">{Number(wl.malloc_median_ns).toFixed(2)} ns</td>
                            {hasMimalloc && <td className="py-3.5 px-4 text-right text-[var(--ink-2)]">{Number(wl.mimalloc_median_ns || 0).toFixed(2)} ns</td>}
                            {hasJemalloc && <td className="py-3.5 px-4 text-right text-[var(--ink-2)]">{Number(wl.jemalloc_median_ns || 0).toFixed(2)} ns</td>}
                            <td className="py-3.5 px-4 text-right font-semibold">{Number(wl.speedup_vs_malloc).toFixed(1)}x</td>
                            <td className="py-3.5 pl-4 text-right font-sans">
                              <span
                                className={`inline-flex items-center px-2 py-0.5 rounded-full text-[11px] font-medium ${
                                  wl.winner === 'arenix'
                                    ? 'bg-emerald-50 text-emerald-700 dark:bg-emerald-500/15 dark:text-emerald-300'
                                    : 'bg-[var(--surface-muted)] text-[var(--ink-2)]'
                                }`}
                              >
                                {wl.winner}
                              </span>
                            </td>
                          </tr>
                        ))}
                      </tbody>
                    </table>
                  </div>
                )}
              </>
            )}
          </div>
        </div>

        <div className="tw-card overflow-hidden">
          <div className="px-6 py-4 border-b border-[var(--divider)]">
            <h2 className="text-[15px] font-semibold tracking-[-0.015em]">Workload G — Multi-Core Scaling</h2>
            <p className="text-xs text-[var(--ink-3)] mt-0.5">
              Lock-free <code className="font-mono">ThreadLocalRegion</code> (<code className="font-mono">alignas(64)</code>) aggregate throughput vs <code className="font-mono">malloc+free</code>
            </p>
          </div>
          <div className="p-6 space-y-5">
            <ScalingChart scaling={benchScaling} />
            {benchScaling.length > 0 && (
              <div className="overflow-x-auto border-t border-[var(--divider)] -mx-6 px-6 pt-4">
                <table className="w-full text-left border-collapse text-xs tabular-nums whitespace-nowrap">
                  <thead>
                    <tr className="text-[11px] font-medium uppercase tracking-wider text-[var(--ink-3)] border-b border-[var(--divider)]">
                      <th scope="col" className="py-2.5 pr-4">Threads</th>
                      <th scope="col" className="py-2.5 px-4 text-right">Arenix M/s</th>
                      <th scope="col" className="py-2.5 px-4 text-right">Arenix Eff.</th>
                      <th scope="col" className="py-2.5 px-4 text-right">malloc M/s</th>
                      <th scope="col" className="py-2.5 px-4 text-right">malloc Eff.</th>
                      <th scope="col" className="py-2.5 pl-4 text-right">Speedup</th>
                    </tr>
                  </thead>
                  <tbody className="divide-y divide-[var(--divider)] font-mono">
                    {benchScaling.map((s) => (
                      <tr key={s.threads} className="hover:bg-[var(--surface-hover)]">
                        <td className="py-3 pr-4 font-semibold">{s.threads}</td>
                        <td className="py-3 px-4 text-right font-semibold text-[var(--accent-ink)]">{Number(s.arenix_m_ops).toFixed(1)}</td>
                        <td className="py-3 px-4 text-right text-[var(--ink-2)]">{Number(s.arenix_efficiency_pct).toFixed(1)}%</td>
                        <td className="py-3 px-4 text-right text-[var(--ink-2)]">{Number(s.malloc_m_ops).toFixed(1)}</td>
                        <td className="py-3 px-4 text-right text-[var(--ink-3)]">{Number(s.malloc_efficiency_pct).toFixed(1)}%</td>
                        <td className="py-3 pl-4 text-right font-semibold">
                          {s.malloc_m_ops > 0 ? `${(s.arenix_m_ops / s.malloc_m_ops).toFixed(1)}x` : '—'}
                        </td>
                      </tr>
                    ))}
                  </tbody>
                </table>
              </div>
            )}
          </div>
        </div>
      </div>
    );
  };

  const renderRuntime = () => (
    <div className="space-y-6">
      <div className="tw-card overflow-hidden">
        <div className="px-6 py-4 border-b border-[var(--divider)] flex flex-wrap items-center justify-between gap-3">
          <div>
            <h2 className="text-[15px] font-semibold tracking-[-0.015em]">Cache Architecture</h2>
            <p className="text-xs text-[var(--ink-3)] mt-0.5">Live telemetry across all 5 caching and locality layers</p>
          </div>
          <button
            type="button"
            onClick={clearCache}
            className="tw-btn-secondary h-8 px-3 text-xs font-medium inline-flex items-center gap-1.5 cursor-pointer"
          >
            <Trash2 className="w-3.5 h-3.5" /> Clear caches
          </button>
        </div>
        <div className="overflow-x-auto">
          <table className="w-full text-left border-collapse text-[13px]">
            <thead>
              <tr className="text-[11px] font-medium uppercase tracking-wider text-[var(--ink-3)] border-b border-[var(--divider)]">
                <th scope="col" className="py-3 px-6">Layer</th>
                <th scope="col" className="py-3 px-4">Status</th>
                <th scope="col" className="py-3 px-4">Live Metric</th>
                <th scope="col" className="py-3 px-6">Mechanism</th>
              </tr>
            </thead>
            <tbody className="divide-y divide-[var(--divider)]">
              <tr className="hover:bg-[var(--surface-hover)]">
                <td className="py-3.5 px-6 font-medium">1. C++ Arena 64 B Locality</td>
                <td className="py-3.5 px-4"><StatusPill status="OK" /></td>
                <td className="py-3.5 px-4 font-mono text-xs">64 B aligned slabs</td>
                <td className="py-3.5 px-6 text-xs text-[var(--ink-2)]">Inline bump pointer, RetainBlocks reset, ThreadLocalRegion alignas(64).</td>
              </tr>
              <tr className="hover:bg-[var(--surface-hover)]">
                <td className="py-3.5 px-6 font-medium">2. Rust 250 ms Status TTL Cache</td>
                <td className="py-3.5 px-4"><StatusPill status="OK" /></td>
                <td className="py-3.5 px-4 font-mono text-xs tabular-nums">
                  {cache.hits ?? 0} hit / {cache.misses ?? 0} miss ({Number(cache.hit_rate_pct || 0).toFixed(1)}%)
                </td>
                <td className="py-3.5 px-6 text-xs text-[var(--ink-2)]">In-RAM snapshot cache with TCP_NODELAY and single-write coalescing.</td>
              </tr>
              <tr className="hover:bg-[var(--surface-hover)]">
                <td className="py-3.5 px-6 font-medium">3. HTTP ETag / 304 Conditional</td>
                <td className="py-3.5 px-4"><StatusPill status="OK" /></td>
                <td className="py-3.5 px-4 font-mono text-xs tabular-nums">{cache.not_modified_304 ?? 0} × 304 served</td>
                <td className="py-3.5 px-6 text-xs text-[var(--ink-2)]">FNV-1a 64-bit ETag skips JSON parsing and sends 0 body bytes when unchanged.</td>
              </tr>
              <tr className="hover:bg-[var(--surface-hover)]">
                <td className="py-3.5 px-6 font-medium">4. Docker RAM tmpfs Cache</td>
                <td className="py-3.5 px-4"><StatusPill status={cg.tmpfs_cache_active ? 'OK' : 'UNKNOWN'} /></td>
                <td className="py-3.5 px-4 font-mono text-xs tabular-nums">
                  {cache.tmpfs_files ?? 0} file(s) &middot; {fmtBytes(cache.tmpfs_bytes ?? 0)} &middot; {cache.tmpfs_hits ?? 0} hit
                </td>
                <td className="py-3.5 px-6 text-xs text-[var(--ink-2)]">
                  Persists benchmark JSON atomically in <code className="font-mono">{tmpfsDir}</code>; pre-warms on startup.
                </td>
              </tr>
              <tr className="hover:bg-[var(--surface-hover)]">
                <td className="py-3.5 px-6 font-medium">5. Hardware CPU L1d / LLC (perf)</td>
                <td className="py-3.5 px-4"><StatusPill status={data?.perf?.status === 'OK' ? 'OK' : 'UNKNOWN'} /></td>
                <td className="py-3.5 px-4 font-mono text-xs">{data?.perf?.status === 'OK' ? 'enabled' : 'restricted'}</td>
                <td className="py-3.5 px-6 text-xs text-[var(--ink-2)]">{data?.perf?.detail || 'perf_event_paranoid blocks unprivileged counters.'}</td>
              </tr>
            </tbody>
          </table>
        </div>
      </div>

      <div className="grid grid-cols-1 lg:grid-cols-2 gap-6">
        <div className="tw-card overflow-hidden">
          <div className="px-6 py-4 border-b border-[var(--divider)] flex items-center gap-2">
            <HardDrive className="w-4 h-4 text-[var(--ink-3)]" />
            <h2 className="text-[15px] font-semibold tracking-[-0.015em]">Host Memory</h2>
          </div>
          <div className="p-6 space-y-4">
            <div className="text-[32px] leading-none font-semibold tracking-[-0.035em] tabular-nums">
              {hostMem.total_kib ? `${Number(hostMem.used_pct || 0).toFixed(1)}%` : '—'}
              <span className="text-sm font-normal text-[var(--ink-3)] ml-2">used</span>
            </div>
            <div className="divide-y divide-[var(--divider)] text-xs font-mono tabular-nums">
              {[
                ['Total RAM', hostMem.total_kib ? fmtBytes(hostMem.total_kib * 1024) : '—'],
                ['Available', hostMem.available_kib ? fmtBytes(hostMem.available_kib * 1024) : '—'],
                ['Used', hostMem.used_kib ? fmtBytes(hostMem.used_kib * 1024) : '—'],
                ['Swap Free / Total', hostMem.swap_total_kib ? `${fmtBytes(hostMem.swap_free_kib * 1024)} / ${fmtBytes(hostMem.swap_total_kib * 1024)}` : '0 B'],
              ].map(([k, v]) => (
                <div key={k} className="py-2.5 flex justify-between">
                  <span className="font-sans text-[var(--ink-2)]">{k}</span>
                  <span className="font-medium text-[var(--ink)]">{v}</span>
                </div>
              ))}
            </div>
          </div>
        </div>

        <div className="tw-card overflow-hidden">
          <div className="px-6 py-4 border-b border-[var(--divider)] flex items-center gap-2">
            <Container className="w-4 h-4 text-[var(--ink-3)]" />
            <h2 className="text-[15px] font-semibold tracking-[-0.015em]">Docker Runtime (cgroup v2)</h2>
          </div>
          <div className="p-6 space-y-4">
            <div className="text-[32px] leading-none font-semibold tracking-[-0.035em] tabular-nums">
              {cg.active && cg.max_bytes ? `${Number(cg.used_pct || 0).toFixed(1)}%` : 'Host'}
              <span className="text-sm font-normal text-[var(--ink-3)] ml-2">
                {cg.active && cg.max_bytes ? `of ${fmtBytes(cg.max_bytes)}` : 'unconstrained'}
              </span>
            </div>
            <div className="divide-y divide-[var(--divider)] text-xs font-mono tabular-nums">
              {[
                ['Anonymous Memory', cg.active ? fmtBytes(cg.anon_bytes) : '—'],
                ['Linux Page Cache', cg.active ? fmtBytes(cg.file_cache_bytes) : '—'],
                ['Swap Current / Max', cg.active ? `${fmtBytes(cg.swap_current_bytes)} / ${cg.swap_max_bytes ? fmtBytes(cg.swap_max_bytes) : 'max'}` : '—'],
                ['RAM tmpfs Mount', cg.tmpfs_cache_active ? '/tmp/arenix-cache (active)' : 'not mounted'],
              ].map(([k, v]) => (
                <div key={k} className="py-2.5 flex justify-between">
                  <span className="font-sans text-[var(--ink-2)]">{k}</span>
                  <span className="font-medium text-[var(--ink)]">{v}</span>
                </div>
              ))}
            </div>
          </div>
        </div>
      </div>

      <div className="tw-card p-6 grid grid-cols-1 sm:grid-cols-2 lg:grid-cols-3 gap-5 text-xs">
        {[
          [ShieldCheck, 'Loopback-Only Binding', `${data?.security?.bind || '127.0.0.1:7878'} only — non-loopback addresses are rejected at startup.`],
          [Database, 'User-Isolated Telemetry', '/tmp/arenix-<uid> (0700 dir, 0600 files, O_NOFOLLOW atomic rename).'],
          [CheckCircle2, 'Hardened Sandbox', 'Non-root UID 1000, read_only rootfs, cap_drop ALL, no /dev/mem.'],
        ].map(([Icon, title, desc]) => (
          <div key={title} className="flex gap-3">
            <div className="w-8 h-8 rounded-xl bg-[var(--surface-muted)] flex items-center justify-center shrink-0 text-[var(--ink-2)]">
              <Icon className="w-4 h-4" />
            </div>
            <div>
              <div className="font-semibold text-[var(--ink)]">{title}</div>
              <p className="text-[var(--ink-3)] mt-0.5 leading-relaxed">{desc}</p>
            </div>
          </div>
        ))}
      </div>
    </div>
  );

  return (
    <div className="min-h-screen flex flex-col">
      <a href="#main-content" className="skip-link">Skip to content</a>

      {/* Frosted macOS-style toolbar */}
      <header className="sticky top-0 z-30 tw-header">
        <div className="w-full max-w-[1680px] mx-auto px-4 sm:px-6 lg:px-8 h-14 flex items-center justify-between gap-4">
          <div className="flex items-center gap-5 xl:gap-6 min-w-0">
            <button
              type="button"
              onClick={() => setTab('overview')}
              className="flex items-center gap-2.5 cursor-pointer shrink-0 rounded-full pr-1"
            >
              <span className="w-7 h-7 rounded-[9px] bg-[var(--btn-bg)] text-[var(--btn-fg)] flex items-center justify-center text-xs font-bold tracking-tight shadow-sm">
                A
              </span>
              <span className="text-[15px] font-semibold tracking-[-0.02em]">Arenix</span>
            </button>

            <nav aria-label="Main navigation" className="hidden lg:flex tw-seg items-center shrink-0">
              {TABS.map((t) => {
                const active = tab === t.id;
                return (
                  <button
                    key={t.id}
                    type="button"
                    aria-current={active ? 'page' : undefined}
                    onClick={() => setTab(t.id)}
                    className={`min-h-[28px] px-3.5 py-1.5 text-xs font-medium cursor-pointer transition-all whitespace-nowrap inline-flex items-center ${
                      active ? 'tw-seg-active' : 'text-[var(--ink-3)] hover:text-[var(--ink)]'
                    }`}
                  >
                    {t.label}
                  </button>
                );
              })}
            </nav>
          </div>

          <div className="flex items-center gap-2 shrink-0">
            <span className="hidden xl:inline-flex items-center gap-1.5 px-2.5 py-1 rounded-full bg-[var(--surface-muted)] text-[11px] font-mono tabular-nums text-[var(--ink-2)]">
              <span className={`w-1.5 h-1.5 rounded-full ${streamMode === 'SSE' ? 'bg-emerald-500' : liveRunning ? 'bg-amber-500' : 'bg-neutral-400'}`} />
              {streamMode}
              {netMeta.serverMs !== null && streamMode !== 'SSE' ? ` · ${netMeta.serverMs.toFixed(2)} ms` : ''}
            </span>

            <button
              type="button"
              onClick={() => setPaletteOpen(true)}
              aria-label="Open command palette"
              className="tw-btn-secondary hidden sm:inline-flex h-8 px-2.5 text-xs font-medium items-center gap-1.5 cursor-pointer text-[var(--ink-2)]"
            >
              <Command className="w-3.5 h-3.5" />
              <span className="hidden md:inline font-mono text-[11px]">K</span>
            </button>

            <select
              aria-label="Polling interval"
              value={intervalMs}
              onChange={(e) => setIntervalMs(Number(e.target.value))}
              className="tw-control hidden sm:block h-8 px-2.5 text-xs font-medium"
            >
              <option value={1000}>1s poll</option>
              <option value={2000}>2s poll</option>
              <option value={5000}>5s poll</option>
              <option value={0}>Paused</option>
            </select>

            <button
              type="button"
              onClick={() => setTheme(theme === 'dark' ? 'light' : 'dark')}
              aria-label={`Switch to ${theme === 'dark' ? 'light' : 'dark'} theme`}
              className="tw-btn-secondary h-8 w-8 flex items-center justify-center cursor-pointer"
            >
              {theme === 'dark' ? <Sun className="w-4 h-4" /> : <Moon className="w-4 h-4" />}
            </button>

            <button
              type="button"
              onClick={toggleLive}
              className="tw-btn-secondary h-8 px-3 text-xs font-medium inline-flex items-center gap-1.5 cursor-pointer"
            >
              {liveRunning ? <Square className="w-3 h-3 fill-current" /> : <Play className="w-3 h-3 fill-current" />}
              <span className="hidden sm:inline">{liveRunning ? 'Pause' : 'Start'}</span>
            </button>

            <button
              type="button"
              disabled={benchBusy}
              onClick={runBench}
              className="tw-btn-primary h-8 px-3.5 text-xs font-semibold inline-flex items-center gap-1.5 disabled:opacity-50 cursor-pointer whitespace-nowrap"
            >
              <Zap className="w-3.5 h-3.5" />
              <span>{benchBusy ? 'Running…' : 'Run bench'}</span>
            </button>
          </div>
        </div>

        <nav aria-label="Mobile navigation" className="lg:hidden px-4 sm:px-6 pb-2.5 flex gap-1.5 overflow-x-auto no-scrollbar">
          {TABS.map((t) => {
            const active = tab === t.id;
            return (
              <button
                key={t.id}
                type="button"
                aria-current={active ? 'page' : undefined}
                onClick={() => setTab(t.id)}
                className={`min-h-[30px] px-3.5 py-1.5 rounded-full text-xs font-medium whitespace-nowrap cursor-pointer transition-colors ${
                  active ? 'bg-[var(--btn-bg)] text-[var(--btn-fg)]' : 'bg-[var(--surface-muted)] text-[var(--ink-2)]'
                }`}
              >
                {t.label}
              </button>
            );
          })}
        </nav>
      </header>

      <main id="main-content" tabIndex={-1} className="flex-1 w-full max-w-[1680px] mx-auto px-4 sm:px-6 lg:px-8 py-7 sm:py-9 space-y-6 focus:outline-none">
        <div className="flex flex-wrap items-end justify-between gap-4">
          <div>
            <div className="inline-flex items-center gap-2 text-xs text-[var(--ink-3)] font-medium mb-1">
              <span className={`w-1.5 h-1.5 rounded-full ${liveRunning ? 'bg-emerald-500' : 'bg-neutral-400'}`} />
              <span>{liveRunning ? 'Live telemetry active' : 'Snapshot idle'}</span>
              <span>&middot;</span>
              <span className="font-mono">{data?.security?.bind || '127.0.0.1:7878'}</span>
            </div>
            <h1 className="text-[28px] leading-tight font-bold tracking-[-0.03em] text-[var(--ink)]">
              {tab === 'overview' && 'System Overview'}
              {tab === 'memory' && 'Memory Map'}
              {tab === 'benchmarks' && 'Benchmarks'}
              {tab === 'checks' && 'Health Checks'}
              {tab === 'runtime' && 'Cache & Runtime'}
            </h1>
          </div>

          <a
            href="/api/report"
            download="arenix-report.json"
            className="tw-btn-secondary h-8 px-3.5 text-xs font-medium inline-flex items-center gap-1.5"
          >
            <Download className="w-3.5 h-3.5" />
            Export JSON
          </a>
        </div>

        {toast && (
          <div
            role="status"
            aria-live="polite"
            className={`px-4 py-2.5 rounded-2xl text-xs font-medium flex items-center justify-between gap-3 ${
              toast.isError
                ? 'bg-rose-50 text-rose-700 ring-1 ring-rose-200 dark:bg-rose-500/12 dark:text-rose-300 dark:ring-rose-500/25'
                : 'bg-[var(--surface)] text-[var(--ink)] shadow-sm ring-1 ring-[var(--ring-strong)]'
            }`}
          >
            <span>{toast.text}</span>
            <button
              type="button"
              onClick={() => setToast(null)}
              aria-label="Dismiss notification"
              className="p-1 rounded-full hover:bg-[var(--surface-muted)] cursor-pointer text-[var(--ink-3)] hover:text-[var(--ink)]"
            >
              <X className="w-3.5 h-3.5" />
            </button>
          </div>
        )}

        {tab === 'overview' && (
          <div className="space-y-6">
            {!data ? (
              <section aria-label="Loading telemetry" className="grid grid-cols-1 sm:grid-cols-2 xl:grid-cols-4 gap-5">
                {[0, 1, 2, 3].map((k) => (
                  <div key={k} className="tw-card p-6 space-y-4">
                    <div className="tw-skeleton h-3 w-24" />
                    <div className="tw-skeleton h-8 w-32" />
                    <div className="tw-skeleton h-9 w-full" />
                  </div>
                ))}
              </section>
            ) : (
              <section aria-label="Key performance metrics" className="grid grid-cols-1 sm:grid-cols-2 xl:grid-cols-4 gap-5">
                <button
                  type="button"
                  onClick={() => setTab('benchmarks')}
                  className="tw-card tw-card-interactive p-5 flex flex-col justify-between gap-4 group"
                >
                  <div className="flex items-center justify-between w-full">
                    <span className="text-xs font-medium text-[var(--ink-2)] flex items-center gap-1">
                      Alloc Latency
                      <ChevronRight className="w-3 h-3 text-[var(--ink-3)] opacity-0 group-hover:opacity-100 transition-opacity" />
                    </span>
                    <span className="w-7 h-7 rounded-xl bg-[var(--accent-soft)] text-[var(--accent-ink)] flex items-center justify-center">
                      <Zap className="w-3.5 h-3.5" />
                    </span>
                  </div>
                  <div className="w-full">
                    <div className="flex flex-wrap items-baseline gap-x-2 gap-y-1">
                      <span className="text-[32px] leading-none font-semibold tracking-[-0.035em] tabular-nums">
                        {allocNs > 0 ? `${allocNs.toFixed(2)}` : '—'}
                      </span>
                      <span className="text-sm text-[var(--ink-3)] font-medium">ns</span>
                      {mallocSpeedup > 0 && (
                        <span className="ml-auto inline-flex items-center gap-0.5 text-[11px] font-semibold px-2 py-0.5 rounded-full bg-emerald-50 text-emerald-700 dark:bg-emerald-500/15 dark:text-emerald-300 whitespace-nowrap">
                          <ArrowUpRight className="w-3 h-3" />
                          {mallocSpeedup.toFixed(1)}x vs malloc
                        </span>
                      )}
                    </div>
                    <p className="text-xs text-[var(--ink-3)] mt-1.5 font-mono tabular-nums">
                      {pmrSpeedup > 0 ? `${pmrSpeedup.toFixed(2)}x vs std::pmr` : 'Waiting for telemetry'}
                    </p>
                  </div>
                  <MiniSpark values={allocSpark} color="var(--series-1)" />
                </button>

                <button
                  type="button"
                  onClick={() => setTab('memory')}
                  className="tw-card tw-card-interactive p-5 flex flex-col justify-between gap-4 group"
                >
                  <div className="flex items-center justify-between w-full">
                    <span className="text-xs font-medium text-[var(--ink-2)] flex items-center gap-1">
                      Region Utilization
                      <ChevronRight className="w-3 h-3 text-[var(--ink-3)] opacity-0 group-hover:opacity-100 transition-opacity" />
                    </span>
                    <span className="w-7 h-7 rounded-xl bg-[var(--surface-muted)] text-[var(--ink-2)] flex items-center justify-center">
                      <Layers className="w-3.5 h-3.5" />
                    </span>
                  </div>
                  <div className="w-full">
                    <div className="flex items-baseline gap-2">
                      <span className="text-[32px] leading-none font-semibold tracking-[-0.035em] tabular-nums">
                        {regionUtil !== null ? `${regionUtil.toFixed(1)}` : '—'}
                      </span>
                      <span className="text-sm text-[var(--ink-3)] font-medium">%</span>
                      {stats && (
                        <span className="ml-auto text-[11px] font-medium font-mono px-2 py-0.5 rounded-full bg-[var(--surface-muted)] text-[var(--ink-2)]">
                          {stats.active_blocks} slabs
                        </span>
                      )}
                    </div>
                    <p className="text-xs text-[var(--ink-3)] mt-1.5 font-mono tabular-nums">
                      {stats ? `${fmtBytes(stats.used_bytes)} of ${fmtBytes(stats.total_capacity)}` : 'No active snapshot'}
                    </p>
                  </div>
                  <MiniSpark values={utilSpark} max={100} color="var(--series-1)" />
                </button>

                <button
                  type="button"
                  onClick={() => setTab('memory')}
                  className="tw-card tw-card-interactive p-5 flex flex-col justify-between gap-4 group"
                >
                  <div className="flex items-center justify-between w-full">
                    <span className="text-xs font-medium text-[var(--ink-2)] flex items-center gap-1">
                      Alignment Overhead
                      <ChevronRight className="w-3 h-3 text-[var(--ink-3)] opacity-0 group-hover:opacity-100 transition-opacity" />
                    </span>
                    <span className="w-7 h-7 rounded-xl bg-amber-50 text-amber-700 dark:bg-amber-500/14 dark:text-amber-400 flex items-center justify-center">
                      <Gauge className="w-3.5 h-3.5" />
                    </span>
                  </div>
                  <div className="w-full">
                    <div className="flex items-baseline gap-2">
                      <span className="text-[32px] leading-none font-semibold tracking-[-0.035em] tabular-nums">
                        {padPct !== null ? padPct.toFixed(2) : '—'}
                      </span>
                      <span className="text-sm text-[var(--ink-3)] font-medium">%</span>
                      <span className={`ml-auto text-[11px] font-medium px-2 py-0.5 rounded-full ${padBadge.cls}`}>
                        {padBadge.label}
                      </span>
                    </div>
                    <p className="text-xs text-[var(--ink-3)] mt-1.5 font-mono tabular-nums">
                      {stats ? `${fmtBytes(stats.alignment_padding)} padding` : '64 B slab aligned'}
                    </p>
                  </div>
                  <MiniSpark values={padSpark} max={10} color="var(--series-pad)" />
                </button>

                <button
                  type="button"
                  onClick={() => setTab('runtime')}
                  className="tw-card tw-card-interactive p-5 flex flex-col justify-between gap-4 group"
                >
                  <div className="flex items-center justify-between w-full">
                    <span className="text-xs font-medium text-[var(--ink-2)] flex items-center gap-1">
                      Cache &amp; System
                      <ChevronRight className="w-3 h-3 text-[var(--ink-3)] opacity-0 group-hover:opacity-100 transition-opacity" />
                    </span>
                    <span className="w-7 h-7 rounded-xl bg-[var(--surface-muted)] text-[var(--ink-2)] flex items-center justify-center">
                      <Activity className="w-3.5 h-3.5" />
                    </span>
                  </div>
                  <div className="w-full">
                    <div className="flex items-baseline gap-2">
                      <span className="text-[32px] leading-none font-semibold tracking-[-0.035em] tabular-nums">
                        {summary.ok ?? 0}
                      </span>
                      <span className="text-sm text-[var(--ink-3)] font-medium">/ {allChecks.length || 0} ok</span>
                      <span className="ml-auto text-[11px] font-medium font-mono px-2 py-0.5 rounded-full bg-[var(--surface-muted)] text-[var(--ink-2)]">
                        {Number(cache.hit_rate_pct || 0).toFixed(0)}% hit
                      </span>
                    </div>
                    <p className="text-xs text-[var(--ink-3)] mt-1.5 font-mono tabular-nums">
                      Docker {cg.active && cg.max_bytes ? `${fmtBytes(cg.current_bytes)} / ${fmtBytes(cg.max_bytes)}` : 'host mode'}
                    </p>
                  </div>
                  <MiniSpark values={hostSpark} max={100} color="var(--series-1)" />
                </button>
              </section>
            )}

            <section className="grid grid-cols-1 lg:grid-cols-2 gap-5">
              <div className="tw-card p-6 space-y-4">
                <div>
                  <h2 className="text-[15px] font-semibold tracking-[-0.015em]">Utilization &amp; Padding</h2>
                  <p className="text-xs text-[var(--ink-3)] mt-0.5">Hover chart to inspect historical readings</p>
                </div>
                <SmoothAreaChart
                  points={trend}
                  yMax={100}
                  unit="%"
                  ariaLabel="Smooth utilization and padding trend"
                  series={[
                    { key: 'util', label: 'Utilization', color: 'var(--series-1)', area: true, decimals: 1 },
                    { key: 'pad', label: 'Padding', color: 'var(--series-pad)', area: false, decimals: 2 },
                  ]}
                />
              </div>

              <div className="tw-card p-6 space-y-4">
                <div>
                  <h2 className="text-[15px] font-semibold tracking-[-0.015em]">Allocation Latency</h2>
                  <p className="text-xs text-[var(--ink-3)] mt-0.5">Arenix bump allocation vs std::pmr baseline</p>
                </div>
                <SmoothAreaChart
                  points={trend}
                  unit=" ns"
                  ariaLabel="Smooth allocation latency comparison trend"
                  series={[
                    { key: 'allocNs', label: 'Arenix', color: 'var(--series-1)', area: true, decimals: 2 },
                    { key: 'pmrNs', label: 'std::pmr', color: 'var(--series-2)', area: false, dashed: true, decimals: 2 },
                  ]}
                />
              </div>
            </section>

            {renderChecksCard(allChecks, false)}
            {renderMemorySection()}
          </div>
        )}

        {tab === 'memory' && renderMemorySection()}
        {tab === 'benchmarks' && renderBenchmarks()}
        {tab === 'checks' && renderChecksCard(filteredChecks, true)}
        {tab === 'runtime' && renderRuntime()}
      </main>

      <footer className="border-t border-[var(--divider)] py-5 px-4 sm:px-6 lg:px-8 mt-6">
        <div className="w-full max-w-[1680px] mx-auto flex flex-wrap items-center justify-between gap-2 text-xs text-[var(--ink-3)]">
          <span>Arenix Studio &middot; Last updated {lastUpdated}</span>
          <span className="font-mono text-[11px]">Loopback only &middot; Zero external requests &middot; React 19 &amp; Tailwind CSS v4</span>
        </div>
      </footer>

      <CommandPalette open={paletteOpen} onClose={() => setPaletteOpen(false)} actions={paletteActions} />
    </div>
  );
}
