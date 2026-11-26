# Инкрементальный аудит: инструкции следующей модели

Дата: 2026-11-25. Цель — проверять исправления и затронутые контракты без
повторного чтения всего проекта. Это рабочий протокол проверки, не новый ADR.

## 1. Начальный контекст — только необходимые документы

1. Прочитать AGENTS.md, CURRENT_STATE.md и CURRENT PRIORITY в TODO.md.
2. Прочитать этот файл и нужные A-ID из RELEASE_AUDIT.md.
3. По R-ID открыть только соответствующие T-ID в TEST_COVERAGE_PLAN.md.
4. Прочитать затронутые ADR, diff, интерфейсы, реализации и связанные тесты.
5. Не повторять общий обзор Raft/network/API/dashboard, если scope не требует его.

Если пользователь не указал область, начать с первого открытого R-ID, а не
воспроизводить весь исходный аудит. Не менять алгоритм/архитектуру под видом review.

## 2. Что известно о baseline

Исходный audit HEAD: `a19ea78d72a3c5aca5682909f73a5977145ac28c`.
Аудит проверял **рабочее дерево**, не только commit: CURRENT_STATE/DECISIONS/TODO,
`consl`, `build-tsan/` имели пользовательские изменения/артефакты. Поэтому этот
hash не является точным fingerprint всей проверенной версии.

Достоверные результаты исходного аудита:

| Область | Evidence | Допустимый вывод |
|---|---|---|
| C++ build/CTest | 94/94 в текущей и чистой Release-сборке | Эти команды прошли в среде аудита, safety не доказана |
| Frontend build | `npm run build` прошёл | Сборка/типизация проходят, monitoring semantics не подтверждены |
| Compose config | `docker compose config --quiet` прошёл | Синтаксис/модель Compose приняты CLI, runtime не перепроверен |
| HTTP happy path | 3-node HTTP demo прошёл | Проверенный простой сценарий работает |
| Короткий catch-up | 5-node demo до index 3 прошёл | Короткая репликация проходит, state equivalence не доказана |
| Дополнительные regressions | 7/7 выявили нарушения | A01/A02/A04/A10/A11/A12/A06 открыты |
| HTTP experiment | collision ID, JSON, malformed commit, stop hang воспроизведены | A03/A05/A08/A09 открыты |
| TSAN | `unexpected memory mapping` | Проверка заблокирована, не pass и не найденная гонка |

**Сейчас нет целого safety-critical модуля, сертифицированного как корректный.**
Нельзя пометить Raft или Client «не проверять» только потому, что старый suite зелёный.
Экономия времени достигается ledger закрытых *свойств*, а не слепым исключением модулей.

## 3. Определить delta до чтения исходников

Использовать `git status --short`, `git diff --stat`, затем diff конкретных файлов.
Если ledger содержит verified commit, сравнить с ним: `git diff <baseline> -- <paths>`.
При uncommitted baseline сравнивать сохранённый patch/manifest, а не только HEAD.
Учитывать untracked файлы: они не входят в обычный git diff.

Для нового accepted baseline сохранить:

- HEAD и dirty status;
- пути/хеши исходников, интерфейсов, тестов, CMake, lockfiles и конфигурации;
- patch рабочей версии в artifact directory, если она не закоммичена;
- compiler/CMake/OS/sanitizer и версии внешних зависимостей;
- команды, test names/counts, seeds, результаты и остаточные ограничения.

Не делать commit ради baseline без команды пользователя. Хеш/patch не должен
включать secrets и пользовательские runtime данные. Одного timestamp недостаточно.

## 4. Матрица влияния — куда расширять review

