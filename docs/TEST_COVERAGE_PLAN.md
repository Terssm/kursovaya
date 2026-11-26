# План покрытия корректности

Дата: 2026-11-25. Связан с R1–R11 в `TODO.md` и A01–A17 в `RELEASE_AUDIT.md`.
T01–T05 закрыты для R1 локальными unit/persistence regressions. T06–T44 остаются
не закрытыми этапами следующих R-ID. Существующие тесты не доказывают все гарантии.

«Полное покрытие» здесь означает покрытие перечисленных требований, инвариантов,
границ и failure modes. Ни процент line coverage, ни конечное число тестов не
доказывают корректность распределённой системы для всех расписаний событий.

## Правила для модели, реализующей тесты

1. Сначала указать проверяемое свойство и написать regression, падающий на дефекте.
2. Использовать реальную state machine/узлы для safety tests. Successful mock
   подходит для локального service contract, но не доказывает replication/quorum.
3. Отделять fake-clock deterministic tests от wall-clock process tests. Для
   случайных расписаний печатать seed, topology, term, history и fault timeline.
4. На timeout сохранять диагностический trace; любой subprocess имеет bounded
   teardown, проверяются его exit status и отсутствие оставшихся процессов.
5. Проверять точные значения/результаты, не только role, index, size или substring.
6. Не менять expected под текущую ошибочную реализацию. Для неоговорённой семантики
   сначала согласовать ADR; тест не должен молча вводить новую изоляцию.
7. Успешный regression перенести в обычный suite. Diagnostic scripts превратить
   в assertions с ненулевым exit при нарушении требований.
8. Нагрузочные тесты должны иметь бюджет времени/ресурсов, warmup, число операций,
   seed и критерий успеха. Не называть миллисекундный mock test длительным stress.

## Базовые инварианты для общих assertions

- Term, commitIndex и lastApplied не уменьшаются; `lastApplied <= commitIndex <= lastLogIndex`.
- Applied entry не заменяется и не применяется повторно; committed prefix одинаков
  у узлов, которые его имеют; одинаковый applied prefix даёт одинаковое KV.
- На фиксированный term узел не выдаёт два разных durable vote; проверяемая история
  не содержит двух избранных лидеров одного term.
- Success write соответствует committed/applied команде с правильным payload.
- Завершённый до read успешный write виден в linearizable history, если более
  поздний write не изменил значение. Ошибки/unknown results учитываются отдельно.
- Minority не подтверждает новые writes/linearizable reads; recovery сохраняет
  confirmed state. Uncommitted commands не становятся видимыми произвольно.
- Повтор одной identity возвращает исходный результат; другая identity не исчезает.
- Conflict transaction не меняет ни один ключ; malformed input не создаёт entry.
- Stop ограничен по времени; число workers/fd/memory не растёт неограниченно.

## R1 — Raft log / commit / election

| ID | Сценарий и обязательный oracle | Уровень / место |
|---|---|---|
| T01 | Закрыт: конфликтующий uncommitted suffix и heartbeat/probe не применяют чужой suffix; reconciliation и KV проверены. | Unit `raft_node_test` |
| T02 | Закрыт: commit ограничен последним matching index RPC, committed prefix сохраняется, commit/applied не обгоняют log. | Unit |
| T03 | Закрыт: gap/duplicate/zero index/unsupported enum/invalid term отвергаются до изменения состояния. | Unit |
| T04 | Закрыт: current-term AppendEntries переводит candidate в follower даже при log mismatch и сбрасывает timer. | Unit + deterministic tests |
| T05 | Закрыт: committed prefix не заменяется, после restart replay/reconciliation сохраняет безопасный KV. | Unit + persistence integration |

Начальные T01/T03/T04 из `tests/audit/release_audit_test.cpp` перенесены и расширены
в штатные unit/persistence suites. Audit binary подтверждает 3/3 R1 regressions.

## R2 — Reads / current-term commit

| ID | Сценарий и обязательный oracle | Уровень / место |
|---|---|---|
| T06 | Закрыт: PUT старого лидера до broadcast commitIndex, failover и read нового лидера возвращают confirmed value либо безопасную ошибку, но не stale missing. | Direct deterministic + HTTP process failover |
| T07 | Закрыт: higher term во время barrier переводит leader в follower и read завершается `NoQuorum`; current-term barrier ждёт apply. | Unit + deterministic failover |
| T08 | Закрыт: pending retry прошлого term коммитится через current-term barrier; без quorum остаётся pending, KV неизменно, identity не создаёт новые entries. | Service + audit regression |
| T09 | Закрыт в учебном scope: Noop не меняет KV, roundtrip/replay persistence проходит, concurrent read/write history regression проходит. | Persistence/codec + history test |

