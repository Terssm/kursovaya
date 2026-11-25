# TODO.md

# Roadmap проекта

Статусы:

- [ ] не начато
- [~] в работе
- [x] завершено
- [!] заблокировано / требует решения

---

# PHASE 0 — Организация проекта

## Repository

- [x] Создать Git repository
- [x] Создать .gitignore
- [ ] Создать README.md
- [x] Добавить AGENTS.md
- [x] Добавить CURRENT_STATE.md
- [x] Добавить DECISIONS.md
- [x] Добавить TODO.md

## Build

- [x] Создать CMakeLists.txt
- [x] Настроить C++20
- [x] Создать Debug configuration
- [ ] Создать Release configuration
- [ ] Проверить сборку на чистой машине

## Tests

- [x] Подключить GoogleTest
- [x] Создать первый unit test
- [x] Настроить test target

---

# PHASE 1 — Базовая архитектура

- [x] Создать src/common
- [x] Создать src/network
- [x] Создать src/raft
- [x] Создать src/storage
- [x] Создать src/server
- [x] Создать src/client
- [x] Создать tests/unit
- [x] Создать tests/integration
- [x] Создать tests/cluster

## Interfaces

- [x] Определить Node ID
- [x] Определить Term
- [x] Определить Log Index
- [x] Определить Command
- [x] Определить Raft RPC structures
- [x] Определить Storage interface
- [x] Определить StateMachine interface
- [x] Определить Transport interface

---

# PHASE 2 — Network Transport

Перед реализацией:

- [x] Выбрать networking library
- [x] Зафиксировать решение в DECISIONS.md
- [x] Реализовать TCP/RPC transport (первый минимальный этап)
- [x] Реализовать message serialization (RequestVote и heartbeat)
- [x] Добавить timeout
- [x] Добавить connection handling
- [x] Добавить network error handling

## Tests

- [x] Node-to-node communication
- [x] Connection failure
- [x] Timeout (socket send/receive timeout настроен)
- [ ] Invalid message
- [ ] Reconnect

Следующая рабочая задача проекта: выбрать сетевой transport и зафиксировать
решение в `DECISIONS.md`, затем реализовать локально проверенный обмен
`RequestVote` и heartbeat через этот transport.

Первый transport-подэтап завершен: POSIX TCP и loopback-тесты добавлены.
Следующий подэтап — связать callbacks transport с `RaftNode`, чтобы election и
heartbeat обменивались RPC через TCP, а не прямыми вызовами.

Подэтап интеграции завершен: `RaftNode::run_election_round()` и
`RaftNode::send_heartbeat()` используют TCP transport, что проверено отдельными
тестами сетевого election и heartbeat.

Добавлен 3-node TCP cluster test: выбор лидера, heartbeat и ручной failover
после остановки transport старого лидера.

Следующая задача: добавить автоматический цикл обработки election timeout и
сетевой failover без прямого вызова `run_election_round()` из теста.

Автоматический цикл добавлен через `RaftCluster::tick()`: election timeout,
RequestVote, heartbeat и failover проверяются без прямого вызова
`run_election_round()`.

---

# PHASE 3 — Raft: базовые состояния

- [x] Реализовать Follower/Candidate/Leader как локальные роли
- [x] Реализовать currentTerm в RaftNode
- [x] Реализовать votedFor в RaftNode без persistence
- [x] Реализовать election timer через тестируемый ручной `tick()`
- [x] Реализовать базовые term transitions

## Tests

- [x] Follower → Candidate
- [x] Candidate → Leader
- [x] Candidate → Follower
- [x] Higher term causes step-down
- [x] Duplicate/outdated term handling

---

# PHASE 4 — Raft Leader Election

- [x] Реализовать RequestVote request
- [x] Реализовать RequestVote response
- [x] Реализовать vote counting
- [x] Реализовать majority
- [x] Реализовать randomized election timeout
- [x] Реализовать election restart
- [x] Реализовать локальную обработку leader announcement

## Tests

- [x] Single election
- [x] Election with 5 nodes
- [x] No split brain under normal conditions
- [x] Leader re-election (локальный сценарий нового term)
- [x] Leader failure (локально смоделирован через повышение term)
- [x] Multiple election rounds

---

# PHASE 5 — Heartbeat

- [x] Реализовать AppendEntries без entries
- [x] Реализовать heartbeat timer через тестируемый ручной `tick_heartbeat()`
- [x] Реализовать follower heartbeat handling
- [x] Reset election timeout after valid heartbeat
- [x] Handle stale leader term