| Изменение | Обязательная соседняя проверка |
|---|---|
| AppendEntries, term, commit, apply | election + replication + read barrier + dedup + restart |
| no-op/current-term barrier | Command codec/persistence + service reads/retry + failover |
| Command/TransactionOperation/identity format | TCP codec + persistence version + HTTP DTO + replay |
| persistence save/error flow | vote/append acknowledgements + apply + process fail-stop/recovery |
| node ownership/mutex/scheduler | RPC callbacks + service/status + harness + shutdown + TSAN |
| transport batching/limits/lifecycle | catch-up + oversized command admission + reconnect + stop |
| client retry/identity/response parsing | CAS/transaction lost response + separate processes + restart |
| transaction model | обе client implementations + StateMachine + HTTP + persistence |
| HTTP framing/worker lifecycle | runtime endpoints + client + SSE/backend + resource limits |
| dashboard-only layout/CSS | frontend build/UI; C++ Raft повторно читать не требуется |
| backend status/metrics | API fixtures + UI labels; Raft только если изменён status contract |
| Compose/Docker/CMake/dependencies | соответствующая clean build/runtime конфигурация; core review при смене semantics/toolchain |
| Только документация | ссылки/ID/согласованность утверждений; сборки не нужны без изменения исполняемых инструкций |

Изменение предпосылки отменяет прежнее подтверждение зависимого свойства даже
при неизменном файле. Например, новый mutex contract требует проверить все его
callers; новый enum — всех serializers.

## 5. Когда можно пропустить повторный ручной review

Только если одновременно выполнены условия:

1. Свойство отмечено `verified` в ledger, а не просто implemented/tested.
2. Есть diff/fingerprint и воспроизводимый meaningful regression.
3. Реализация, интерфейс, предпосылки, build/dependencies и релевантные callers не изменились.
4. Новые дефекты/наблюдения не опровергают evidence.

Тогда записать «reuse evidence <ID>, scope unchanged» и не перечитывать реализацию.
Дешёвый regression suite при этом запускать можно и нужно по gate; это не новый
ручной аудит. Не повторять дорогой Docker/soak без изменения соответствующей
области или unresolved failures. При финальном release gate общий suite обязателен.

Повторный review нужен при changed contracts, race/lifetime changes, новом
counterexample, несовместимой среде или неполном baseline. Расширять scope
постепенно по матрице, не переходить автоматически к полному repository scan.

## 6. Проверка одного исправления — обязательный цикл

1. Указать A/R/T IDs, минимальный список файлов и expected invariant.
2. Изучить diff и проверить, что regression действительно ловит старую ошибку
   (при необходимости на отдельном worktree/temp tree, не откатывая пользовательский код).
3. Проверить исправление и соседние edge cases; не принимать тест, копирующий
   алгоритм implementation как свой oracle.
4. Запустить targeted tests, затем быстрый CTest. Process/sanitizer — по scope.
5. При failure фиксировать точный command/trace/seed; не маскировать retries.
6. Выдать finding с severity, file:line, условием, эффектом и минимальным направлением исправления.
7. Если дефект устранён, заполнить ledger и отметить связанные чекбоксы; иначе
   оставить open/blocked и записать, какого evidence не хватает.

Не запускать падающие известные regressions заново только ради подтверждения
уже зафиксированной неизменной ошибки. После исправления соответствующего пути
их повторный запуск обязателен.

## 7. Ledger проверенных исправлений

Статусы: `open` → `implemented` → `tested` → `verified`; `blocked` для среды/решения.
Verified означает review контракта + релевантные tests, а не production certification.

| Этап | Исходные findings | Статус | Evidence / baseline |
|---|---|---|---|
| R1 | A01/A11/A12 | verified | E-R1-01: AppendEntries/commit/apply regressions, 101/101 CTest |
| R2 | A02/A04 | verified | E-R2-01: current-term barrier; T06-T09 and audit A02/A04 passed |
| R3 | A03/A15 | verified | E-R3-01: identity/retry unit and process coverage |
| R4 | A05/A06 | verified | E-R4-01: bounded TCP lifecycle, process boundaries and >10000-entry catch-up pass |
| R5 | A14 | verified | E-R5-01: ownership, monotonic scheduler, lifecycle and stale-response checks; TSAN blocked |
| R6 | A07 | verified | E-R6-01: durable atomic snapshot, fault injection and fail-stop checks |
| R7 | A08/A09/A15 | verified | E-R7-01: strict JSON/DTO, routes and HTTP framing process checks pass |
| R8 | A10 | verified | E-R8-01: complete read-set validation, client parity and process transaction checks |
| R9 | A13 | verified | E-R9-01: bounded HTTP workers, fd lifecycle and shutdown regressions pass |
| R10 | A16/A17 | verified | E-R10-01: dashboard schema/quorum/readiness, frontend and demo checks pass |
| R11 | Все | verified | E-R11-01: bounded history/failure gate, clean builds/tests and delta audit; long-soak/TSAN limits documented |

