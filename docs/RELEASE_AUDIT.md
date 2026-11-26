# Предрелизный аудит — 2026-11-25

## Вердикт

**NO-GO для production.** Нарушения корректности присутствуют в базовом Raft,
чтениях и клиентской deduplication. Это не только отсутствие production-функций:
воспроизведены расхождение state machine и успешный ответ на невыполненную запись.
Завершённость Commit, Linearizable Reads и safe retry необходимо пересмотреть.

Проверены исходники всех C++ модулей, frontend, сборка, конфигурация deployment,
тесты и основные failure/stress/client scripts. Исправления алгоритмов не
вносились. Существующие пользовательские изменения документации сохранены.

Обозначения: P0 — блокирующее нарушение данных/согласованности; P1 — серьёзная
ошибка корректности/доступности; P2 — существенная проблема наблюдаемости или
проверок. «Воспроизведено» означает выполненный эксперимент; «по коду» — вывод
из реализации, без отдельного fault-injection эксперимента.

## Результаты выполненных проверок

- Текущая сборка: успешна; CTest **94/94 passed**.
- Чистая Release-сборка в `/tmp/opencode/raft-release-audit`: успешна;
  CTest **94/94 passed**. Есть warnings о неполных aggregate initializers.
- `npm run build` в `dashboard/`: успешно.
- `docker compose config --quiet`: успешно. Docker runtime-сценарии в этом
  аудите не запускались.
- `scripts/run_three_nodes_http_demo.sh`: успешно.
- `scripts/run_five_nodes_catchup_demo.sh`: успешно.
- Семь дополнительных C++ regressions: **7/7 failed** на проверяемых свойствах.
- Отдельный трёхпроцессный HTTP эксперимент подтвердил collision identities,
  порчу JSON, применение части malformed transaction и зависание TCP shutdown.
- TSAN executable повторно завершается с `unexpected memory mapping`;
  динамическая проверка гонок в этой среде недоступна.

## A01 — P0: heartbeat применяет конфликтующий suffix

**Воспроизведено.** `src/raft/raft_node.cpp:151-158,175-181,254-298`.

Heartbeat/read probe отправляется с `prev_log_index=0`, без entries, но с
актуальным `leader_commit`. Follower вычисляет commit через собственный
`last_log_index()`, а не границу совпавшего с лидером префикса.

Сценарий: follower хранит uncommitted `key=wrong` в index 1, term 1; новый
лидер имеет committed `key=correct` в index 1, term 2. Heartbeat term 2
применяет `wrong`. Следующая репликация исправляет log, но не KV: commitIndex
и lastApplied уже равны 1. В эксперименте **log исправлен, KV остаётся wrong**.

Нужно ограничить follower commit индексом последней подтверждённой этим
AppendEntries записи, унифицировать heartbeat с безопасной репликацией и
проверять запрет изменения committed prefix. Тестировать reconciliation
не только по индексам, но и по состоянию KV на каждом узле.

## A02 — P0: новый лидер успешно возвращает stale read

**Воспроизведено.** `src/raft/raft_node.cpp:172-195,317-328,394-407`;
`src/server/kv_service.cpp:100-108`.

Лидер L1 реплицирует запись на L2, получает majority, применяет и подтверждает
PUT клиенту. L1 падает до передачи нового commitIndex. L2 избирается с записью
в log, но commitIndex=0. После majority probe его GET возвращает success и
отсутствующий ключ. Простое подтверждение лидерства не узнаёт commit старого term.

Нужен commit записи текущего term перед разрешением read (обычно leader no-op),
корректная read barrier и ожидание apply соответствующего committed prefix.
ADR-011 требует пересмотра после согласования исправления.

## A03 — P0: независимые HttpClient теряют записи из-за одинаковых identity

**Воспроизведено на реальном HTTP.** `src/client/http_client.cpp:100-105,165-166`;
`src/server/kv_service.cpp:13-20`.

Счётчик client ID локален процессу: первый клиент каждого процесса получает
`http-client-1`, первая операция — request `1`. Два независимых процесса
выполнили PUT разных ключей; **оба получили success, второй ключ вернул 404**.
Перезапуск клиентского приложения вызывает тот же эффект. Копирование клиента
также копирует identity/counter, если оставить неявные copy operations.

Нужен уникальный идентификатор клиентской сессии между процессами/рестартами,
определённая copy/move semantics и обработка повторной identity с другим payload.

