# DECISIONS.md

# Architecture Decision Log

Этот файл содержит важные архитектурные решения проекта.

Не изменять существующее решение молча.

Если решение существенно меняется:
1. сохранить старое решение;
2. добавить новую запись;
3. указать причину изменения.

---

# ADR-001 — Язык проекта

Дата: 2026-09-02

Решение:

Основной язык проекта — C++20.

Причины:

- язык требуется/подходит для курса;
- позволяет изучить многопоточность;
- подходит для сетевого программирования;
- позволяет реализовать собственные структуры данных;
- подходит для демонстрации низкоуровневых аспектов распределенной системы.

---

# ADR-002 — Система сборки

Дата: 2026-09-02

Решение:

Использовать CMake.

Причины:

- стандартный инструмент для C++;
- удобная работа с несколькими модулями;
- удобно запускать на разных компьютерах;
- хорошо подходит для CI;
- удобно подключать тесты.

---

# ADR-003 — Тестовый фреймворк

Дата: 2026-09-02

Решение:

Предварительно использовать GoogleTest.

Статус:

Необходимо подтвердить после создания базового проекта.

---

# ADR-004 — Архитектура Raft

Дата: 2026-09-02

Решение:

Raft является отдельным модулем и не должен напрямую зависеть от HTTP API или dashboard.

Основные компоненты:

- RaftNode;
- RaftState;
- PersistentState;
- VolatileState;
- Log;
- StateMachine;
- Transport.

---

# ADR-005 — Разделение Raft и KV State Machine

Дата: 2026-09-02

Решение:

Raft отвечает за согласованный порядок команд.

KV State Machine отвечает за применение committed команд.

Логическая цепочка:

Client
→ Leader
→ Raft Log
→ Replication
→ Commit
→ State Machine
→ KV Storage

Причина:

Это позволяет отделить механизм консенсуса от состояния приложения.

---

# ADR-006 — Минимальный кластер

Дата: 2026-09-02

Решение:

Поддерживать минимум 5 узлов.

Для 5 узлов большинство:

3 узла.

Это позволяет продемонстрировать отказоустойчивость при отказе до 2 узлов при сохранении quorum.

---

# ADR-007 — Dashboard

Дата: 2026-09-02

Решение:

Dashboard является отдельным frontend-приложением.

Предварительный стек:

React + TypeScript.

Dashboard получает состояние через отдельный monitoring/API слой.

Dashboard не содержит Raft-логику.

---

# ADR-008 — Наблюдаемое состояние узла

Dashboard должен иметь возможность получить минимум:

- node ID;
- role;
- current term;
- leader ID;
- commit index;
- last applied;
- last log index;
- connection state.

Желательные дополнительные метрики:

- election count;
- request count;
- replication lag;
- request latency;
- error count.

---

# ADR-009 — Client Library

Клиентская библиотека должна быть отдельным модулем.

Клиент не должен предполагать, что один конкретный узел всегда является лидером.

Клиент должен иметь список известных узлов.

При получении информации о лидере клиент обновляет свой leader hint.

При недоступности узла клиент должен иметь возможность выполнить retry.

---

# ADR-010 — Retry

Retry должен иметь:

- ограничение числа попыток;
- timeout;
- классификацию ошибок;
- backoff.

Нельзя бесконечно повторять запрос.

Особое внимание уделять операциям записи.

Retry semantics должны быть определены до реализации транзакций.

---

# ADR-011 — Linearizable Reads

Статус: Принято для текущей учебной реализации.

Механизм:

- `GET` принимается только узлом в роли `Leader`;
- перед чтением leader отправляет пустой `AppendEntries` текущего term всем
  peer-узлам;
- локальный голос leader считается первым подтверждением;
- чтение разрешается только после ответа `success` от majority узлов;
- ответ с большим term переводит leader в follower, а чтение завершается
  ошибкой `NoQuorum`;
- отсутствие majority также возвращает `NoQuorum`.

Это упрощённый ReadIndex-подобный механизм. Он не читает данные с follower и
не считает локальную роль leader достаточной гарантией актуальности. При
потере quorum старый leader не возвращает stale value.

