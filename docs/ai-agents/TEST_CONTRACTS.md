# Test contracts

The full text of each rule: [CODING_CONVENTIONS § Testing](../CODING_CONVENTIONS.md#testing). **Always test
locally** · **A number in prose is a pinned number** · **`.clang-tidy` enables every check and subtracts** · **No
test hooks in production classes** · **Every test case asserts something production code did** · **One file, one
responsibility, at most 500 lines** — `make lines-check` fails the gate on any C++ file over it, headers included.

## What every test must do

- **Assert something production code did:** a state it reached, a request it emitted, a record it logged. A case
  that is `SUCCEED()` or `REQUIRE(true)` alone, a struct copied and compared with itself, or a helper the test file
  defines and then tests against literals is not a test — delete it or turn it into one.
- **Never carry a copy of production logic.** A predicate that *checks* output, a regex or a table, is an oracle
  and is fine; a dependency's behaviour (`tobus`, TDLib) is tested by the dependency, not here.
- **Pin a number in prose.** A doc sentence that states a compiled-in constant — a deadline, a retry delay, a token
  or character bound, a cache size — has a test asserting that constant against the literal and citing the sentence
  and section in the case's comment. The constant and the sentence change in one commit.
- **No test hooks in production classes.** A test asserts through surfaces that already exist — the bus, the
  recording `ITelemetry`, a fake client's sent-request log — and the fakes live in the owning domain's
  `tests/testing.hpp`.
- **A module with no behaviour is not in the tree** ([MODULES § Directory structure](../MODULES.md#directory-structure)):
  every module has a test binary, so the test count in `ctest` counts tests.
- **Keep a case name ASCII.** `ctest` hands a discovered case its name back as the `-c` filter; on Windows the name
  leaves `argv` through the ANSI code page, so an em dash or an en dash arrives as another character and the case
  fails with `No test cases matched`. Prose dashes belong in the comment above the case, never in its name.

## The checks that pin these

| Check | What it pins |
|---|---|
| `make lines-check` | a C++ file under `app/` or `lib/` is at most 500 lines, headers included |
| `make rules-check` | every implemented `RULE-*` entry cites a Catch2 case that exists; the catalog matches its rows |
| `make docs-check` | the human, agent and E2E indexes, the target coverage, the scenario ceiling and case grammar, and every relative link and `#anchor` |
| `make debt-check` | every `ponytail:` marker is in [DEBT](../DEBT.md), which is generated from them |

A `RULE-*` test pin is a domain-rule contract: see [DOMAIN_RULE_CHANGE](../skills/DOMAIN_RULE_CHANGE.md) and the
catalog in [DOMAIN_RULES](../DOMAIN_RULES.md). An `E2E-*` case is the end-to-end contract its future `make e2e` test
implements, field for field: see [E2E scenarios](../E2E_SCENARIOS.md).