## Tests

- [x] Leader maintains leadership
- [x] Follower resets election timer
- [x] Stale leader rejected
- [x] Heartbeat after term change

---

# PHASE 6 — Raft Log

- [x] Реализовать LogEntry
- [x] Реализовать log storage (in-memory vector внутри RaftNode)
- [x] Реализовать append
- [x] Реализовать log index
- [x] Реализовать previousLogIndex
- [x] Реализовать previousLogTerm
- [x] Реализовать conflict detection
- [x] Реализовать conflict resolution

## Tests

- [x] Append entry
- [x] Replicate entry
- [x] Reject incorrect prevLogIndex
- [x] Reject incorrect prevLogTerm
- [x] Resolve conflicting entries
- [x] Replicate multiple entries

Этап log replication завершен в памяти узлов и через TCP transport. Commit,
`nextIndex`/`matchIndex` и применение команд к state machine остаются отдельным
следующим этапом.

---

# PHASE 7 — Commit

- [x] Реализовать commitIndex
- [x] Реализовать matchIndex
- [x] Реализовать nextIndex
- [x] Реализовать majority commit
- [x] Реализовать lastApplied
- [x] Реализовать application of committed entries (в `applied_entries_`, без KV)

## Tests

- [x] Commit with 3/5 nodes (проверено на quorum 2/3)
- [x] No commit without quorum
- [x] Apply committed command
- [x] Leader updates commitIndex
- [x] Follower applies committed entry

Этап Commit завершен. `applied_entries_` пока является промежуточным Raft-side
результатом; изменение KV storage будет реализовано на этапе State Machine.

---

# PHASE 8 — KV State Machine

- [x] Создать StateMachine interface
- [x] Реализовать in-memory storage
- [x] PUT
- [x] GET
- [x] DELETE
- [x] Command serialization
- [x] Apply command

## Tests

- [x] PUT/GET
- [x] DELETE
- [x] Missing key
- [x] Multiple keys
- [x] State machine deterministic behavior

State Machine подключена к commit/apply path через `attach_state_machine()`.
Uncommitted entries не изменяют KV storage.

---

# PHASE 9 — Distributed KV

- [x] Передавать KV commands через Raft
- [x] Leader принимает write
- [x] Follower не принимает write как leader
- [x] Replicate write
- [x] Commit write
- [x] Apply write
- [x] Return result to client/service

## Tests

- [x] PUT through leader
- [x] GET after PUT
- [x] Data replicated to followers (Raft log)
- [x] Leader failure
- [x] New leader continues operations (Raft layer)
- [x] Old leader rejoins
- [x] Old leader catches up

Добавлен синхронный `KvService` с классифицированными результатами
`NotLeader`/`NotCommitted`. Client retry, leader discovery и linearizable read
protocol остаются отдельными этапами.

---

# PHASE 10 — Linearizability

- [x] Формально определить linearizable operation model
- [x] Определить linearizable GET mechanism
- [x] Зафиксировать решение в DECISIONS.md
- [x] Реализовать mechanism
- [ ] Добавить concurrent client tests
- [x] Добавить leader change tests
- [x] Добавить stale read tests

## Проверки

- [x] Write → immediate read (через leadership quorum confirmation)
- [ ] Concurrent reads/writes
- [x] Read during leader change (higher term probe)
- [x] Read from follower (отклоняется `NotLeader`)
- [x] Read after failover (через актуального leader)

Linearizable GET использует синхронное majority-подтверждение текущего leader
через пустой `AppendEntries`. Concurrent client tests остаются отдельной задачей.

---

# PHASE 11 — CAS

- [x] Определить CAS command
- [x] Реализовать CompareAndSet
- [x] CAS success
- [x] CAS failure
- [x] CAS через Raft
- [x] CAS result replication

## Tests

- [x] Successful CAS
- [x] Failed CAS
- [ ] Concurrent CAS
- [x] CAS during leader change (leader-only rejection/term semantics)
- [ ] CAS after node recovery

CAS реализован как committed Raft command. Concurrent client stress test и
проверка после recovery остаются отдельными задачами.

---

# PHASE 12 — Transactions

Перед началом:

- [x] Определить transaction model
- [x] Определить isolation semantics
- [x] Определить conflict semantics
- [x] Определить commit protocol
- [x] Зафиксировать решения в DECISIONS.md

## Implementation

- [x] BEGIN
- [x] READ
- [x] WRITE
- [x] COMMIT
- [x] ABORT
- [x] Multi-key transaction
- [x] Conflict detection
- [x] Atomic commit