Ограничения:

- подтверждение выполняется синхронно;
- отдельный read context/index пока не передаётся в RPC;
- конкурентные клиентские сценарии и полноценный HTTP API будут добавлены
  позже.

---

# ADR-022 — Compare-and-Set

Дата: 2026-11-23

Статус: Принято.

Решение:

`CompareAndSet` является отдельной Raft-командой. Она содержит key,
expected value и new value. Сравнение и изменение выполняются только при
применении committed entry к `KeyValueStateMachine`; service не выполняет
предварительный локальный read.

Результат CAS сохраняется по индексу применённой записи и возвращается как:

- `None` — сравнение совпало и значение изменено;
- `Conflict` — сравнение не совпало, значение не изменено;
- `NotCommitted` — запись не получила majority.

Причина:

Такой порядок помещает compare и set в общий согласованный log и не позволяет
двум конкурентным запросам независимо принять одно и то же старое значение.

---

# ADR-012 — Transactions

Статус: Принято для учебной реализации.

Модель:

- `BEGIN` создаёт локальный объект `Transaction`;
- `READ` выполняет linearizable read через `KvService`;
- `WRITE` и `DELETE` буферизуют операции вместе с прочитанным expected value;
- `COMMIT` формирует одну `TransactionCommit` Raft-команду;
- state machine сначала проверяет expected value всех операций, затем применяет
  все изменения;
- конфликт оставляет все ключи транзакции без изменений;
- `ABORT` очищает буфер и не создаёт Raft entry.
- ошибка во время `READ` сохраняется в transaction и возвращается при `COMMIT`
  без создания Raft entry;
- после `COMMIT` или `ABORT` transaction становится неактивной.

Изоляция: оптимистическая проверка конфликтов при commit. Snapshot isolation
не заявляется: чтения выполняются последовательно через текущего leader.

При смене leader commit должен быть повторён клиентом только если операция не
получила подтверждённого результата. Полная retry-семантика транзакций будет
уточнена вместе с внешним API.

---

# ADR-013 — Storage

Статус:

Предварительно.

Первый вариант:

In-memory KV storage.

Причина:

Сначала необходимо доказать корректность Raft + State Machine.

Persistence будет добавляться отдельным этапом.

---

# ADR-014 — Persistence

Статус: Принято для первого recovery-этапа.

Решение:

- сохранять `currentTerm`, `votedFor`, `commitIndex` и полный in-memory Raft
  log в бинарный snapshot-файл;
- snapshot имеет magic header и version;
- запись выполняется во временный файл, затем заменяет основной через rename;
- при старте `RaftNode` загружает snapshot;
- после `attach_state_machine()` committed entries replay-ятся до `commitIndex`;
- uncommitted entries сохраняются в log для последующей reconciliation, но не
  применяются к KV storage;
- повреждённые данные отклоняются через `PersistenceError`.

Ограничения: это учебный snapshot, а не production WAL; fsync policy и
compaction пока не реализованы. KV storage восстанавливается replay committed
Raft entries.

---

# ADR-015 — Internal RPC

Статус:

НЕ ПРИНЯТО.

Необходимо выбрать сетевой стек для внутренних Raft RPC.

Критерии:

- C++20 compatibility;
- простота разработки;
- поддержка concurrent connections;
- timeout;
- возможность моделировать network failure;
- удобство тестирования.

---

# ADR-016 — HTTP API

HTTP API предназначен для:

- клиентских запросов;
- dashboard;
- health/status;
- cluster information.

HTTP handlers не должны содержать бизнес-логику Raft.

---

# ADR-017 — Docker

Статус:

Предварительно принято.

Для локальной демонстрации использовать Docker Compose.

Цель:

Запуск 5 узлов одной командой.

Примерная схема:

node1
node2
node3
node4
node5
dashboard

Реализация:

- пять `raft_node` запускаются отдельными Compose-сервисами;
- внутренние Raft RPC используют DNS-имена `node1` ... `node5`;
- snapshot каждого узла хранится в отдельном Docker volume;
- dashboard backend запускается отдельным сервисом;
- React frontend собирается отдельно и отдаётся nginx с proxy `/api` в backend;
- наружу публикуются только HTTP API, dashboard backend и frontend.

Ограничения: это локальный учебный deployment без TLS и authentication.

---

# ADR-018 — Главный принцип разработки

Проект является учебным.

Если существует выбор между:

A) сложной production-grade архитектурой;

B) более простой, хорошо объяснимой и тестируемой архитектурой;

для курсовой предпочтительно B, если это не нарушает заявленные требования проекта.

---

# ADR-019 — Первый исполняемый слой проекта

Дата: 2026-11-05

Статус: Принято.

Решение:

Первый исполняемый слой проекта состоит из библиотеки `raft_core`,
unit-тестов GoogleTest/CTest, базовых структур Raft RPC, локального
`RaftNode` и `InMemoryStorage`. Сетевой transport, полноценный election loop,
log replication и persistence не включаются в этот слой.

Причины:

- получить минимальный собираемый и проверяемый проект;
- сначала зафиксировать границы модулей и инварианты состояния узла;
- не связывать проверку Raft с конкретной сетевой библиотекой;
- двигаться по обязательной последовательности: Leader Election, Log
  Replication, Commit, Linearizable Reads;
- сохранить учебную реализацию понятной и тестируемой.

Ограничение:

Наличие локальных методов `start_election()` и `become_leader()` не означает,
что Leader Election завершен. Этап считается завершенным только после
реализации RequestVote, majority, election timeout и соответствующих тестов.

---

# ADR-020 — Тестируемый election timer

Дата: 2026-11-16

Статус: Принято.

Решение:

На текущем локальном этапе election timer моделируется методом `tick(duration)`,
который получает прошедшее время и при истечении таймаута запускает новый
элекционный раунд. Таймаут выбирается псевдослучайно в заданном диапазоне.

Причины:

- тесты не зависят от реального времени;
- не требуется преждевременно добавлять фоновый поток и синхронизацию;
- сетевой transport остаётся отделённым от логики Raft;
- поведение таймера можно воспроизводимо проверять в unit- и cluster-тестах.

Ограничение:

`tick()` не является сетевым event loop. Интеграция с transport и реальным
планировщиком времени будет отдельной задачей после стабилизации локального
Leader Election.

---

# ADR-021 — Internal RPC transport

Дата: 2026-11-23

Статус: Принято для первого сетевого этапа.

Решение:

Для межузловых Raft RPC использовать POSIX TCP sockets без внешнего сетевого
фреймворка. Сообщения передаются синхронным request/response обменом поверх
length-prefixed бинарного протокола. Сервер transport принимает соединения в
отдельном accept-потоке, а отправитель открывает TCP-соединение на один RPC.
Методы transport возвращают соответствующий RPC response, чтобы Raft мог
учитывать голоса и term удаленного узла.

Причины:

- не добавляет внешнюю зависимость вроде Boost.Asio;
- доступен в стандартной Linux-среде проекта;
- явно показывает границы сообщения, сериализацию и обработку ошибок;
- позволяет задавать timeout и моделировать отказ соединения в тестах;
- достаточно прост для объяснения на защите.

Ограничения:

- текущая реализация не является production-grade пулом соединений;
- пока поддерживаются `RequestVote` и heartbeat без entries;
- интеграция callbacks transport с `RaftNode` будет отдельным шагом;
- persistence, конкурентная обработка нескольких RPC и log replication не
  входят в это решение.

---

# ADR-023 — Runtime одного узла

Дата: 2026-11-23

Статус: Принято для первого runtime-этапа.

Решение:

- запуск отдельного узла выполняется executable `raft_node`;
- конфигурация передаётся через CLI: `--id`, `--bind`, повторяемые `--peer` и
  обязательный `--data`;
- runtime создаёт `RaftPersistence`, `RaftNode`, in-memory KV state machine и
  `TcpTransport`;
- основной цикл с шагом 10 ms вызывает election timer, heartbeat и log
  replication;