## A04 — P1: pending retry предыдущего term не может завершиться без новой записи

**Воспроизведено.** `src/server/kv_service.cpp:16-20,59-63,84-88`;
`src/raft/raft_node.cpp:317-328,394-407`.

Новый лидер переиспользует pending entry прошлого term. Majority replication
не продвигает commit, поскольку advance_commit_index корректно требует entry
текущего term. Но no-op при election не добавляется. Воспроизведены повторные
retry с исправным peer: commit остаётся 0. Нужен механизм current-term barrier;
нельзя обходить Raft safety снятием проверки term.

## A05 — P1: Raft RPC можно навсегда заблокировать одним неполным frame

**Воспроизведено.** `src/network/tcp_transport.cpp:237-242,313-365`.

Accept-loop последовательно вызывает blocking recv без timeout на accepted
socket. Соединение, передавшее один байт заголовка, блокирует все входящие RPC.
`stop()` закрывает только listen socket и ждёт accept thread, который находится
в recv другого fd. В эксперименте SIGTERM не завершил процесс за 2 секунды;
закрытие клиентского socket освобождает зависание.

Нужны deadline на полный frame, управление активными sockets и shutdown всех
подключений. Проверять молчащее соединение, partial header/body и остановку.

## A06 — P1: catch-up имеет непреодолимый лимит RPC

**Воспроизведено для 10001 entries.** `src/raft/raft_node.cpp:198-225`;
`src/network/tcp_transport.cpp:321,336-338`.

Лидер отправляет весь suffix одним сообщением. Сервер отклоняет >10000 entries
или payload >1 MiB. После TransportError лидер повторяет тот же oversized batch.
Отставший узел не восстановится, пока не изменится сама реализация. Даже один
HTTP value до 16 MiB превышает допустимый Raft frame.

Нужны batching по количеству и байтам, единые ограничения HTTP/RPC/persistence,
валидация слишком большой команды до append.

## A07 — P1: persistence не гарантирует durable term/vote/log

**По коду.** `src/raft/persistence.cpp:131-152`;
`src/raft/raft_node.cpp:107-109,245-248,289-293`.

`ofstream::flush()` и rename не заменяют fsync файла и родительского каталога.
После power loss возможно исчезновение уже подтверждённых term/vote/entries;
это затрагивает предпосылку Raft о stable storage и Election Safety.
Snapshot вместо WAL сам по себе не является ошибкой — проблема в durability.

Дополнительно: нет checksum payload, single-writer lock на data path, политики
fail-stop при ошибке сохранения. RPC callback exceptions проглатываются transport,
а HTTP handler exceptions — HTTP server; изменённое in-memory состояние может
остаться после неуспешного persist. Нужны storage fault-injection и crash tests.
Power-loss и disk-full в данном аудите не моделировались.

## A08 — P1: JSON и маршрутизация искажают пользовательские данные

**Воспроизведено для JSON.** `src/server/main.cpp:140-159,315-350`;
`src/client/http_client.cpp:30-36,66-73,175-177`.

Парсер ищет ближайшую кавычку и не декодирует escapes. PUT значения `a"b`
успешен, но сохраняет обрезанную строку; backslash/newline также не проходят
roundtrip. Escape-функции не обрабатывают все JSON control characters.

По коду: suffix `/cas` отрезается для GET/PUT/DELETE, поэтому ключ `x/cas`
алиасит `x`; клиент не percent-encode-ит ключи. Требуется полноценный JSON
parser/serializer и однозначная маршрутизация с кодированием ключей.

## A09 — P1: malformed transaction успешно применяет только распознанную часть

**Воспроизведено на HTTP.** `src/server/main.cpp:162-183`.

Тело с одним валидным object и `,BROKEN]` получает 200 и создаёт ключ из первого
object. Парсер не проверяет всю JSON-грамматику, неизвестный type превращает
в Put, отсутствующий value — в пустую строку. `]`/`}` внутри строк также ломают
разбор. Нужна валидация всего DTO до создания Raft entry и запрет побочных
эффектов при любом malformed payload.

## A10 — P1: полный transaction read-set не участвует в commit

**Воспроизведено.** `src/server/transaction.cpp:7-15,29,46-50`;
`src/client/http_client.cpp:261-299`; `src/storage/state_machine.cpp:19-28`.

