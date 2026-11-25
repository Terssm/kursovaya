# CURRENT_STATE.md

Последнее обновление: 2026-11-25

---

# 1. Статус проекта

Статус: учебное Raft KV-хранилище с внешним HTTP API, dashboard backend/frontend
и runtime отдельных узлов реализовано и покрыто тестами; production-grade
deployment пока не реализован.

## Реализовано

- C++20, CMake, GoogleTest и CTest.
- Состояния `Follower`, `Candidate`, `Leader`, term transitions и election timer.
- `RequestVote`, подсчёт majority и автоматический deterministic scheduler через
  `RaftCluster::tick()`.
- `RaftCluster` использует случайные election timeout в общем диапазоне
  150-300 ms; cluster-тесты ищут любого избранного лидера, а не фиксированный ID.
- POSIX TCP transport с timeout, connection handling и бинарным framing.
- Heartbeat и `AppendEntries` с entries через TCP.
- In-memory Raft log, `prev_log_index`, `prev_log_term`, conflict resolution.
- `commitIndex`, `nextIndex`, `matchIndex`, majority commit и `lastApplied`.
- `StateMachine` и `KeyValueStateMachine` для `Put`, `Delete`, `CompareAndSet`.
- Синхронный `KvService` для leader-only `PUT`, `GET`, `DELETE`, CAS и transactions.
- ReadIndex-подобный linearizable `GET`: leader подтверждает актуальность через
  majority heartbeat.
- CAS как отдельная committed Raft command.
- Оптимистические multi-key transactions с atomic commit и conflict detection.
- In-process `Client` с node list, leader hint, bounded retry, timeout и backoff.
- Бинарный `RaftPersistence`: term, votedFor, commitIndex и log; atomic temporary
  file save, load, corrupted-data validation и replay committed entries.
- Исполняемый `raft_node`: CLI с `node_id`, bind endpoint, peer endpoints и
  persistence path; scheduler election/heartbeat/replication; graceful shutdown
  по `SIGINT`/`SIGTERM`.
- Скрипт `scripts/run_three_nodes.sh` запускает три отдельных процесса на
  loopback-портах `5001-5003`, ждёт election и печатает переходы ролей.
- Скрипт `scripts/run_five_nodes_failure_demo.sh` запускает пять процессов,
  проверяет leader failure, потерю quorum и восстановление процессов.
- Скрипт `scripts/run_five_nodes_catchup_demo.sh` останавливает follower до
  новых записей, затем проверяет rejoin и catch-up log/commit/apply после
  перезапуска.
- TCP transport теперь закрывает временные sockets через RAII и безопасно
  откатывает состояние при ошибке `start()`.
- Persistence отклоняет snapshots с непоследовательными log indexes,
  недопустимым `commitIndex` и log term выше `currentTerm`.
- Transaction `READ` сохраняет первое прочитанное значение для последующей
  optimistic conflict detection.
- Опциональный внешний `HttpServer`: `/health`, `/status`, `GET/PUT/DELETE
  /kv/<key>` и `POST /kv/<key>/cas`; runtime включает его через
  `--http-bind host:port`.
- HTTP server обслуживает client connections в отдельных потоках и поддерживает
  потоковые SSE-ответы без блокировки обычных endpoints.
- Внешний `HttpClient` умеет HTTP PUT/GET/DELETE/CAS, список узлов, leader hint,
  ограниченные retry и backoff.
- Stateless HTTP transaction commit принимает полный read-set/write-set через
  `POST /transactions/commit`.
- `dashboard_backend` агрегирует `/status` узлов и отдаёт `/api/cluster` с
  leader ID, node health и полными node status payloads.
- `dashboard_backend` отдаёт `/api/metrics` с request/error counters и latency,
  а `/api/events` передаёт SSE snapshot events с cluster state и metrics.
- React + TypeScript dashboard использует `EventSource`, показывает cluster
  state, node telemetry, replication progress и metrics; при разрыве SSE
  браузер выполняет автоматическое переподключение.
- Добавлены multi-stage `Dockerfile` для C++ runtime и `dashboard/Dockerfile`
  для React frontend.
- Добавлен `docker-compose.yml` для пяти Raft-узлов, dashboard backend и
  frontend; snapshots хранятся в отдельных Docker volumes.
- Raft transport и dashboard backend умеют разрешать DNS-имена Compose-сервисов.

## Тесты

- CTest обнаруживает и успешно запускает 78 unit- и cluster-тестов.
- CTest обнаруживает и успешно запускает 84 unit- и cluster-теста.
- Проверены election, heartbeat, log replication, commit, KV apply, CAS,
  transactions, client discovery/retry и persistence/restart.
- Runtime smoke-тест запускает отдельный процесс на loopback, проверяет bind и
  создание snapshot при остановке.
- Процессный 3-node smoke-тест проверяет реальный TCP election: в проверенном
  запуске узел 3 стал лидером в term 2.
- Процессный 5-node сценарий проверяет замену остановленного лидера, отсутствие
  нового завершённого election без quorum и обнаружение лидера после recovery.
- Процессный catch-up сценарий проверяет восстановление отставшего узла до
  `log=3`, `commit=3`, `applied=3` после его rejoin.
- 3-node HTTP smoke-тест проверяет health, status, leader-only PUT, GET и DELETE
  через реальные TCP HTTP-запросы, CAS, rejection записи на follower и HTTP
  leader failover с сохранением значения.
- HTTP client unit-тесты проверяют retry после недоступного узла, leader hint и
  non-retryable CAS conflict.
- HTTP transaction smoke-тест проверяет stateless commit и последующее чтение
  через KV API.
- Финальный аудит после stateless transaction changes: 78 CTest-тестов и все
  3/5-node runtime smoke-сценарии проходят.
