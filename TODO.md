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
- [ ] Определить StateMachine interface
- [x] Определить Transport interface

---

# PHASE 2 — Network Transport

Перед реализацией:

- [ ] Выбрать networking library
- [ ] Зафиксировать решение в DECISIONS.md
- [ ] Реализовать TCP/RPC transport
- [ ] Реализовать message serialization
- [ ] Добавить timeout
- [ ] Добавить connection handling
- [ ] Добавить network error handling

## Tests

- [ ] Node-to-node communication
- [ ] Connection failure
- [ ] Timeout
- [ ] Invalid message
- [ ] Reconnect

Следующая рабочая задача проекта: выбрать сетевой transport и зафиксировать
решение в `DECISIONS.md`, затем реализовать локально проверенный обмен
`RequestVote` и heartbeat через этот transport.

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

- [ ] Реализовать LogEntry
- [ ] Реализовать log storage
- [ ] Реализовать append
- [ ] Реализовать log index
- [ ] Реализовать previousLogIndex
- [ ] Реализовать previousLogTerm
- [ ] Реализовать conflict detection
- [ ] Реализовать conflict resolution

## Tests

- [ ] Append entry
- [ ] Replicate entry
- [ ] Reject incorrect prevLogIndex
- [ ] Reject incorrect prevLogTerm
- [ ] Resolve conflicting entries
- [ ] Replicate multiple entries

---

# PHASE 7 — Commit

- [ ] Реализовать commitIndex
- [ ] Реализовать matchIndex
- [ ] Реализовать nextIndex
- [ ] Реализовать majority commit
- [ ] Реализовать lastApplied
- [ ] Реализовать application of committed entries

## Tests

- [ ] Commit with 3/5 nodes
- [ ] No commit without quorum
- [ ] Apply committed command
- [ ] Leader updates commitIndex
- [ ] Follower applies committed entry

---

# PHASE 8 — KV State Machine

- [ ] Создать KV interface
- [ ] Реализовать in-memory storage
- [ ] PUT
- [ ] GET
- [ ] DELETE
- [ ] Command serialization
- [ ] Apply command

## Tests

- [ ] PUT/GET
- [ ] DELETE
- [ ] Missing key
- [ ] Multiple keys
- [ ] State machine deterministic behavior

---

# PHASE 9 — Distributed KV

- [ ] Передавать KV commands через Raft
- [ ] Leader принимает write
- [ ] Follower не принимает write как leader
- [ ] Replicate write
- [ ] Commit write
- [ ] Apply write
- [ ] Return result to client

## Tests

- [ ] PUT through leader
- [ ] GET after PUT
- [ ] Data replicated to followers
- [ ] Leader failure
- [ ] New leader continues operations
- [ ] Old leader rejoins
- [ ] Old leader catches up

---

# PHASE 10 — Linearizability

- [ ] Формально определить linearizable operation model
- [ ] Определить linearizable GET mechanism
- [ ] Зафиксировать решение в DECISIONS.md
- [ ] Реализовать mechanism
- [ ] Добавить concurrent client tests
- [ ] Добавить leader change tests
- [ ] Добавить stale read tests

## Проверки

- [ ] Write → immediate read
- [ ] Concurrent reads/writes
- [ ] Read during leader change
- [ ] Read from follower
- [ ] Read after failover

---

# PHASE 11 — CAS

- [ ] Определить CAS command
- [ ] Реализовать CompareAndSet
- [ ] CAS success
- [ ] CAS failure
- [ ] CAS через Raft
- [ ] CAS result replication

## Tests

- [ ] Successful CAS
- [ ] Failed CAS
- [ ] Concurrent CAS
- [ ] CAS during leader change
- [ ] CAS after node recovery

---

# PHASE 12 — Transactions

Перед началом:

- [ ] Определить transaction model
- [ ] Определить isolation semantics
- [ ] Определить conflict semantics
- [ ] Определить commit protocol
- [ ] Зафиксировать решения в DECISIONS.md