expected_values хранит прочитанные значения, но в команду попадают только
write/delete operations. Если transaction прочитала guard, изменила другой
ключ, а guard изменился до commit — commit всё равно успешен. Это противоречит
утверждению о передаче полного read-set и общей проверке read-dependencies.
Snapshot isolation не заявлена, но фактическую модель всё равно нужно уточнить:
сейчас проверяется только write-set по значениям, read-your-writes тоже нет.

HttpTransaction::read, в отличие от Transaction::read, не запоминает ошибку:
после неудачного явного READ можно успешно commit-нуть остальные операции.
Отсутствующий ключ и ключ с пустой строкой неразличимы при validation/CAS;
это требует явного решения в модели, а не неявного value_or("").

## A11 — P1: неполная проверка входящего AppendEntries

**Воспроизведено.** `src/raft/raft_node.cpp:268-287`.

После первого отсутствующего/conflicting entry цикл проверки прерывается,
оставшийся suffix добавляется без проверки contiguous indexes. Batch с index
1 и 100 принят успешно. Возможны некорректные обращения по индексу в дальнейшем.
Нужна полная валидация batch до изменения журнала, enum/term checks на decode,
проверка committed prefix. Штатный regression проверяет только корректный batch.

## A12 — P1: valid leader contact не всегда останавливает election

**Воспроизведён same-term step-down; остальное по коду.**
`src/raft/raft_node.cpp:259-266,295-297`.

Candidate получает AppendEntries своего term с несовпавшим prevLog и остаётся
Candidate. Follower с уже известным term не сбрасывает election timer при
таком контакте лидера. Это противоречит обработке valid current-term contact
и может создавать election churn во время восстановления длинного suffix.
Роль/таймер должны обрабатываться отдельно от успешности log consistency check.

## A13 — P1: HTTP server исчерпывает ресурсы, shutdown имеет окно гонки

**По коду.** `src/network/http_server.cpp:106-122,179-218`.

Каждое соединение создаёт thread без лимита; завершённые threads остаются
joinable в client_threads_ до stop. Нет timeout accepted sockets. Даже
последовательные запросы накапливают thread resources; молчащие клиенты
удерживают живые threads.

После accept-thread join stop shutdown-ит только уже зарегистрированные fd.
Созданный client thread может ещё не добавить свой fd в client_fds_ и начать
recv после этой фазы — stop ждёт его бесконечно. При невозможности создать
std::thread исключение выходит из accept thread и вызывает terminate.

## A14 — P1: runtime starvation и гонки в harness/lifecycle

**По коду; TSAN заблокирован средой.**
`src/server/main.cpp:258-271,280-284,368-404`;
`src/cluster/raft_cluster.cpp:27-35,53-64`;
`src/network/tcp_transport.cpp:237-242,313-315`;
`src/network/http_server.cpp:179-200`.

Runtime держит node_mutex во время последовательных RPC ко всем peers.
Входящие RPC при ожидании >10 ms отклоняются с term=0, даже если несут более
высокий term. Недоступные peers задерживают весь цикл, health/status и apply.
elapsed на scheduler всегда 10 ms и не включает время RPC/disk/lock ожиданий:
150-300 ms election timeout не соответствует wall-clock.

RaftCluster вызывает RaftNode из accept thread без общей синхронизации с tick
и наблюдением node. Mutex KvService защищает только один service instance,
не scheduler/RPC другого слоя. listen_fd_ обоих серверов записывается в stop
параллельно чтению accept-loop. Это кандидаты на реальные data races по правилам
C++, их нельзя считать устранёнными только наличием mutex в KvService.

## A15 — P1: retry и HTTP response validation неполны

**По коду.** `src/client/client.cpp:31-82`;
`src/client/http_client.cpp:116-156,169-256`.

In-process Client повторяет write без RequestIdentity. CAS после unknown result
может примениться, а retry вернёт Conflict вместо исходного success.
HttpClient не проверяет полноту Content-Length, завершение recv с ошибкой и
схему body: частичный ответ с HTTP 200 может считаться success, GET — успешным
отсутствующим значением. WriteResult.index не извлекается из успешного ответа.

Общий deadline операции отсутствует у HttpClient: timeout используется для
отдельных socket calls, число запросов равно rounds × nodes; backoff применён
не ко всем операциям. DNS HttpClient не поддерживает, в отличие от Raft transport.

## A16 — P2: dashboard сообщает неподтверждённые гарантии

**По коду.** `src/dashboard/main.cpp:190-221,247-253,281-285`;
`dashboard/src/main.tsx:96-99,126-136`.