- Dashboard backend smoke-тест проверяет запуск отдельного процесса backend и
  агрегацию состояния трёх runtime-узлов.
- Dashboard smoke-тест проверяет `/api/metrics` и получение SSE `snapshot`
  event через `/api/events`.
- Compose smoke-тест проверяет сборку образов, запуск пяти узлов, healthcheck
  узлов, dashboard backend, frontend и `/api/cluster`.
- Docker Engine используется через context `default`; Compose окружение успешно
  запускалось после переключения с недоступного `desktop-linux` context.
- `git diff --check` проходит.
- Тестовый `TcpTransport` fault-injection слой моделирует задержку и блокировку
  исходящих links; проверены partition с сохранением majority, minority без
  quorum, восстановление links и delayed heartbeat.
- `KvService` сериализует конкурентные операции одного узла через mutex;
  проверены конкурентные PUT и CAS, при котором ровно один клиент выигрывает.
- HTTP `/status` теперь содержит `leader_id`, а service errors с известным
  лидером возвращают `X-Raft-Leader`; `HttpClient` обновляет leader hint из
  этого заголовка.
- Добавлен `scripts/run_docker_client_demo.sh`: автоматические PUT/GET/CAS,
  серия из 20 PUT, измерение latency/throughput и проверка failover.
- Добавлен regression-тест reconciliation конфликтующего persisted log suffix.
- Реализованы `client_id`/`request_id` для write-команд: HTTP client отправляет
  их заголовками, Raft log и persistence сохраняют их, а committed state machine
  deduplicates повторную `PUT`, CAS или transaction commit и возвращает исходный
  результат.
- Добавлены длительные in-process concurrent stress-тесты: 1200 параллельных
  PUT/GET и 400 параллельных CAS с повтором каждого request identity.
- Добавлен и проверен `scripts/run_docker_stress_demo.sh`: 8 параллельных
  workers выполнили 200 HTTP PUT через отдельный Docker runtime leader;
  проверенный запуск показал 51 ops/s и успешную проверку всех значений.
- Добавлен и проверен `scripts/run_docker_partition_demo.sh`: два Docker-узла
  отключаются от Compose network, majority продолжает запись, minority не
  получает quorum, затем узлы reconnect-ятся с service alias и догоняют log.
- Добавлены `docker-compose.delay.yml` и `scripts/run_docker_delay_demo.sh`;
  все пять runtime-узлов получают 25 ms delay на исходящие Raft RPC, после чего
  проверяются election, delayed PUT и GET.
- Добавлен CMake option `RAFTKV_ENABLE_TSAN`. Сборка TSAN запускается, но в
  текущем окружении runtime завершается с `unexpected memory mapping` во время
  GoogleTest discovery; это ограничение среды, а не найденная race в коде.

## Ограничения

- HTTP API, внешний `HttpClient` и transaction endpoints первого подэтапа
  реализованы; полноценный HTTP leader redirect пока не добавлен.
- Transaction operation list хранится на клиенте до commit и может быть повторно
  отправлена новому лидеру; Request ID защищает уже применённый commit от
  повторного изменения state machine.
- Если retry приходит пока исходная entry ещё uncommitted, может временно
  появиться вторая log entry с тем же identity; это исправлено: `KvService`
  повторно использует существующую entry и возвращает её pending/committed
  результат.
- Cluster harness и process demos проверены на 3- и 5-узловых сценариях.
- Catch-up проверен для последовательности committed `Put` entries; reconciliation
  конфликтующих persisted suffixes теперь проверен unit-тестом; полноценный
  внешний client workflow остаётся учебным Docker demo.
- 5-node demo пока не проверяет клиентские `PUT`/`GET` через HTTP; 3-node HTTP
  failover и CAS проверены отдельно.
- Persistence является учебным snapshot, а не WAL: fsync policy и compaction
  отсутствуют.
- In-process `ClientOptions::timeout` ограничивает время между попытками, но не
  может прервать уже выполняющийся синхронный `KvService`/TCP-вызов.
 - Concurrent client stress tests, network partition tests и performance tests
  частично закрыты: базовые concurrent PUT/CAS и deterministic partition/delay
  тесты добавлены; in-process stress-тесты закрыты, а process-level client
  stress и network-partition тесты для отдельных runtime-процессов частично
  закрыты Docker-сценариями; TSAN-конфигурация добавлена, но её запуск
  ограничен ошибкой runtime в текущей среде.
- Dashboard backend и React + TypeScript frontend реализованы.
- Frontend показывает cluster health, leader, term, commit index, node roles,
  log replication progress, connection state и request/error metrics.
- Frontend получает cluster state и metrics через SSE snapshot events каждые
  2 секунды; SSE reconnect выполняется браузером автоматически.
- Compose-конфигурация и `scripts/run_docker_compose_demo.sh` добавлены.
- Полный Compose smoke-тест выполнен после переключения Docker CLI на context
  `default`: образы собраны, пять узлов прошли healthcheck, dashboard backend и
  frontend запустились, `/api/cluster` ответил успешно.
- Пользовательские подписи dashboard переведены на русский язык; технические
  поля Raft и API-идентификаторы сохранены без изменений.
- Вручную проверен Compose-сценарий: лидер `node5` принял `PUT`, запись получила
  commit и была применена на followers; после остановки лидера `node4` был избран
  новым лидером.

---

# 2. Следующая сессия

1. Оформить README, теоретическую и проектную части курсовой.

---

# 3. Архитектурные границы

```text
Client / HTTP API
        ↓
KvService / Transaction
        ↓
RaftNode + Raft log + Commit
        ↓
StateMachine
        ↓
KV Storage
```

Внутренний TCP transport используется для Raft RPC и не содержит бизнес-логики
KV или dashboard.