## Tests

- [x] Empty transaction
- [x] Single-key transaction
- [x] Multi-key transaction
- [x] Commit
- [x] Abort
- [x] Conflict
- [x] Concurrent transactions
- [x] Leader failure during transaction

Транзакция реализована как одна атомарная `TransactionCommit` Raft-команда.
Ошибки READ не теряются и не превращаются в пустой commit.

---

# PHASE 13 — Persistence

Перед началом:

- [x] Определить persistent state
- [x] Определить log format
- [x] Определить recovery model
- [x] Зафиксировать решение в DECISIONS.md

## Implementation

- [x] Persist currentTerm
- [x] Persist votedFor
- [x] Persist log
- [x] Load state on startup
- [x] Recover after crash
- [x] Validate corrupted data

## Tests

- [x] Restart follower
- [x] Restart leader
- [x] Restart after committed entry
- [x] Restart after uncommitted entry
- [x] Recovery consistency

Реализован учебный бинарный snapshot `RaftPersistence`; KV storage
восстанавливается replay committed entries после подключения state machine.

---

# PHASE 14 — Client Library

- [x] Client class
- [x] Node configuration
- [x] Connection handling (in-process service references)
- [x] Leader hint
- [x] Leader discovery
- [x] PUT
- [x] GET
- [x] DELETE
- [x] CAS
- [x] Transactions (stateless client-facing API через HTTP)

---

# PHASE 15 — Retry

- [x] Define retryable errors
- [x] Define non-retryable errors
- [x] Implement timeout
- [x] Implement max attempts
- [x] Implement backoff
- [x] Update leader hint
- [x] Retry after leader failure (service-level failover)

## Tests

- [x] Retry after connection error (represented by retryable service result)
- [x] Retry after NotLeader
- [x] Retry after timeout
- [x] Max attempts
- [x] No infinite retry
- [x] Safe write retry semantics for CAS/committed service operations

Добавлен in-process `Client`. Настоящий сетевой client protocol и HTTP/RPC
connection handling остаются отдельным этапом API.

---

# PHASE 16 — Client Load Balancing

- [x] Define balancing strategy (known leader first, then bounded retry)
- [x] Maintain node list
- [x] Select node
- [x] Handle unavailable node
- [x] Update node health through retry/leader responses
- [x] Prefer known leader for linearizable writes

## External HTTP API

- [x] HTTP server lifecycle
- [x] Health endpoint
- [x] Status endpoint
- [x] GET key endpoint
- [x] PUT key endpoint
- [x] DELETE key endpoint
- [x] CAS endpoint
- [x] Transaction endpoints
- [x] HTTP client transport
- [x] Leader hint over HTTP client

---

# PHASE 17 — Dashboard Backend

- [x] Cluster status API
- [x] Node status API
- [x] Leader information
- [x] Term information
- [x] Commit index
- [x] Log index
- [x] Last applied
- [x] Node health

---

# PHASE 18 — Dashboard Frontend

- [x] Create React + TypeScript project
- [x] Cluster overview
- [x] Node cards
- [x] Leader indicator
- [x] Follower indicator
- [x] Candidate indicator
- [x] Term visualization
- [x] Commit index visualization
- [x] Log replication visualization
- [x] Connection state
- [x] Request metrics
- [x] Error metrics

## Live updates

- [x] Choose SSE for dashboard push updates
- [x] Implement live node status
- [x] Implement leader change event
- [x] Implement term update
- [x] Implement replication update

---

# PHASE 19 — Cluster Orchestration

- [x] Dockerfile
- [x] Docker Compose
- [x] 5 node configuration
- [x] Network configuration
- [x] Dashboard container
- [ ] Client demo (manual Compose PUT/GET verified; scripted demo remains)
- [x] One-command startup

Runtime validation completed with `scripts/run_docker_compose_demo.sh`: all five
nodes passed healthchecks and dashboard endpoints responded successfully.

Target:

docker compose up

должно запускать:

- node1
- node2
- node3
- node4
- node5
- dashboard

---

# PHASE 20 — Failure Demonstrations

Обязательно подготовить демонстрационные сценарии.

## Scenario 1

5 nodes

↓

Leader elected

↓

PUT

↓

GET

↓

Все узлы согласованы

---

## Scenario 2

5 nodes

↓

Leader elected

↓

Stop leader

↓

New leader elected

↓

PUT/GET продолжают работать

---

## Scenario 3

5 nodes

↓

Stop 1 follower

↓

Cluster continues

---

## Scenario 4