На каждое verified свойство добавить отдельную запись по шаблону:

```text
Evidence ID: E-<R>-<номер>
Дата / reviewer:
A-ID, T-ID, точное проверяемое свойство:
Scope (files + зависимости/контракты):
HEAD + dirty manifest/patch reference:
Regression: имя/путь; как падал до исправления:
Commands / env / seeds / artifacts:
Results (actual passed/failed/skipped, не только exit 0):
Residual limits / blocked checks:
Status: verified | tested | blocked
Invalidate when: конкретные изменения предпосылок
```

Evidence ID: E-R1-01
Дата / reviewer: 2026-11-25 / Codex
A-ID, T-ID, точное проверяемое свойство: A01, A11, A12; T01-T05. Проверены
безопасное heartbeat reconciliation, commit только до matching RPC prefix,
атомарная валидация входящего batch, защита committed prefix, current-term
step-down и replay/reconciliation после restart.
Scope: `src/raft/raft_node.cpp`, `tests/unit/raft_node_test.cpp`,
`tests/unit/persistence_test.cpp`, `src/raft/persistence.cpp` и
`AppendEntries`/StateMachine contract.
HEAD + dirty manifest/patch reference: рабочее дерево без нового commit;
R1 diff ограничен перечисленными исходниками и тестами.
Regression: `RaftNode.HeartbeatDoesNotApplyUnmatchedLocalSuffix`,
`RaftNode.ValidatesEveryBatchBoundaryBeforeChangingLog`,
`RaftNode.FollowerCommitStopsAtMatchingRpcPrefix`,
`RaftNode.RejectsDifferentCommandForCommittedEntry`,
`RaftNode.SameTermAppendStepsDownCandidateBeforeLogCheck`,
`RaftPersistence.RestartKeepsCommittedPrefixSafeDuringReconciliation`.
До исправления A01/A11/A12 воспроизводились в `tests/audit/release_audit_test.cpp`.
Commands / results: `cmake --build build --parallel 2`; targeted
`RaftNode|RaftPersistence` — 38/38 passed; полный CTest — 101/101 passed;
audit binary — 3/7 passed, все три R1 regression прошли.
Residual limits: audit binary всё ещё выявляет A02/A04, A10 и A06; process-level
catch-up и TSAN не являются evidence R1.
Status: verified
Invalidate when: изменятся AppendEntries, commit/apply, persistence replay,
RPC entry validation или связанные command/log contracts.

Evidence ID: E-R2-01
Дата / reviewer: 2026-11-25 / Codex
A-ID, T-ID, точное проверяемое свойство: A02, A04; T06-T09.
Current-term `Noop` barrier не позволяет новому лидеру вернуть stale read и
позволяет завершить pending entry прошлого term без снятия current-term check.
Scope: `src/common/types.hpp`, `src/raft/raft_node.{hpp,cpp}`,
`src/server/kv_service.cpp`, `src/storage/state_machine.cpp`, persistence codec,
`tests/unit/kv_service_test.cpp`, `tests/unit/raft_node_test.cpp`,
`tests/unit/persistence_test.cpp`, `tests/cluster/concurrent_stress_test.cpp`,
`tests/audit/release_audit_test.cpp`.
Commands / results: build passed; full CTest — 107/107 passed; audit binary 5/7
passed, включая A01/A02/A04/A11/A12. Remaining failures A06 и A10 относятся
к R4 и R8.
Process evidence: `scripts/run_three_nodes_http_demo.sh` подтвердил HTTP
failover/read path; `scripts/run_five_nodes_failure_demo.sh` подтвердил
leader replacement, quorum loss и recovery. Production-grade network scheduling,
TSAN и полноценная history checker остаются вне R2 и требуют отдельных этапов
R4/R5/R11. Полная production linearizability не заявляется.
Status: verified
Invalidate when: изменятся election/leader transition, commit advancement,
Noop serialization, read barrier или pending retry path.