## Implementation

- [ ] BEGIN
- [ ] READ
- [ ] WRITE
- [ ] COMMIT
- [ ] ABORT
- [ ] Multi-key transaction
- [ ] Conflict detection
- [ ] Atomic commit

## Tests

- [ ] Empty transaction
- [ ] Single-key transaction
- [ ] Multi-key transaction
- [ ] Commit
- [ ] Abort
- [ ] Conflict
- [ ] Concurrent transactions
- [ ] Leader failure during transaction

---

# PHASE 13 — Persistence

Перед началом:

- [ ] Определить persistent state
- [ ] Определить log format
- [ ] Определить recovery model
- [ ] Зафиксировать решение в DECISIONS.md

## Implementation

- [ ] Persist currentTerm
- [ ] Persist votedFor
- [ ] Persist log
- [ ] Load state on startup
- [ ] Recover after crash
- [ ] Validate corrupted data

## Tests

- [ ] Restart follower
- [ ] Restart leader
- [ ] Restart after committed entry
- [ ] Restart after uncommitted entry
- [ ] Recovery consistency

---

# PHASE 14 — Client Library

- [ ] Client class
- [ ] Node configuration
- [ ] Connection handling
- [ ] Leader hint
- [ ] Leader discovery
- [ ] PUT
- [ ] GET
- [ ] DELETE
- [ ] CAS
- [ ] Transactions

---

# PHASE 15 — Retry

- [ ] Define retryable errors
- [ ] Define non-retryable errors
- [ ] Implement timeout
- [ ] Implement max attempts
- [ ] Implement backoff
- [ ] Update leader hint
- [ ] Retry after leader failure

## Tests

- [ ] Retry after connection error
- [ ] Retry after NotLeader
- [ ] Retry after timeout
- [ ] Max attempts
- [ ] No infinite retry
- [ ] Safe write retry semantics

---

# PHASE 16 — Client Load Balancing

- [ ] Define balancing strategy
- [ ] Maintain node list
- [ ] Select node
- [ ] Handle unavailable node
- [ ] Update node health
- [ ] Prefer known leader for linearizable writes

---

# PHASE 17 — Dashboard Backend

- [ ] Cluster status API
- [ ] Node status API
- [ ] Leader information
- [ ] Term information
- [ ] Commit index
- [ ] Log index
- [ ] Last applied
- [ ] Node health

---

# PHASE 18 — Dashboard Frontend

- [ ] Create React + TypeScript project
- [ ] Cluster overview
- [ ] Node cards
- [ ] Leader indicator
- [ ] Follower indicator
- [ ] Candidate indicator
- [ ] Term visualization
- [ ] Commit index visualization
- [ ] Log replication visualization
- [ ] Connection state
- [ ] Request metrics
- [ ] Error metrics

## Live updates

- [ ] Choose SSE or WebSocket
- [ ] Implement live node status
- [ ] Implement leader change event
- [ ] Implement term update
- [ ] Implement replication update

---

# PHASE 19 — Cluster Orchestration

- [ ] Dockerfile
- [ ] Docker Compose
- [ ] 5 node configuration
- [ ] Network configuration
- [ ] Dashboard container
- [ ] Client demo
- [ ] One-command startup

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

- [ ] Unit tests
- [ ] Integration tests
- [ ] 5-node cluster tests
- [ ] Leader failure
- [ ] Follower failure
- [ ] Node restart
- [ ] Network delay
- [ ] Network partition
- [ ] Concurrent requests
- [ ] CAS concurrency
- [ ] Transaction conflicts
- [ ] Client retry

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

Приоритет:

1. Project skeleton
2. CMake
3. Tests
4. Networking decision
5. Raft interfaces
6. Leader election
7. Heartbeat
8. Log replication
9. Commit
10. KV state machine

После завершения каждого крупного этапа:

- обновить CURRENT_STATE.md;
- проверить TODO.md;
- при необходимости обновить DECISIONS.md.