## R3 — Identity / retry contract

| ID | Сценарий и обязательный oracle | Уровень / место |
|---|---|---|
| T10 | Закрыт: независимые in-process/HTTP clients и клиентский restart получают разные session identities; request IDs не сталкиваются. | Unit + process |
| T11 | Закрыт: одинаковый identity/payload дедуплицируется, mismatch отклоняется, retry до commit не раздувает log, lost-response после apply и failover возвращает исходный результат. | Unit/service + process |
| T12 | Закрыт в unit/service scope: другой payload, partial identity и invalid success response получают явную ошибку. | Unit + HTTP responder |
| T13 | Закрыт: retryable/nonretryable errors, max attempts, timeout/backoff, leader hint и продолжение операции с явной identity проверены. | Unit + process |
| T14 | Закрыт: отсутствующий index, неверный Content-Length и partial response не принимаются как success. | Unit + controlled/process HTTP |

## R4 — Transport / batch boundaries

| ID | Сценарий и обязательный oracle | Уровень / место |
|---|---|---|
| T15 | Закрыт: idle/partial frame получает deadline, отдельный client thread, bounded stop и process fragmentation/reconnect проходят. | Loopback unit + process |
| T16 | Закрыт: frame/entry limits, invalid enum, trailing/truncated payload отвергаются до callback/state mutation. | Codec/loopback + process |
| T17 | Закрыт в заявленном учебном scope: 10001 entries проходят bounded batches, malformed/oversized frame не блокирует последующий RPC. | TCP integration + process |
| T18 | Закрыт в заявленном учебном scope: oversized/truncated/invalid RPC, reconnect и отключённый peer проверены; limits сохранены. | Transport unit + process |

## R5 — Concurrency / timers

| ID | Сценарий и обязательный oracle | Уровень / место |
|---|---|---|
| T19 | Закрыт в учебном scope: concurrent HTTP requests/stop bounded, per-node ownership и scheduler/RPC synchronization покрыты lifecycle tests; TSAN blocked by environment. | Unit + runtime + TSAN attempt |
| T20 | Закрыт: monotonic elapsed scheduler и slow/unreachable peer network tests проходят, здоровое большинство продолжает election/heartbeat. | Timed process + cluster |
| T21 | Закрыт: delayed response после term/role change игнорируется, stale response не продвигает commit/leadership. | Deterministic transport regression |

TSAN сейчас не работает в данной среде. Запускать в совместимом CI/host и
сохранять compiler/runtime/OS. Отсутствие TSAN результата не отмечать как pass.

## R6 — Persistence / crash

| ID | Сценарий и обязательный oracle | Уровень / место |
|---|---|---|
| T22 | Закрыт в snapshot scope: roundtrip commands/identities/Noop, trailing/truncated/corrupt data, impossible indexes/terms/counts отвергаются. | Persistence unit |
| T23 | Закрыт в fault-injection scope: file sync/rename/directory sync failures сохраняют предыдущий snapshot, узел переходит в terminal failed state. | Persistence + fault seam |
| T24 | Закрыт в snapshot scope: restart/replay/atomic replace проверены; SIGKILL/power-loss VM не заявляются. | Persistence integration |
| T25 | Закрыт в snapshot scope: file-sync→rename→dir-sync ordering и replay без silent partial success проверены; power-loss VM model ограничен. | Instrumented persistence + environment |

## R7 — JSON / API

| ID | Сценарий и обязательный oracle | Уровень / место |
|---|---|---|
| T26 | Закрыт: escapes, Unicode, quote/backslash/newline/tab и точный process roundtrip проходят. | DTO + HTTP process |
| T27 | Закрыт: invalid JSON, garbage, duplicate/unknown fields и malformed operations отклоняются до Raft append. | DTO + HTTP |
| T28 | Закрыт в заявленном route scope: literal `/cas` key не aliasится с CAS route, JSON route parsing проверен process-level. | Route + HTTP process |
| T29 | Закрыт в заявленном framing scope: OWS, duplicate conflicting Content-Length, body limits, unsupported version и malformed requests проверены. | HTTP framing + process |