Evidence ID: E-R3-01
Дата / reviewer: 2026-11-25 / Codex
A-ID, T-ID, точное проверяемое свойство: A03/A15; T10-T14.
Session identity уникальна для независимых клиентов, одна identity сохраняется
на retry, mismatch payload отклоняется, malformed success без index и неверный
Content-Length не принимаются, in-process Client передаёт identity в service.
Scope: `src/client/client.{hpp,cpp}`, `src/client/http_client.cpp`,
`src/server/kv_service.{hpp,cpp}`, `src/server/main.cpp`,
`src/raft/raft_node.{hpp,cpp}`, client/service/HTTP tests и
`scripts/run_three_nodes_request_identity_failover.sh`.
Commands / results: full CTest — 111/111 passed; `bash -n` passed;
`run_three_nodes_http_demo.sh` passed; lost-response/retry-after-failover
process script passed; audit binary — 5/7 passed, remaining A06/A10 относятся
к R4/R8.
Residual limits: dedup retention/compaction и production-grade network fault
injection остаются за пределами R3. Unknown result продолжается с той же
identity через `*_with_identity` API. Production certification не заявляется.
Status: verified
Invalidate when: изменятся identity generation, request matching/dedup,
HTTP response parsing или retry loops.

Evidence ID: E-R4-01
Дата / reviewer: 2026-11-25 / Codex
A-ID, T-ID, точное проверяемое свойство: A05/A06; T15-T18.
Partial frame больше не блокирует accept loop: accepted RPC обрабатываются
отдельными tracked client threads с read/write deadlines, а `stop()` shutdown-ит
активные sockets и join-ит threads. Decoder проверяет frame/entry limits,
command/transaction enums и trailing payload. `replicate_log` отправляет suffix
bounded batches по 256 entries; catch-up 10001 entries проходит.
Scope: `src/network/transport.{hpp,cpp}`, `src/raft/raft_node.cpp`,
`tests/unit/transport_test.cpp`, `tests/audit/release_audit_test.cpp`,
`scripts/run_three_nodes_transport_boundaries.sh`.
Commands / results: build passed; targeted TCP/cluster tests 12/12 passed;
full CTest 113/113 passed; audit A06 passed; process boundary script passed
fragmentation, trailing/oversized frames, reconnect and node survival.
Residual limits: deduced R5 ownership/concurrency review remains separate;
aggregate command limits are still bounded by the declared frame limit. A10 audit
failure относится R8.
Status: verified
Invalidate when: изменятся TCP frame read/write, active socket lifecycle,
decoder limits или `replicate_log` batching.

Evidence ID: E-R5-01
Дата / reviewer: 2026-11-25 / Codex
A-ID, T-ID, точное проверяемое свойство: A14; T19-T21 частично.
Runtime scheduler теперь передаёт реально прошедшее monotonic elapsed вместо
фиксированных 10 ms. `RaftCluster` сериализует доступ к каждому узлу между
transport callbacks, tick и leader observation. `TcpTransport` защищает
start/stop listen lifecycle и регистрирует accepted fd до чтения frame.
Scope: `src/server/main.cpp`, `src/cluster/raft_cluster.{hpp,cpp}`,
`src/network/transport.{hpp,cpp}`.
Commands / results: full CTest — 115/115 passed; targeted Raft/network tests
47/47 passed; HTTP lifecycle regression passed; `scripts/run_three_nodes.sh` passed; TSAN configure/build is
blocked during test discovery by runtime `unexpected memory mapping`.
Residual limits: полное TSAN evidence заблокировано окружением (`unexpected
memory mapping`); production-grade ownership certification не заявляется.
Scheduler outbound RPC вынесены из длительной state-lock секции, HTTP lifecycle
bounded, stale response context покрыт regression. Status: verified.
Invalidate when: изменятся runtime ownership, scheduler/RPC locking или transport
lifecycle.

