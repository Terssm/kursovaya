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

Статус: Обновлено после R2; принято для текущей учебной реализации.

Механизм:

- `GET` принимается только узлом в роли `Leader`;
- перед чтением leader отправляет пустой `AppendEntries` текущего term всем
  peer-узлам;
- локальный голос leader считается первым подтверждением;
- чтение разрешается только после ответа `success` от majority узлов;
- ответ с большим term переводит leader в follower, а чтение завершается
  ошибкой `NoQuorum`;
- отсутствие majority также возвращает `NoQuorum`.
- после election leader устанавливает current-term barrier: если в текущем term
  ещё нет записи, добавляется пустая `Noop`-команда и реплицируется на majority;
  только после её commit разрешаются reads и завершается retry старых записей.
- `Noop` не изменяет KV StateMachine, но проходит через обычный log/commit/apply
  path и сохраняется в persistence.

Это упрощённый ReadIndex-подобный механизм. Он не читает данные с follower и
не считает локальную роль leader достаточной гарантией актуальности. При
потере quorum старый leader не возвращает stale value.

Ограничения:

- подтверждение выполняется синхронно;
- отдельный read context/index пока не передаётся в RPC;
- barrier выполняется синхронно и использует обычную Raft log entry вместо
  отдельного ReadIndex context;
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
- команда содержит отдельный полный `read_set` из ключей и expected values;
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

Статус: Обновлено в R6 для текущей учебной snapshot-модели.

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
- snapshot write выполняет `fsync` временного файла, `rename` основного файла и
  `fsync` родительского каталога;
- trailing bytes после полного snapshot отклоняются;
- при ошибке persistence до подтверждения записи in-memory append откатывается.

Ограничения: это учебный snapshot, а не production WAL; checksum/compaction и
power-loss VM tests не реализованы. KV storage восстанавливается replay committed
Raft entries. Fault-injection seam и terminal fail-stop policy реализованы для
ошибок file sync/rename/directory sync.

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

# ADR-036 — Runtime ownership и monotonic scheduler

Дата: 2026-11-26

Статус: Принято для текущего учебного R5-подэтапа.

Решение:

- В process runtime единственным владельцем `RaftNode` является `main()`;
  callbacks TCP, HTTP handler и scheduler получают доступ только через общий
  `std::timed_mutex`.
- В `RaftCluster` каждый узел имеет отдельный mutex; transport callbacks,
  scheduler tick и наблюдение роли сериализуются этим mutex.
- Scheduler измеряет прошедшее время через `steady_clock`, а не предполагает,
  что RPC/disk/lock операции всегда занимают ровно один tick.
- `TcpTransport` регистрирует accepted socket до чтения frame, задаёт socket
  deadlines и synchronously joins client threads при stop.

Ограничения:

- исходящие RPC в process runtime пока выполняются под node mutex;
- stale response context и полное выведение RPC из state mutex относятся к
  следующему R5-подэтапу;
- TSAN в текущем окружении блокируется `unexpected memory mapping`.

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

---

# ADR-032 — Test network fault injection and service serialization

Дата: 2026-11-25

Статус: Принято для учебных тестов.

Решение:

- `TcpTransport` поддерживает управляемую исходящую задержку и блокировку link
  для конкретного peer;
- `RaftCluster` предоставляет тестовые методы настройки этих faults без
  изменения бинарного RPC-протокола;
- fault injection применяется отдельно к каждому направлению, поэтому тесты
  могут моделировать симметричную или асимметричную partition;
- `KvService` сериализует операции одного узла через mutex;
- конкурентные клиенты создаются независимо, чтобы их `leader_hint` не был
  разделяемым состоянием.

Причины:

- можно проверять partition, delay, сохранение quorum и recovery в deterministic
  in-process cluster;
- production TCP runtime и wire protocol не усложняются тестовой логикой;
- последовательное выполнение Raft/KV операции на одном сервисе устраняет
  гонки между append, commit и apply на сервисной границе.

Ограничения:

- это fault injection для тестового `RaftCluster`, а не полноценный network
  emulator для отдельных runtime-процессов;
- timeout не прерывает уже начатый `sleep_for`, поэтому длительность delay в
  тестах должна быть ограничена;
- длительные stress-тесты и проверка data races через ThreadSanitizer остаются
  отдельной задачей.

---

# ADR-033 — Randomized cluster election timeouts

Дата: 2026-11-25

Статус: Принято.

Решение:

- каждый `RaftNode` получает случайный election timeout из диапазона
  `150-300 ms` в `RaftCluster`;
- генератор случайных чисел инициализируется через `std::random_device`;
- после каждого нового election timeout выбирается заново;
- cluster-тесты не предполагают конкретный ID лидера и находят его по роли.