Backend считает healthy любой ответ с HTTP separator, не проверяя HTTP status
или валидность JSON. Leader — первый узел с локальной ролью Leader, без quorum
или выбора по term. UI пишет «Подтверждён большинством», хотя такой проверки нет.
Изолированный старый лидер может быть показан текущим.

`last_log_index - commit_index` — локальный uncommitted suffix, не replication
lag относительно лидера: полностью пустой отставший follower помечен
«Синхронизирован». SSE создаёт отдельный polling всех узлов на каждую вкладку;
счётчик request/latency SSE обновляется только при закрытии stream, измеряя
длительность сессии вместо latency snapshot.

## A17 — P1/P2: тесты и roadmap переоценивают проверенные свойства

- `tests/cluster/concurrent_stress_test.cpp:33-76`: PUT и GET выполняются двумя
  раздельными фазами на одном KvService и фиктивном successful transport.
  Это не concurrent reads/writes и не длительный распределённый stress.
- CAS stress использует разные ключи; отдельный one-winner unit test полезен,
  но не заменяет history validation при failover.
- `tests/unit/raft_node_test.cpp:190-224`: тест с названием PersistedSuffix
  не использует persistence и не включает heartbeat перед reconciliation.
- `tests/unit/transaction_test.cpp:139-155`: LeaderFailure-тест — failed mock
  GET при подготовке write, реальной смены лидера во время commit нет.
- `tests/cluster/leader_election_test.cpp:259-280`: majority partition
  проверяется одним tick 50 ms до выборов minority; этого мало для устойчивости.
- `scripts/run_five_nodes_failure_demo.sh:129-137` сравнивает term, не проверяя
  отказ writes/reads при потере quorum.
- `scripts/run_docker_partition_demo.sh:128-130` и catch-up demo сравнивают
  индексы, не равенство KV/содержимого log; A01 такая проверка пропускает.
- Request ID failover demo повторяет PUT того же значения: даже повторное apply
  неотличимо по результату. Не проверяет исходный index и неизвестный CAS result.
- `scripts/run_docker_stress_demo.sh:46-47`: wait без PID не передаёт failures
  каждого worker; проверка value ищет substring, присутствующий и в имени key.
  Latency/throughput включают docker exec/wget и не равны чистой latency сервера.
- Docker demos используют тот же Compose project и `down --volumes`: запуск
  поверх существующего кластера может удалить его данные. Нужен отдельный project.
- CTest не включает process smoke scripts; CI-конфигурация в `.github/` отсутствует.
- Release configuration уже используется Dockerfile и успешно собрана в аудите,
  хотя TODO оставляет её незавершённой. Ранние разделы TODO также содержат устаревшие
  задания transport, API и concurrent CAS. Clean build здесь не означает проверку
  на чистой машине.

## Последовательность исправления

1. A01 и инварианты commit/log/apply; регрессии с конфликтующим suffix + heartbeat.
2. A02/A04: current-term barrier, безопасное чтение и pending retry после election.
3. A03/A15: уникальные client identities и семантика unknown write result.
4. A05/A06/A11/A12/A14: transport, batching, election и ownership/synchronization.
5. A07: durable save и fail-stop на ошибке storage; crash/disk-fault tests.
6. A08–A10/A13: корректные DTO/JSON, модель транзакций и ограниченный HTTP lifecycle.
7. A16/A17: правдивый monitoring, history-based tests и синхронизация roadmap.

Новые архитектурные решения пока не приняты. При исправлениях нужно согласовать
и дополнить ADR-011, ADR-012, ADR-014, ADR-023 и ADR-035 с сохранением истории.

## Как повторить regressions

Из корня проекта (в системе с g++ и GoogleTest):

```bash
cmake --build build --parallel 2
g++ -std=c++20 -g -I src tests/audit/release_audit_test.cpp build/libraft_core.a -lgtest -lpthread -o /tmp/opencode/release_audit_test
/tmp/opencode/release_audit_test
python3 tests/audit/runtime_audit.py
```

`/tmp/opencode` должен существовать. C++ regressions намеренно не включены в
штатный CTest: они фиксируют требуемое поведение и сейчас завершаются с ошибкой.
При исправлении каждого дефекта следует перенести соответствующий regression
в штатный suite. Runtime script — диагностический эксперимент: печатает ответы
и наблюдаемое зависание, не является passing acceptance test. Он запускает
три временных узла на свободных loopback-портах и завершает их в finally.
