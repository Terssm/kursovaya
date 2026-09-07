# CURRENT_STATE.md

Последнее обновление: 2026-09-07

---

# 1. Статус проекта

Статус: Создан каркас проекта

Текущий этап:

- проектирование архитектуры;
- подготовка структуры C++ проекта;
- подготовка инфраструктуры разработки.

Основная цель ближайшего этапа:

Создать минимальный CMake-проект и определить архитектурные границы компонентов до начала реализации Raft.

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
- [ ] CMake (создан пустой файл-заготовка)
- [ ] C++20
- [ ] GoogleTest
- [ ] Docker Compose
- [ ] CI

## Raft

- [ ] Node abstraction
- [ ] Persistent term
- [ ] votedFor
- [ ] Log
- [ ] Follower
- [ ] Candidate
- [ ] Leader
- [ ] RequestVote
- [ ] AppendEntries
- [ ] Election timeout
- [ ] Heartbeat
- [ ] Commit index
- [ ] Apply entries
- [ ] Leader failover

## Storage

- [ ] KV interface
- [ ] In-memory storage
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

Созданием первоначальной структуры repository.

Следующая непосредственная задача:

Создать CMake-проект и базовую структуру модулей без реализации сложной логики.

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

1. Создать структуру проекта.
2. Настроить CMake.
3. Настроить тесты.
4. Выбрать networking stack.
5. Спроектировать Node/Raft interfaces.
6. Реализовать минимальный Raft election.
7. Добавить heartbeat.
8. Добавить log replication.
9. Добавить KV state machine.
10. Добавить отказоустойчивые cluster tests.
