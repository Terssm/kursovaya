# CURRENT_STATE.md

Последнее обновление: 2026-11-16

---

# 1. Статус проекта

Статус: Локальный исполняемый слой Leader Election и Heartbeat реализован

Текущий этап:

- базовая инфраструктура сборки и тестирования завершена;
- определены базовые типы Raft RPC и интерфейсы модулей;
- реализованы локальный каркас `RaftNode` и `InMemoryStorage`;
- базовый Leader Election через локальный обмен `RequestVote` реализован;
- добавлен тестируемый election timer с ручным `tick()` и запуском нового раунда;
- добавлена локальная обработка leader announcement и переход follower при
  объявлении лидера в актуальном term;
- проверены отсутствие двух победителей в одном term и локальный сценарий
  перевыбора после отказа старого лидера;
- реализован локальный heartbeat через `AppendEntries` без entries;
- follower проверяет term, запоминает лидера и сбрасывает election timer;
- сетевой transport и полноценный cluster harness еще не реализованы.

Основная цель ближайшего этапа:

Подключить heartbeat к transport, затем перейти к Raft log без применения
команд к KV state machine до отдельного этапа Commit.

---

# 2. Тема курсовой

Разработка отказоустойчивого распределенного Key-Value хранилища с поддержкой транзакций и линейной консистентностью на основе Raft.

---

# 3. Обязательные возможности

Проект должен реализовать:

- кластер минимум из 5 узлов;
- Raft consensus;
- leader election;
- log replication;
- отказоустойчивость;
- линейную консистентность;
- CAS;
- транзакции с несколькими ключами;
- клиентскую библиотеку;
- балансировку запросов;
- retry;
- dashboard;
- визуализацию состояния кластера.

---

# 4. Предварительный стек

Язык:
C++20

Система сборки:
CMake

Тестирование:
GoogleTest

Формат обмена:
JSON

Сетевой слой:
Будет выбран и зафиксирован в DECISIONS.md.

Dashboard:
React + TypeScript

Контейнеризация:
Docker / Docker Compose

---

# 5. Архитектура

Предварительная архитектура:

                    +----------------+
                    |    Client      |
                    |    Library     |
                    +-------+--------+
                            |
                            v
                    +---------------+
                    | HTTP / RPC API|
                    +-------+-------+
                            |
                            v
                    +---------------+
                    |   KV Server   |
                    +-------+-------+
                            |
                            v
                    +---------------+
                    |     Raft      |
                    +-------+-------+
                            |
                +-----------+-----------+
                |           |           |
                v           v           v
             Log       CommitIndex   StateMachine
                                      |
                                      v
                                  KV Storage


Dashboard:

Dashboard
    |
    v
Monitoring / HTTP API
    |
    +---- Node 1
    +---- Node 2
    +---- Node 3
    +---- Node 4
    +---- Node 5

---

# 6. Текущий прогресс

## Infrastructure

- [x] Git repository
- [x] CMake
- [x] C++20
- [x] GoogleTest
- [ ] Docker Compose
- [ ] CI

## Raft

- [x] Node abstraction (начальный интерфейс)
- [x] Базовые типы RPC и LogEntry
- [x] Начальные локальные переходы RaftNode
- [ ] Persistent term
- [~] votedFor (только volatile-поле RaftNode)
- [ ] Log
- [x] Follower/Candidate/Leader (роль и локальные переходы)
- [x] RequestVote обработка и отправка на уровне локальных вызовов
- [x] AppendEntries без entries (локальный heartbeat)
- [x] Election timeout (тестируемый ручной `tick()`)
- [x] Heartbeat (локальный `tick_heartbeat()`)
- [ ] Commit index
- [ ] Apply entries
- [x] Leader failover (локальный сценарий нового term)

## Storage

- [x] KV interface
- [x] In-memory storage (самостоятельный компонент)
- [ ] Persistence
- [ ] PUT
- [ ] GET
- [ ] DELETE
- [ ] CAS

## Transactions

- [ ] Transaction model
- [ ] Multi-key read
- [ ] Multi-key write
- [ ] Commit
- [ ] Abort
- [ ] Conflict handling
- [ ] Atomicity tests

## Client

- [ ] Client API
- [ ] Node list
- [ ] Leader discovery
- [ ] Retry
- [ ] Timeout
- [ ] Load balancing
- [ ] Error handling

## Dashboard

- [ ] Dashboard project
- [ ] Cluster overview
- [ ] Node roles
- [ ] Terms
- [ ] Commit indexes
- [ ] Log indexes
- [ ] Current leader
- [ ] Live updates
- [ ] Failure visualization

## Documentation

- [ ] Architecture
- [ ] Raft explanation
- [ ] Storage design
- [ ] Transaction model
- [ ] Client design
- [ ] Dashboard
- [ ] Testing
- [ ] Performance evaluation

---

# 7. Сейчас работаем над

Завершён локальный этап Leader Election и Heartbeat. Межузловой transport пока
не выбран и не подключён, поэтому RPC проверяются прямыми вызовами методов.

Следующая непосредственная задача:

Выбрать и зафиксировать сетевой transport, затем подключить к нему RequestVote
и heartbeat. После этого перейти к Raft log и `AppendEntries` с entries.

Результат текущей сессии:

- CMake Debug-конфигурация собирается;
- target `raft_core` собирается;
- target `raft_unit_tests` собирается;
- CTest обнаруживает и успешно запускает 27 unit- и cluster-тестов;
- target `raft_cluster_tests` собирается;
- CTest обнаруживает и успешно запускает 27 unit- и cluster-тестов;
- подробное обоснование стека находится в `docs/technology_stack.txt`.

---

# 8. Известные решения

Пока окончательно не определены:

- сетевой фреймворк;
- формат внутреннего RPC;
- формат persistence;
- структура Raft log;
- модель транзакций;
- стратегия linearizable reads;
- стратегия leader discovery;
- механизм dashboard updates.

Все существенные решения должны быть зафиксированы в DECISIONS.md.

---

# 9. Ограничения

Проект учебный.

Главный приоритет:

1. корректность;
2. понятность;
3. тестируемость;
4. демонстрируемость на защите;
5. отказоустойчивость;
6. производительность.

Не усложнять архитектуру ради production-grade возможностей, которые не нужны для курсовой.

---

# 10. Ближайшие цели

1. Выбрать и зафиксировать transport для межузловых RPC.
2. Подключить heartbeat и RequestVote к transport.
3. После этого перейти к Raft log и AppendEntries с entries.