5 nodes

↓

Stop 2 nodes

↓

Majority remains

↓

Cluster continues

---

## Scenario 5

5 nodes

↓

Stop 3 nodes

↓

No quorum

↓

Writes stop

↓

Restore nodes

↓

Cluster recovers

---

# PHASE 21 — Testing

- [x] Unit tests
- [x] Integration tests
- [x] 3-node runtime process election smoke test
- [x] 3-node HTTP API/client/failover smoke test
- [x] 5-node runtime election/failure demo
- [x] Leader failure
- [x] Follower failure
- [x] Node process restart/recovery smoke test
- [x] Persistence validation regression tests
- [x] Transaction read-set regression test
- [x] Network delay (управляемая задержка исходящих test links)
- [x] Network partition (test links, majority/minority/recovery сценарии)
- [x] Concurrent requests (конкурентные PUT через независимые Client)
- [x] CAS concurrency (ровно один победитель при одинаковом expected value)
- [x] Transaction conflicts
- [x] Client retry

---

# PHASE 22 — Курсовая

## Теория

- [ ] Distributed systems
- [ ] CAP theorem
- [ ] Consistency models
- [ ] Linearizability
- [ ] Consensus
- [ ] Raft
- [ ] Leader election
- [ ] Log replication

## Проектирование

- [ ] Общая архитектура
- [ ] Архитектура узла
- [ ] Raft
- [ ] KV storage
- [ ] Transactions
- [ ] Client library
- [ ] Dashboard

## Реализация

- [ ] Raft
- [ ] Storage
- [ ] CAS
- [ ] Transactions
- [ ] Client
- [ ] Dashboard

## Исследование

- [ ] Failure tests
- [ ] Performance tests
- [ ] Latency
- [ ] Throughput
- [ ] Recovery time
- [ ] Cluster behavior

## Защита

- [ ] Подготовить объяснение Raft
- [ ] Подготовить explanation leader election
- [ ] Подготовить explanation log replication
- [ ] Подготовить explanation linearizability
- [ ] Подготовить explanation CAS
- [ ] Подготовить explanation transactions
- [ ] Подготовить explanation retry
- [ ] Подготовить demonstration сценарии

---

# CURRENT PRIORITY

На данный момент не начинать одновременно несколько больших подсистем.

Приоритет следующей разработки:

1. Небольшие улучшения перед stress-тестами завершены:
   - [x] структурированный leader hint/redirect во внешнем HTTP API;
   - [x] scripted Docker client demo с PUT/GET/CAS и failover;
   - [x] тест reconciliation конфликтующего persisted log suffix;
   - [x] базовые latency/throughput/recovery measurements.
2. Реализовать request ID и безопасный retry для записей:
   - [x] определить формат client/request ID;
   - [x] добавить deduplication уже обработанных committed команд;
   - [x] сохранить результат повторно полученного запроса;
   - [x] проверить PUT, CAS и transaction commit после retry;
   - [x] не добавлять вторую log entry, если исходная команда ещё uncommitted.
3. Длительные concurrent stress-тесты добавлены для in-process service и
   process-level Docker client; process-level network partition реализован,
   process-level network delay реализован.
4. ThreadSanitizer-конфигурация добавлена; запуск в текущем окружении
   блокируется ошибкой runtime `unexpected memory mapping`, не связанной с
   тестируемым кодом.
5. README, проектная документация и подготовка к защите

Сознательно отложено за пределы ближайшего этапа: полноценный WAL вместо
snapshot, сложная отмена уже выполняющегося синхронного вызова, production-grade
connection pool и полноценный network emulator.

3-node runtime smoke-сценарий реализован в `scripts/run_three_nodes.sh`: он
запускает три отдельных `raft_node`, проверяет выбор лидера и останавливает
процессы через `SIGTERM`.

5-node failure demo реализован в `scripts/run_five_nodes_failure_demo.sh`: он
проверяет выбор лидера, отказ лидера, потерю quorum и восстановление процессов.

5-node catch-up demo реализован в `scripts/run_five_nodes_catchup_demo.sh`: он
останавливает follower до новых committed entries, перезапускает его и
проверяет `log=3`, `commit=3`, `applied=3` после rejoin.

Transaction HTTP smoke-сценарий реализован в
`scripts/run_three_nodes_transaction_http_demo.sh`: он проверяет stateless
commit полного operation list и чтение committed значения.

После завершения каждого крупного этапа:

- обновить CURRENT_STATE.md;
- проверить TODO.md;
- при необходимости обновить DECISIONS.md.
