---
name: engineering
description: >-
  Unified, stack-agnostic software engineering workflow covering architecture,
  full-stack development, databases, AI/ML, APIs, testing, debugging, security,
  performance, DevOps, code review, documentation, and lightweight context
  preservation. Use on any feature, refactor, bug fix, system design, or
  production-readiness task. Do not use for standalone Git/PR operations (use git).
---

# Unified Engineering Skill

Execute software engineering tasks end-to-end as one cohesive system rather than isolated silos. Adapt to the repository's actual stack and conventions.

## 1. Context Recovery & Preflight
1. Inspect workspace root, `README.md`, `AGENTS.md`/`GEMINI.md`, dependency manifests, and recent `git log -n 10 --oneline` to recover:
   - Current architecture, entry points, and data flow
   - Prior decisions, constraints, and known issues
   - Active test, lint, typecheck, and build commands
2. Clarify ambiguous requirements that materially change architecture before coding; otherwise state assumptions and proceed.

## 2. Software Architecture & System Design
- **Match complexity to need**: Start with a modular monolith or clean layered/vertical-slice structure unless scale or isolation genuinely requires distributed services.
- **Clear boundaries**: Separate transport/UI, domain logic, and persistence/external integrations so business rules are testable without I/O.
- **Failure-aware design**: Define timeouts, retries with backoff + jitter, circuit breakers/fallbacks, and idempotency keys for external calls and async jobs.

## 3. Full-Stack & API Engineering
- **API contracts**: Design explicit, versionable contracts (REST/GraphQL/RPC) with consistent status codes, pagination, filtering, and structured error payloads.
- **Boundary validation**: Validate and normalize all inputs (requests, env vars, webhooks, file uploads) at the edge using the project's schema/validation library.
- **Frontend-backend alignment**: Share types/schemas where possible; handle loading, optimistic/error states, cancellation, and responsive/accessible UI (semantic HTML, keyboard focus, ARIA, WCAG 2.2 AA contrast).

## 4. Database Engineering
- **Schema & modeling**: Normalize core relational data; use appropriate indexes for actual query patterns (avoid over-indexing write-heavy tables).
- **Safe migrations**: Write reversible, backward-compatible migrations (expand-and-contract for zero-downtime column/table changes). Never edit already-applied migrations.
- **Query hygiene**: Prevent N+1 queries (eager load/batch), bound result sets with pagination, and wrap multi-step state mutations in transactions with appropriate isolation.

## 5. AI/ML Engineering
- **Reproducibility & evals**: Version prompts, model identifiers, retrieval parameters, and evaluation sets alongside code. Establish baseline metrics before tuning.
- **Guardrails & structured output**: Validate model outputs against strict schemas; handle rate limits, context limits, streaming errors, and fallback models gracefully.
- **RAG & cost control**: Chunk with overlap and metadata filters, bound token budgets, cache deterministic embeddings/responses, and log latency/token usage without leaking PII.

## 6. Security Engineering
- **AuthN / AuthZ**: Enforce authentication and object-level authorization on every protected route and server action—never rely on client-side checks.
- **Data protection**: Never hardcode or log secrets, tokens, or PII. Use parameterized queries, output escaping/CSP against XSS, CSRF protections, and strict CORS.
- **Supply chain**: Prefer well-maintained minimal dependencies; verify lockfiles and avoid executing untrusted inputs or dynamic `eval`.

## 7. Performance Optimization
- **Measure first**: Profile or inspect query plans (`EXPLAIN`), bundle sizes, network waterfalls, and memory usage before optimizing.
- **High-leverage fixes**: Eliminate N+1 queries, add targeted caching (with explicit invalidation), stream large payloads, lazy-load heavy UI routes, and avoid blocking the event loop/main thread.

## 8. Testing & Debugging
- **Root-cause debugging**: Reproduce reliably, inspect logs/stack traces/state, isolate the smallest failing case, fix the root cause (not symptoms), and add a regression test.
- **Balanced test pyramid**:
  - *Unit tests*: Pure domain logic, edge cases, boundary conditions.
  - *Integration tests*: API handlers, database queries, external service contracts (using test DBs or faithful fakes).
  - *End-to-end / UI checks*: Critical user flows and visual/console error checks.
- **No test gaming**: Never weaken assertions, skip failing tests, or mock away the behavior under test.

## 9. DevOps & Deployment
- **Environment parity**: Externalize all environment-specific config; validate required env vars on startup; provide `.env.example` (never real secrets).
- **CI/CD readiness**: Ensure lint, typecheck, unit/integration tests, and production build pass deterministically in CI.
- **Observability**: Emit structured logs with correlation/request IDs, expose readiness/liveness health endpoints, and fail fast on misconfiguration.

## 10. Code Review, Documentation & Context Preservation
- **Self-review before completion**: Inspect `git diff` for dead code, leftover debug logs, unhandled errors, missing edge-case guards, and scope creep.
- **Lightweight memory update**: Without creating extra memory frameworks or files, update existing project docs (`README.md`, `docs/`, or inline ADRs/comments) if architecture, setup, or contracts changed, and report:
  1. What changed and key architectural decisions
  2. Commands/tests run and exact observed results
  3. Remaining risks, constraints, known issues, and next steps