- callbacks TCP и scheduler используют общий timed mutex для доступа к `RaftNode`;
- входящий callback не ждёт mutex бесконечно во время исходящего RPC и возвращает
  отрицательный RPC-ответ при временной занятости узла;
- `SIGINT` и `SIGTERM` завершают цикл, сохраняют snapshot и останавливают
  transport.

Причины:

- минимальный исполняемый слой позволяет запускать узлы отдельными процессами;
- orchestration не смешивается с алгоритмом Raft и HTTP API;
- простой CLI подходит для локальной демонстрации и последующего Docker Compose.

Ограничения:

- runtime пока не предоставляет внешний client API;
- KV storage остаётся in-memory и восстанавливается через replay committed log;
- rejoin/catch-up и полноценная многопоточная обработка клиентских запросов
  являются следующими этапами.

---

# ADR-024 — Защита runtime и persistence после аудита

Дата: 2026-11-23

Статус: Принято для текущей учебной реализации.

Решение:

- временные TCP client sockets управляются RAII и закрываются также при
  исключениях `connect`, `send`, `recv` и decode;
- неудачный `TcpTransport::start()` закрывает listen socket и возвращает объект
  в состояние `stopped`;
- snapshot validation проверяет плотную нумерацию log entries, границу
  `commitIndex` и то, что term записи не превышает `currentTerm`;
- `Transaction::read()` сохраняет первое значение ключа в read-set, поэтому
  последующая запись проверяется относительно состояния на момент чтения;
- runtime callback не блокируется бесконечно на mutex во время исходящего RPC.

Ограничения:

- внешний API и полноценная отмена уже выполняющегося client request ещё не
  реализованы;
- runtime scheduler пока остаётся учебным синхронным циклом.

---

# ADR-025 — Первый внешний HTTP API

Дата: 2026-11-23

Статус: Принято для первого API-подэтапа.

Решение:

- HTTP server реализуется отдельным POSIX socket-модулем `HttpServer`;
- runtime включает его опциональным параметром `--http-bind host:port`;
- `GET /health` возвращает состояние процесса;
- `GET /status` возвращает node ID, term, role, commit index, last applied и
  last log index;
- `GET /kv/<key>` выполняет linearizable leader-only read через `KvService`;
- `PUT /kv/<key>` принимает JSON `{"value":"..."}` и создаёт committed Put;
- `DELETE /kv/<key>` создаёт committed Delete;
- follower и узел без quorum возвращают HTTP 503, missing key возвращает 404,
  конфликт возвращает 409;
- HTTP handlers не содержат Raft-алгоритм и используют только `KvService` и
  наблюдаемые методы `RaftNode`.

Ограничения:

- JSON parser является минимальным учебным parser-ом и пока поддерживает только
  строковое поле `value`;
- HTTP server обрабатывает соединения последовательно в accept-потоке;
- внешний CAS, transactions, leader redirect и полноценный client protocol
  будут отдельными подэтапами.

---

# ADR-026 — HTTP client transport

Дата: 2026-11-23

Статус: Принято для текущего учебного API.

Решение:

- `HttpClient` хранит список node endpoints и optional leader hint;
- операции перебирают hint первым, затем остальные узлы;
- transport failures и HTTP 503/502/504 повторяются с ограничением
  `max_attempts` и `backoff`;
- HTTP 409 для CAS является окончательным конфликтом и не повторяется;
- timeout задаётся через socket send/receive timeout одной попытки.

Ограничение: неизвестный результат записи после сетевого разрыва требует
отдельной idempotency semantics; текущий учебный API не вводит request IDs.

---

# ADR-027 — Stateless HTTP transactions

Дата: 2026-11-23

Статус: Принято и реализовано для учебного transaction API.

Маршруты:

- `HttpTransaction` хранит read-set и buffered operations на стороне клиента;
- `POST /transactions/commit` принимает JSON с полным массивом операций, включая
  `type`, `key`, `expected` и `value` для `put`;
- сервер сразу создаёт одну `TransactionCommit` Raft-команду;
- повторная отправка полного commit может быть выполнена через другой узел после
  смены лидера;