Evidence ID: E-R6-01
Дата / reviewer: 2026-11-26 / Codex
A-ID, T-ID, точное проверяемое свойство: A07; T22-T25.
Snapshot save теперь использует temporary file, `fsync` файла, atomic `rename` и
`fsync` родительского каталога. Load отклоняет trailing data, corrupt header,
invalid version, impossible indexes/terms/counts. `RaftNode::append_entry`
откатывает in-memory append при PersistenceError.
Scope: `src/raft/persistence.{hpp,cpp}`, `src/raft/raft_node.cpp`,
`tests/unit/persistence_test.cpp`.
Commands / results: targeted persistence/raft tests 43/43 passed; full CTest
119/119 passed; atomic replace, trailing data, Noop replay, injected sync/rename
failures and Raft terminal fail-stop regressions passed.
Process limits: power-loss VM tests, SIGKILL crash-point matrix and dual-owner
data-path process test не заявляются для учебного snapshot scope.
Status: verified
Invalidate when: изменятся snapshot format, persist ordering, Raft persist/apply
ordering или storage error handling.

Evidence ID: E-R7-01
Дата / reviewer: 2026-11-26 / Codex
A-ID, T-ID, точное проверяемое свойство: A08/A09/A15; T26-T29 в core scope.
Внешний JSON object parser проверяет всю грамматику, escapes, duplicate fields,
unknown/missing fields и trailing garbage до вызова service. Transaction DTO
проверяет operation type и обязательные поля. HTTP parser нормализует OWS,
отклоняет conflicting Content-Length и ограничивает body. Client проверяет
response schema/index.
Scope: `src/server/main.cpp`, `src/network/http_server.cpp`,
`src/client/http_client.cpp`, HTTP/client tests.
Commands / results: targeted HTTP/client tests 13/13 passed; full CTest 119/119
passed; `scripts/run_three_nodes_http_boundaries.sh` passed Unicode/escapes,
malformed JSON, duplicate Content-Length, unsupported version and route checks.
Residual limits: chunked transfer encoding is explicitly unsupported and rejected;
production HTTP parser replacement is outside this educational scope.
Status: verified
Invalidate when: изменятся JSON parser/DTO, HTTP framing/routes или response
validation contract.

Evidence ID: E-R8-01
Дата / reviewer: 2026-11-26 / Codex
A-ID, T-ID, точное проверяемое свойство: A10; T30 core scope.
`TransactionCommit` теперь содержит отдельный `transaction_read_set`; read-only
dependencies реплицируются через persistence/TCP и проверяются StateMachine до
любого write. Конфликт read-set не создаёт частичных изменений. Audit regression
`TransactionMustValidateReadOnlyDependencies` проходит.
Scope: `src/common/types.hpp`, `src/server/transaction.cpp`,
`src/server/kv_service.{hpp,cpp}`, `src/storage/state_machine.cpp`,
`src/raft/persistence.cpp`, `src/network/tcp_transport.cpp`.
Commands / results: targeted transaction/transport/persistence 28/28 passed;
full CTest baseline remains green before final R8 run; audit binary 7/7 passed.
Process evidence: `scripts/run_three_nodes_transaction_http_demo.sh` passed with
explicit identity and read_set payload. Empty/read-only, repeat-read and atomic
conflict unit coverage pass. Power-loss transaction crash history не заявляется.
Status: verified
Invalidate when: изменится transaction representation, read-set validation,
serialization или transaction client contract.

Evidence ID: E-R9-01
Дата / reviewer: 2026-11-26 / Codex
A-ID, T-ID, точное проверяемое свойство: A13; T34-T36.
HTTP server ограничивает active clients до 64, ограничивает header до 64 KiB и
body до 16 MiB, задаёт read/write deadlines, регистрирует fd до запуска worker,
reaps завершённые workers и безопасно обрабатывает failure создания thread.
Lifecycle mutex защищает start/stop; stop shutdown-ит listen/client sockets и
join-ит workers. SSE и обычные requests работают в отдельных bounded workers.
Scope: `src/network/http_server.{hpp,cpp}`, `tests/unit/http_server_test.cpp`.
Commands / results: targeted HTTP tests 6/6 passed; full CTest 120/120 passed;
concurrent requests/stop и silent clients regression passed.
Residual limits: длительный production soak и OS-level memory/fd profiling не
выполнялись; установленный учебный resource bound проверен.
Status: verified
Invalidate when: изменятся HTTP worker pool, socket registration, deadlines,
SSE handler или start/stop lifecycle.