Причина:

Фиксированные таймауты по ID искусственно делали `node1` постоянным первым
кандидатом. Случайный timeout ближе к реальной модели Raft и уменьшает
зависимость отказоустойчивых сценариев от конкретного узла.

Ограничение:

Тесты, которым нужна точная временная последовательность, продолжают создавать
`RaftNode` с явно заданным диапазоном timeout.

---

# ADR-034 — HTTP leader hint

Дата: 2026-11-25

Статус: Принято.

Решение:

- `/status` внешнего узла содержит поле `leader_id`, либо `null`, если лидер
  неизвестен;
- ответы `503` от service operations добавляют заголовок `X-Raft-Leader`, если
  узел знает текущего лидера;
- `HttpClient` читает этот заголовок и ставит указанную ноду первой в следующем
  порядке попыток;
- запросы не перенаправляются автоматически на URL другого узла: клиент
  использует собственный список endpoints и обновлённый hint.

Причины:

- follower может сообщить клиенту полезную информацию вместо безымянного
  `503`;
- клиент быстрее достигает лидера и не требует жёстко заданного node ID;
- решение сохраняет HTTP handlers тонкими и не вводит URL-level redirect для
  внутренних Docker/loopback адресов.

Ограничение: если follower не знает лидера, заголовок отсутствует. Request ID
и безопасная семантика повторения записи описаны в ADR-035.

---

# ADR-035 — Request ID и deduplication записей

Дата: 2026-11-25

Статус: Принято для текущей учебной реализации.

Решение:

- внешний клиент формирует постоянную для одной логической операции пару
  `(client_id, request_id)`;
- пара передаётся HTTP-заголовками `X-Client-Id` и `X-Request-Id`;
- identity входит в `Command`, поэтому реплицируется вместе с Raft log и
  сохраняется persistence snapshot;
- после применения committed entry узел хранит результат по identity;
- повтор уже применённой команды не вызывает повторное изменение KV storage и
  возвращает исходные `index` и success/conflict result;
- одна операция клиента использует один identity на все retry, а новые
  логические операции получают новый request ID.
- in-process `Client` также формирует свою session identity; копирование и
  перемещение клиента запрещены, чтобы случайно не разделять счётчик identity.
- collision одной identity с другим payload возвращает `InvalidRequest`, а не
  исходный success; частичная identity также отклоняется.
- внешний клиент принимает успешный write response только при наличии числового
  `index`; malformed/partial response не считается success.

Причины:

Потеря ответа после commit является нормальной сетевой ситуацией. Без identity
клиент не может отличить retry уже выполненной записи от новой записи. Хранение
deduplication результата в Raft node, а не только в HTTP server, позволяет
перенести обработку запроса на нового лидера после failover.

Ограничения:

- текущая реализация deduplicates уже применённые команды;
- retry до commit переиспользует найденную в log entry и не добавляет вторую
  entry с тем же identity;
- retention/compaction deduplication table пока не реализованы;
- collision разных payload с одной identity классифицируется как
  `InvalidRequest`; retention/compaction deduplication table пока не реализованы.

---

# ADR-037 — Persistence ownership, explicit CAS presence и TSAN procedure

Дата: 2026-11-26

Статус: Принято для текущей учебной реализации.

Решение:

- `RaftPersistence` захватывает advisory exclusive lock-файл при создании
  объекта и удерживает его до уничтожения владельца;
- второй процесс не может одновременно открыть тот же snapshot для записи и
  получает `PersistenceError`;
- CAS и transaction read-set используют отдельный `expected_present`, поэтому
  отсутствие ключа и существующее пустое значение не смешиваются;
- TSAN запускается с `RAFTKV_ENABLE_TSAN=ON`, PRE_TEST GoogleTest discovery и
  `setarch $(uname -m) -R` в окружении, где обычный запуск даёт
  `unexpected memory mapping`;
- shutdown `HttpServer` использует atomic listen fd и порядок
  `running=false -> shutdown -> join accept thread -> close`.

Причины:

- lock lifetime нужен для защиты от двух владельцев одного snapshot path;
- presence нельзя выводить из пустой строки, потому что empty является валидным
  KV-значением;
- workaround TSAN относится к ограничению ASLR/runtime среды, а не к логике
  приложения;
- порядок shutdown должен исключать гонку между accept-loop и закрытием fd.

Ограничения:

- advisory lock защищает процессы, которые используют тот же lock protocol;
- автоматической migration старых snapshot formats нет;
- TSAN покрывает unit/cluster tests, но длительный process soak и power-loss
  testing остаются отдельными проверками.

---

# ADR-038 — Operation deadlines и readiness endpoint

Дата: 2026-11-26