## R8 — Transactions

| ID | Сценарий и обязательный oracle | Уровень / место |
|---|---|---|
| T30 | Закрыт: read-only guard передаётся в `TransactionCommit`, весь read-set проверяется до writes, conflict не оставляет side effects. | Transaction + StateMachine + audit |
| T31 | Закрыт: explicit/implicit read errors, abort, repeated commit, empty/read-only transaction и client parity проверены. | In-process + HttpTransaction + process |
| T32 | Закрыт: multi-key atomic validation, full read-set, repeat reads и buffered read-your-writes policy проверены. | Unit + HTTP |
| T33 | Закрыт в заявленном scope: identity/retry, persistence/TCP representation и process HTTP transaction commit проверены. | Scheduled cluster + process |

## R9 — HTTP resources / shutdown

| ID | Сценарий и обязательный oracle | Уровень / место |
|---|---|---|
| T34 | Закрыт: active clients ограничены, завершённые workers reaped, header/body/workers bounded, thread creation failure не завершает процесс. | Resource/lifecycle integration |
| T35 | Закрыт: fd регистрируется до worker, silent/partial clients получают deadline, stop shutdown-ит waits, повторный start/stop проходит. | Lifecycle tests |
| T36 | Закрыт в учебном scope: SSE/обычные API не блокируют друг друга, disconnect и stop bounded. | HTTP/dashboard integration |

## R10 — Monitoring / demonstrations

| ID | Сценарий и обязательный oracle | Уровень / место |
|---|---|---|
| T37 | Закрыт в заявленном scope: backend валидирует status schema/status code и публикует quorum/readiness, malformed/unavailable nodes не считаются healthy. | Backend fixture + integration |
| T38 | Закрыт в заявленном scope: commit/apply/log lag labels и SSE snapshot/reconnect path проверены, metrics semantics задокументированы. | Backend + frontend build/integration |
| T39 | Закрыт в заявленном demo scope: failure/catch-up demos используют exact decoded state fields и проверяют recovery. | Process/demo acceptance |
| T40 | Закрыт в локальном Compose scope: Compose build/start/cleanup и dashboard endpoint проходят с isolated project/volumes. | Compose integration |

## R11 — Финальные histories / release gate

| ID | Сценарий и обязательный oracle | Уровень / место |
|---|---|---|
| T41 | Mixed concurrent PUT/GET/DELETE/CAS одного и разных ключей на 5 узлах; invocation/completion histories проверяет независимый linearizability checker по простой KV specification. | Bounded history-based cluster/process |
| T42 | Seeded schedule: partition majority/minority, asymmetric links, delayed/duplicate RPC, leader/follower crash/rejoin. Каждый шаг проверяет Raft invariants; counterexample воспроизводится по seed/trace. | Model/property tests + real TCP subset |
| T43 | Длительная mixed нагрузка с lost responses/restarts: нет потерянных acknowledged writes, duplicate effects, разъезда KV/dedup и неограниченного роста временных ресурсов. Явно учесть разрешённый рост log/dedup до compaction. | Nightly process soak |
| T44 | Чистые Debug/Release, штатные unit/cluster/process suites, frontend build/tests, sanitizers (ASAN/UBSAN/TSAN где поддержаны), изолированный Compose smoke. Новые regressions подключены к CI, все A01–A17 имеют evidence. | CI/release gate |

## Организация suites и evidence

- `tests/unit/`: алгоритм, DTO/codec, validation, fault-injected persistence.
- `tests/integration/`: реальные transport/client/server и deterministic lifecycle.
- `tests/cluster/`: several-node invariants и bounded histories; не только mocks.
- `tests/audit/`: временные counterexamples; после исправления перенос в suites.
- Process/Compose suites зарегистрировать отдельно с labels и timeouts, чтобы
  targeted проверки не требовали каждый раз полного Docker rebuild.
- Для каждого T-ID хранить actual test name/path, commit/tree fingerprint, command,
  seed/env, result и artifact path в audit ledger. Пункт закрывается только после
  проверки oracle и успешного запуска, не после добавления файла теста.
- Быстрый gate — targeted + обычный CTest; process gate при пересечении API/Raft/
  storage/lifecycle; полный release gate R11 один раз после устранения замечаний.