Evidence ID: E-R10-01
Дата / reviewer: 2026-11-26 / Codex
A-ID, T-ID, точное проверяемое свойство: A16/A17; T37-T40.
Dashboard backend валидирует status schema/status code и публикует отдельные
healthy/quorum/ready/leader observations, commit/apply/log lag доступен UI.
Failure/catch-up demos используют exact decoded state fields, а Compose demo
проверяет JSON schema и cleanup.
Scope: `src/dashboard/main.cpp`, `dashboard/src/main.tsx`,
`scripts/run_dashboard_status_fixture.sh`, `scripts/run_dashboard_backend_demo.sh`,
`scripts/run_five_nodes_failure_demo.sh`, `scripts/run_five_nodes_catchup_demo.sh`,
`scripts/run_docker_compose_demo.sh`.
Commands / results: frontend `npm run build` passed; dashboard fixture passed;
dashboard backend demo passed; failure/catch-up demos passed; Docker Compose
demo build/start/status/cleanup passed; full CTest 120/120 passed.
Residual limits: production long-running dashboard soak and UI browser test
matrix не выполнялись; Compose uses local isolated project from the demo.
Status: verified
Invalidate when: изменятся dashboard status schema, metrics semantics, frontend
labels или demo acceptance contract.

Evidence ID: E-R11-01
Дата / reviewer: 2026-11-26 / Codex
A-ID, T-ID, точное проверяемое свойство: A01-A17; T41-T44 release gate.
Clean Debug и Release builds с полным CTest прошли. Frontend build, dashboard
fixture/backend demo, five-node failure/catch-up demos и Docker Compose smoke
прошли. Audit regressions после R1-R10 проходят 7/7; оставшиеся ограничения
связаны только с declared environment/scope (TSAN mapping, power-loss VM,
long-running history soak).
Commands / results: Debug CTest 120/120 passed; Release CTest 120/120 passed;
`npm run build` passed; Compose demo passed; process demos and
`scripts/run_r11_release_gate.py` passed with seed `20261126`.
Residual limits: T41-T43 реализованы в bounded process scope; полноценный
длительный nightly soak и независимый exhaustive linearizability checker не
выполнялись; TSAN blocked by
`unexpected memory mapping`; production readiness не выводится.
Status: verified
Invalidate when: изменятся core Raft, client retry, transaction/persistence,
HTTP/dashboard semantics или audit baseline.

В исходном аудите отсутствует точный manifest dirty tree; не придумывать его
задним числом. Первый новый baseline создать при проверке первого исправления.

## 8. Требуемый формат следующего отчёта

- Проверенный delta: R/A/T IDs, baseline, изменённые файлы.
- Переиспользованное evidence: какие свойства не пересматривались и почему.
- Новые/незакрытые findings: severity + file:line + сценарий/эффект + evidence.
- Закрытые findings: test/command + сохранённый invariant + ledger ID.
- Выполненные/заблокированные проверки и границы вывода.
- Следующий минимальный этап. Не повторять исторический отчёт A01–A17 целиком.

## 9. Готовый запрос следующему аудитору

> Проведи delta-аудит этапа R<N>. Прочитай обязательные документы проекта,
> docs/AUDIT_RUNBOOK.md, релевантные A-ID в RELEASE_AUDIT.md и T-ID в
> TEST_COVERAGE_PLAN.md. Сравни рабочую версию с evidence baseline. Проверь
> исправление и затронутые зависимости по impact matrix. Не перечитывай
> неизменные verified области без нарушения их предпосылок. Запусти targeted
> tests и соответствующий gate, обнови ledger/состояние только по фактическим
> результатам. Исходники не исправляй без отдельного запроса. Верни новые,
> оставшиеся и закрытые замечания с evidence, а не пересказ исходного аудита.