Статус: Принято для текущей учебной реализации.

Решение:

- HTTP client, TCP RPC и HTTP request parsing используют monotonic absolute
  deadline одной логической операции, включая connect, frame I/O и retry
  backoff; отдельные socket timeouts не считаются общим budget.
- Узел предоставляет `GET /ready`. Ответ `200` разрешён только текущему
  leader после majority leadership probe; `/health` сохраняет более слабую
  семантику доступности процесса.
- Dashboard использует `/ready` для readiness и отдельно показывает
  `reachable_majority`; доступность HTTP endpoints не объявляется quorum Raft.

Причины:

- timeout должен ограничивать всю клиентскую операцию, а не каждый syscall или
  отдельную попытку retry;
- наблюдаемость не должна выдавать сетевую доступность за подтверждённую
  готовность к линейризуемым операциям;
- явный endpoint позволяет dashboard не дублировать Raft-логику.

Ограничения:

- readiness является синхронным majority probe и не заменяет production
  ReadIndex protocol;
- длительный soak, power-loss testing, TLS/authentication и production
  certification остаются за пределами учебного scope.

---

# ADR-039 — Process runtime synchronization and bounded RPC deadline

Дата: 2026-11-26

Статус: Принято для текущей учебной реализации.

Решение:

- Process runtime использует один обычный `std::mutex` для всех обращений к
  `RaftNode` из scheduler, TCP callbacks и HTTP handler.
- Исходящие RPC выполняются после освобождения node mutex; ответ повторно
  применяется под mutex только после проверки актуального состояния узла.
- Начальное наблюдаемое состояние узла читается под тем же mutex, что и runtime
  loop.
- TCP RPC создаёт один monotonic absolute deadline до применения link fault и
  использует его для non-blocking connect, отправки frame, чтения response и
  отправки response.

Причины:

- предыдущий `std::timed_mutex` давал небезопасные process TSAN diagnostics в
  поддерживаемом сценарии и не был необходим после выноса исходящих RPC за
  пределы критической секции;
- один mutex делает ownership Raft state явным и устраняет гонки между callback,
  scheduler и наблюдением состояния;
- единый RPC budget не позволяет connect, link delay или отдельному frame этапу
  превысить timeout всей операции.

Ограничения:

- in-process `Client` вызывает `KvService` синхронно и не может прервать уже
  начатый вызов; его timeout ограничивает retry loop, но не отменяет произвольный
  пользовательский callback;
- это bounded учебная синхронизация, а не production connection pool или
  полноценный cancellable RPC runtime.

---

# ADR-040 — Service RPC выполняется вне runtime mutex

Дата: 2026-11-26

Статус: Принято для текущей учебной реализации.

Решение:

- `KvService`, подключённый к process runtime, получает указатель на общий
  `node_mutex`;
- чтение/изменение Raft state выполняется под этим mutex;
- формирование `AppendEntries` и применение ответа выполняются под mutex, но
  сам исходящий TCP RPC выполняется без mutex;
- read barrier, readiness probe и запись используют тот же двухфазный шаблон;
- `HttpClient` защищает общий leader hint и request-id counter отдельным mutex.

Причина:

Медленный или недоступный peer не должен блокировать scheduler, входящие RPC
callbacks и другие локальные операции узла на время сетевого timeout.

Ограничения:

- операции одного `KvService` остаются последовательно сериализованными;
- ответы RPC повторно проверяются по текущей роли и term через существующие
  `RaftNode` методы;
- это не полноценный asynchronous connection pool.

---

# ADR-041 — Dashboard status DTO и bounded diagnostic history

Дата: 2026-11-26

Статус: Принято для текущей учебной реализации.

Решение:

- dashboard backend разбирает `/status` в типизированный `NodeStatus` и
  сериализует только валидированные поля;
- `/ready` запрашивается только у выбранного узла-лидера, а не у каждого узла;
- frontend показывает replication lag как разницу между log index лидера и
  log index конкретного узла;
- `applied_entries_` ограничивается `kMaxAppliedHistoryEntries` как
  диагностическая история;
- `apply_results_` и `applied_request_results_` не ограничиваются до
  реализации compaction, поскольку их удаление может нарушить deduplication
  повторной committed-команды.

Причина:

Substring-проверки dashboard не обеспечивали проверку типов и могли ошибочно
принять некорректный payload. Проверка readiness каждого узла создавала лишние
RPC. Локальный `last_log_index - commit_index` не является replication lag.

Ограничения:

- parser рассчитан на текущий плоский `/status` DTO, а не на общий JSON parser;
- полная bounded memory policy для Raft log и deduplication требует compaction
  или InstallSnapshot и остаётся вне текущего учебного scope.
