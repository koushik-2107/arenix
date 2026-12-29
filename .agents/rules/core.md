---
description: Universal, industry-level engineering rules for architecture, quality, security, verification, and lightweight context preservation.
---

# Core Engineering Rules

## 1. Architecture & Code Quality
- **Respect existing architecture**: Inspect the repository's stack, conventions, directory structure, and existing helpers before writing code. Extend established patterns rather than inventing parallel ones.
- **Simplicity first (YAGNI)**: Implement the smallest clean solution that fully meets requirements. Avoid speculative abstractions, premature generalization, wrapper bloat, and unrequested features.
- **Modularity & clarity**: Keep functions focused with shallow nesting and early returns. Deduplicate shared logic into cohesive helpers. Name symbols for domain intent.
- **Documentation integrity**: Preserve existing comments and docstrings unrelated to your changes. Document non-obvious *why* decisions, public contracts, and invariants.

## 2. Unified Full-Stack, Data, AI & DevOps Discipline
- **End-to-end coherence**: Treat frontend, backend, database, AI/ML pipelines, and infrastructure as one connected system. Keep data contracts, types, validation, and error handling consistent across boundaries.
- **API & data integrity**: Validate all external inputs at boundaries, use parameterized queries/ORM bindings, enforce schema migrations safely (backward-compatible when needed), and design idempotent, resilient endpoints.
- **AI/ML rigor**: Treat prompts, model configs, evaluation datasets, and retrieval pipelines as versioned code. Control latency, token cost, and failure modes (timeouts, fallbacks, structured output validation).
- **DevOps & reliability**: Keep configuration externalized (environment variables, never hardcoded secrets), ensure health checks and structured logging, and design for graceful degradation.

## 3. Security, Performance & Accessibility
- **Security by default**: Apply least privilege, never commit or log secrets, sanitize/encode outputs, enforce auth/authz on every protected path, and pin/audit dependencies.
- **Scalability & performance**: Avoid N+1 queries, unbounded loops/payloads, and blocking I/O on hot paths. Measure before optimizing; verify resource cleanup.
- **Accessibility & UX**: Use semantic markup, keyboard navigation, accessible labels/contrast (WCAG 2.2 AA baseline), and clear loading/error/empty states on user-facing interfaces.

## 4. Testing & Actual Verification
- **Verify with real execution**: Run the project's actual tests, linters, typecheckers, and builds after your final edit. Never claim a check passed without observing its output.
- **Test behavior, not mocks**: Cover happy paths, edge cases, and failure modes. Write regression tests for every bug fix.

## 5. Lightweight Persistent Context & Memory
- **No separate memory framework**: Preserve project context using existing repository artifacts (`README.md`, `AGENTS.md`, `docs/`, ADRs, issue/PR descriptions, or concise code comments)—never create ad-hoc memory directories or excessive status files.
- **Session continuity**: At task start, read relevant project docs and recent `git log` to recover architecture, decisions, constraints, and known issues. When finishing significant work, update the relevant existing doc (or summarize in the final report/PR) with:
  - Architectural decisions and rationale
  - Current progress and verified state
  - Constraints, known issues, and clear next steps