- HTTP process не хранит промежуточное transaction session state.

Это соответствует уже существующей optimistic conflict detection модели
`TransactionCommit` и не требует репликации промежуточных `BEGIN/WRITE` команд.
Ограничение: request-id deduplication для неизвестного результата записи ещё не
реализован.

---

# ADR-028 — Dashboard backend

Дата: 2026-11-23

Статус: Принято для первого dashboard-подэтапа.

Решение:

- `dashboard_backend` является отдельным executable и не содержит Raft-логики;
- backend получает список узлов через повторяемый CLI `--node id=host:port`;
- `GET /api/cluster` синхронно опрашивает `GET /status` каждого узла;
- ответ содержит `leader_id`, массив nodes, `node_id`, `healthy` и исходный
  status payload узла;
- `GET /health` backend возвращает собственное состояние.

Ограничения: polling выполняется на каждый HTTP-запрос, timeout опроса равен
200 ms, live updates и frontend реализуются отдельными этапами.

---

# ADR-029 — Первый Dashboard frontend

Дата: 2026-11-23

Статус: Принято для текущего frontend-подэтапа.

Решение:

- frontend реализуется как отдельное React + TypeScript приложение на Vite;
- frontend получает состояние только через `GET /api/cluster` и не содержит
  Raft-логики;
- на первом этапе используется polling с интервалом 2 секунды;
- в production build API base URL задаётся через `VITE_API_BASE_URL`, а в
  локальной разработке `/api` проксируется на `127.0.0.1:5900`;
- при недоступности backend UI показывает состояние ошибки и продолжает
  периодические попытки обновления.

Причины:

- polling соответствует уже реализованному синхронному dashboard backend;
- не требуется менять C++ HTTP server и добавлять SSE/WebSocket protocol;
- решение проще проверить и объяснить на текущем учебном этапе.

Ограничения:

- события leader/term/replication пока доставляются через следующий polling.

---

# ADR-030 — Dashboard metrics

Дата: 2026-11-23

Статус: Принято для текущей учебной реализации.

Решение:

- metrics собираются в `dashboard_backend`, а не в Raft или KV runtime;
- backend считает HTTP requests, HTTP errors, average/max request latency,
  node polling count, polling failures и average/max polling latency;
- counters и latency доступны через `GET /api/metrics`;
- frontend получает `/api/cluster` и `/api/metrics` в каждом polling cycle и
  показывает request/error/latency показатели.

Причина:

Так dashboard измеряет собственный monitoring/API слой и не искажает
внутреннюю Raft-логику дополнительными счётчиками.

Ограничения:

- metrics хранятся только в памяти процесса dashboard backend;
- после перезапуска counters обнуляются;
- metrics пока не разделены по endpoint и node ID.

---

# ADR-031 — Dashboard SSE live updates

Дата: 2026-11-23

Статус: Принято для текущей учебной реализации.

Решение:

- dashboard backend предоставляет потоковый `GET /api/events`;
- события передаются в формате Server-Sent Events с типом `snapshot`;
- каждый snapshot содержит cluster payload и dashboard metrics;
- backend отправляет snapshot каждые 2 секунды и heartbeat-комментарий;
- frontend использует браузерный `EventSource` и полагается на его автоматическое
  переподключение;
- HTTP server обслуживает подключения в отдельных client threads, поэтому
  долгоживущий SSE stream не блокирует обычные API-запросы;
- при остановке сервера активные client sockets закрываются, после чего threads
  присоединяются к основному процессу.

Причины:

- dashboard нужен только однонаправленный поток server-to-browser;
- SSE проще WebSocket для текущего monitoring API и поддерживается браузером
  без дополнительной библиотеки;
- snapshot сохраняет единый формат данных для cluster state и metrics.

Ограничения:

- события пока формируются периодическим snapshot, а не мгновенно при каждом
  внутреннем Raft-событии;
- состояние не хранится для replay, поэтому после переподключения frontend
  получает новый текущий snapshot;
- client threads являются учебной реализацией и не заменяют production-grade
  connection pool.
