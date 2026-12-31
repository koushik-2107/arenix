export function fmtBytes(bytes) {
  const n = Number(bytes || 0);
  if (n >= 1024 * 1024) return `${(n / (1024 * 1024)).toFixed(1)} MiB`;
  if (n >= 1024) {
    const kib = n / 1024;
    return kib >= 1023.95 ? `${(n / (1024 * 1024)).toFixed(1)} MiB` : `${kib.toFixed(1)} KiB`;
  }
  return `${n} B`;
}

export function buildConsoleText(primary, alive, ageMs, perf) {
  if (!primary || !primary.stats) {
    return [
      'Awaiting region telemetry snapshot.',
      'Click "Start Live" or run:',
      '  ./build/arenix-stat --watch --publish /tmp/arenix-$UID/live_session.json',
    ].join('\n');
  }
  const s = primary.stats;
  const m = primary.metrics || {};
  const util = s.total_capacity > 0 ? (s.used_bytes / s.total_capacity) * 100 : 0;
  const padPct = s.used_bytes > 0 ? (s.alignment_padding / s.used_bytes) * 100 : 0;
  const filled = Math.max(0, Math.min(10, Math.round(util / 10)));
  const bar = `[${'#'.repeat(filled)}${'.'.repeat(10 - filled)}]`;
  const speedup = m.alloc_ns > 0 ? `${(m.malloc_alloc_ns / m.alloc_ns).toFixed(1)}x` : '—';
  const pmrRatio = m.alloc_ns > 0 ? `${(m.pmr_alloc_ns / m.alloc_ns).toFixed(1)}x` : '—';
  const lvlMatch = perf?.detail?.match(/perf_event_paranoid=(\d+)/);
  const perfLine =
    perf && perf.status === 'OK'
      ? 'enabled'
      : lvlMatch
        ? `restricted (lvl=${lvlMatch[1]})`
        : 'restricted';
  const stateTag = alive ? 'LIVE' : 'STALE';
  const colL = 28;
  const colR = 28;
  const cell = (lbl, val, w) => `${lbl} ${String(val).slice(0, w - lbl.length - 1)}`.padEnd(w);
  const fullW = colL + colR + 3; // inner width between outer vertical bars
  const hdr = `ARENIX-STAT  policy=${primary.growth_policy || '?'}  ${stateTag} ${ageMs}ms`;

  return [
    `+${'-'.repeat(fullW + 2)}+`,
    `| ${hdr.slice(0, fullW).padEnd(fullW)} |`,
    `+${'-'.repeat(colL + 2)}+${'-'.repeat(colR + 2)}+`,
    `| ${cell('Blocks  ', `${s.active_blocks} active`, colL)} | ${cell('Init Cap ', fmtBytes(s.initial_capacity), colR)} |`,
    `| ${cell('Capacity', fmtBytes(s.total_capacity), colL)} | ${cell('Used/Peak', `${fmtBytes(s.used_bytes)}/${fmtBytes(s.peak_bytes)}`, colR)} |`,
    `| ${cell('Util    ', `${util.toFixed(1)}% ${bar}`, colL)} | ${cell('Growth   ', `${s.growth_events} events`, colR)} |`,
    `| ${cell('Padding ', `${padPct.toFixed(1)}% (${fmtBytes(s.alignment_padding)})`, colL)} | ${cell('OK / Err ', `${s.successful_allocations}/${s.failed_allocations}`, colR)} |`,
    `+${'-'.repeat(colL + 2)}+${'-'.repeat(colR + 2)}+`,
    `| ${cell('Alloc   ', `${Number(m.alloc_ns || 0).toFixed(2)} ns`, colL)} | ${cell('vs malloc', speedup, colR)} |`,
    `| ${cell('Thruput ', `${Number(m.throughput_m || 0).toFixed(1)}M/s`, colL)} | ${cell('vs pmr   ', pmrRatio, colR)} |`,
    `| ${cell('Ckpt/Rb ', `${s.checkpoints_created} / ${s.rollbacks}`, colL)} | ${cell('L1d perf ', perfLine, colR)} |`,
    `+${'-'.repeat(fullW + 2)}+`,
  ].join('\n');
}

export async function api(path, options = {}) {
  const { etag, signal, headers, ...rest } = options;
  const reqHeaders = { 'Content-Type': 'application/json', ...(headers || {}) };
  if (etag) {
    reqHeaders['If-None-Match'] = etag;
  }
  const resp = await fetch(path, {
    credentials: 'same-origin',
    headers: reqHeaders,
    signal,
    ...rest,
  });
  if (resp.status === 401) {
    window.location.reload();
    throw new Error('Unauthorized');
  }

  const timingHdr = resp.headers.get('server-timing') || '';
  const match = timingHdr.match(/dur=([0-9.]+)/);
  const meta = {
    etag: resp.headers.get('etag') || null,
    cache: resp.status === 304 ? '304' : resp.headers.get('x-arenix-cache') || 'LIVE',
    serverMs: match ? Number(match[1]) : null,
    notModified: resp.status === 304,
  };

  if (resp.status === 304) {
    return { data: null, meta };
  }
  const data = await resp.json().catch(() => ({}));
  if (!resp.ok) {
    throw new Error(data.error || `HTTP ${resp.status}`);
  }
  return { data, meta };
}
