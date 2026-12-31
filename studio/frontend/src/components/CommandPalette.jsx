import { useEffect, useMemo, useRef, useState } from 'react';
import { CornerDownLeft, Search, X } from 'lucide-react';

export default function CommandPalette({ open, onClose, actions }) {
  const [query, setQuery] = useState('');
  const [activeIdx, setActiveIdx] = useState(0);
  const inputRef = useRef(null);
  const dialogRef = useRef(null);
  const prevFocusRef = useRef(null);

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    if (!q) return actions;
    return actions.filter(
      (a) =>
        a.label.toLowerCase().includes(q) ||
        (a.group && a.group.toLowerCase().includes(q)) ||
        (a.keywords && a.keywords.toLowerCase().includes(q))
    );
  }, [actions, query]);

  useEffect(() => {
    if (open) {
      prevFocusRef.current = document.activeElement;
      setQuery('');
      setActiveIdx(0);
      const id = window.setTimeout(() => inputRef.current?.focus(), 16);
      return () => window.clearTimeout(id);
    }
    if (prevFocusRef.current && typeof prevFocusRef.current.focus === 'function') {
      prevFocusRef.current.focus();
      prevFocusRef.current = null;
    }
  }, [open]);

  useEffect(() => {
    if (activeIdx >= filtered.length) {
      setActiveIdx(Math.max(0, filtered.length - 1));
    }
  }, [filtered.length, activeIdx]);

  if (!open) return null;

  const onKeyDown = (e) => {
    if (e.key === 'Escape') {
      e.preventDefault();
      onClose();
    } else if (e.key === 'Tab' && dialogRef.current) {
      const focusables = dialogRef.current.querySelectorAll('button, input');
      if (focusables.length === 0) return;
      const first = focusables[0];
      const last = focusables[focusables.length - 1];
      if (e.shiftKey && document.activeElement === first) {
        e.preventDefault();
        last.focus();
      } else if (!e.shiftKey && document.activeElement === last) {
        e.preventDefault();
        first.focus();
      }
    } else if (e.key === 'ArrowDown') {
      e.preventDefault();
      setActiveIdx((i) => (filtered.length ? (i + 1) % filtered.length : 0));
    } else if (e.key === 'ArrowUp') {
      e.preventDefault();
      setActiveIdx((i) => (filtered.length ? (i - 1 + filtered.length) % filtered.length : 0));
    } else if (e.key === 'Enter' && filtered[activeIdx]) {
      e.preventDefault();
      const act = filtered[activeIdx];
      onClose();
      act.run();
    }
  };

  return (
    <div
      className="fixed inset-0 z-50 flex items-start justify-center pt-[12vh] px-4 bg-black/35 backdrop-blur-sm"
      onMouseDown={(e) => {
        if (e.target === e.currentTarget) onClose();
      }}
    >
      <div
        ref={dialogRef}
        role="dialog"
        aria-modal="true"
        aria-label="Command palette"
        onKeyDown={onKeyDown}
        className="w-full max-w-lg rounded-[20px] bg-[var(--surface-glass)] backdrop-blur-2xl shadow-2xl ring-1 ring-[var(--ring-strong)] overflow-hidden"
      >
        <div className="flex items-center gap-3 px-4 py-3.5 border-b border-[var(--divider)]">
          <Search className="w-4 h-4 text-[var(--ink-3)] shrink-0" />
          <input
            ref={inputRef}
            type="text"
            value={query}
            onChange={(e) => {
              setQuery(e.target.value);
              setActiveIdx(0);
            }}
            placeholder="Search commands, views, or exports…"
            aria-label="Search commands"
            className="flex-1 bg-transparent px-2 py-1 -mx-1 rounded-lg text-[14px] text-[var(--ink)] placeholder:text-[var(--ink-3)] focus:outline-none"
          />
          <button
            type="button"
            onClick={onClose}
            aria-label="Close command palette"
            className="p-1.5 rounded-full text-[var(--ink-3)] hover:text-[var(--ink)] hover:bg-[var(--surface-muted)] cursor-pointer transition-colors"
          >
            <X className="w-4 h-4" />
          </button>
        </div>

        <ul role="listbox" className="max-h-[540px] overflow-y-auto no-scrollbar p-2 space-y-0.5">
          {filtered.length === 0 ? (
            <li className="px-4 py-8 text-center text-xs text-[var(--ink-3)]">
              No matching commands.
            </li>
          ) : (
            filtered.map((item, idx) => {
              const Icon = item.icon;
              const selected = idx === activeIdx;
              return (
                <li key={item.id} role="option" aria-selected={selected}>
                  <button
                    type="button"
                    onMouseEnter={() => setActiveIdx(idx)}
                    onClick={() => {
                      onClose();
                      item.run();
                    }}
                    className={`w-full px-3.5 py-2.5 rounded-xl flex items-center justify-between gap-3 text-left text-[13px] cursor-pointer transition-colors ${
                      selected
                        ? 'bg-[var(--accent-soft)] text-[var(--accent-ink)]'
                        : 'text-[var(--ink)] hover:bg-[var(--surface-hover)]'
                    }`}
                  >
                    <span className="flex items-center gap-3 min-w-0">
                      {Icon && <Icon className="w-4 h-4 shrink-0 opacity-85" />}
                      <span className="font-medium truncate">{item.label}</span>
                      {item.group && (
                        <span className="text-[11px] text-[var(--ink-3)] font-normal shrink-0">
                          {item.group}
                        </span>
                      )}
                    </span>
                    {selected && <CornerDownLeft className="w-3.5 h-3.5 shrink-0 opacity-80" />}
                  </button>
                </li>
              );
            })
          )}
        </ul>

        <div className="px-4 py-2.5 border-t border-[var(--divider)] flex items-center justify-between text-[11px] text-[var(--ink-3)]">
          <span>↑↓ navigate &middot; Enter run &middot; Esc close</span>
          <span className="tw-kbd font-mono px-1.5 py-0.5 text-[10.5px]">Ctrl K</span>
        </div>
      </div>
    </div>
  );
}
