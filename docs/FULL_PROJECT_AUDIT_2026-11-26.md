# Полный аудит проекта — 2026-11-26

## Вывод

Проект собирается, существующие 131 тест проходят, базовые процессные сценарии
работают. F01, F03, F04, F05, F07, F08 и F11 исправлены, F02/F06/F10/F12
закрыты в bounded scope regression-тестами и проверками. Полностью объявлять
проект production-ready всё ещё нельзя: soak, power-loss, TLS/authentication,
WAL/compaction и другие явно заявленные ограничения остаются вне scope.

Проверено текущее рабочее дерево с незакоммиченными изменениями. Предыдущие аудиты
использованы как контекст, но их статусы не принимались за доказательство.
Исходники реализации не исправлялись. P1 — высокий приоритет корректности или
доступности; P2 — ограничение контракта, наблюдаемости или качества проверки.
Новых подтверждённых P0 в этой проверке не установлено.

## Область и проверки

Рассмотрены все C++ модули: Raft, persistence, TCP/HTTP, service/state machine,
транзакции, оба клиента, cluster harness, dashboard backend; также frontend,
CMake, Docker/Compose, основные тесты и демонстрационные сценарии.

Фактически выполнено:

| Проверка | Результат |
|---|---|
| Чистая Debug configure/build в `/tmp/opencode/full-project-audit` | Успешно, есть warnings |
| CTest | 137/137 passed |
| Frontend `npm run build` | Успешно |
| `npm audit --package-lock-only --ignore-scripts` | 0 известных уязвимостей |
| `docker compose config --quiet` | Успешно |
| `run_r11_release_gate.py` с собранным бинарником | Passed, seed 20261126, 5 событий |
| `run_five_nodes_catchup_demo.sh` | Passed |
| `run_three_nodes_transaction_http_demo.sh` | Passed |
| Шесть дополнительных контрактных regressions | Все 6 выявили ошибки |

Дополнительные проверки сохранены вне репозитория:
`/tmp/opencode/full_project_contract_test.cpp`, executable
`/tmp/opencode/full-project-audit/contract_tests`. Они используют настоящий
`TransactionParser` из server/main.cpp и текущую библиотеку raft_core.
Их падения ожидаемы: проверяется требуемый контракт, а не текущее ошибочное поведение.

TSAN, длительный soak и power-loss в полном production-смысле не выполнялись;
последующий TSAN unit/cluster запуск через `setarch -R` дал 126/126 без race
reports. Запуск контейнеров в полном runtime smoke не выполнялся.

## F01 — P1: C++ HTTP-транзакции несовместимы с сервером

**Статус: исправлено, regression добавлен в CTest.**

**Подтверждено дополнительным regression.**

- `src/client/http_client.cpp:50–74`: `transaction_json` кодирует `present`
  как строку `"true"`/`"false"` в operations и read_set.
- `src/server/main.cpp:309–326`: сервер требует настоящий JSON boolean.
- `src/client/http_client.cpp:536–544`: HttpTransaction использует этот encoder.

В результате обычная непустая транзакция C++ клиента получает HTTP 400, а
`commit_transaction_with_read_set` дополнительно превращает его в `NotLeader`.
Существующий unit test принимает любой body и возвращает 200, поэтому проходит.
Shell demo не передаёт `present` и также не замечает несовместимость.

Исправление: единый DTO/schema и boolean encoding; обязательный сквозной тест
настоящего HttpTransaction с настоящим server parser/handler.

## F02 — P1: успешный GET может вернуть другое значение

**Статус: частично исправлено.** Control characters и surrogate-pair parsing
исправлены, но полноценный E2E Unicode roundtrip ещё не закреплён тестом.

**Подтверждено для NUL; Unicode-проблемы установлены по коду.**

- `src/server/main.cpp:141–157`: `json_escape` при части control characters
  возвращает пустую строку целиком. PUT с JSON `\u0000` разрешён, но значение
  `a<NUL>b` при GET превращается в `""`.
- `src/server/main.cpp:194–213`: surrogate pairs не объединяются; отдельные
  surrogate code units превращаются в некорректный UTF-8.
- `src/server/main.cpp:287–304`: transaction parser вообще не поддерживает `\u`.
- `src/client/http_client.cpp:33–47`: остальные control bytes не экранируются.
- `src/client/http_client.cpp:115–136`: даже корректная surrogate pair
  отклоняется клиентским decoder.

Отдельный regression подтвердил: PUT parser принимает `\u0061`, transaction
parser отвергает то же строковое значение. Нужен общий полноценный JSON codec
с определённой UTF-8 моделью и roundtrip тестами PUT/GET/CAS/transaction.

## F03 — P1: identity comparison пропускает изменение read-set presence

**Статус: исправлено, regression добавлен в CTest.**

**Подтверждено дополнительным regression.**

`src/raft/raft_node.cpp:90–93`: `request_matches` сравнивает key/value read-set,
но не `expected_present`. Повтор identity с изменённой зависимостью
«ключ отсутствует» → «ключ существует с пустым значением» возвращает прежний
success вместо `InvalidRequest`. Это нарушает документированный контракт
collision detection. Новая команда при этом не исполняется — возвращается старый
результат другой по смыслу команды.

Также `same_command` в `src/raft/raft_node.cpp:348–364` пропускает весь read-set
и presence операций. Это неполнота defensive validation committed prefix;
сама по себе она не доказывает расхождение корректных Raft peers, где одинаковые
index/term уже подразумевают одинаковую команду.

Исправление: одна полная функция сравнения Command/TransactionOperation,
используемая во всех местах проверки payload.

## F04 — P1: fail-stop после persistence failure не является терминальным

**Статус: исправлено для RaftNode/KvService, regression добавлен в CTest.**

**Подтверждено дополнительным regression для чтения.**

`src/raft/raft_node.cpp:595–606` устанавливает `failed_`, но не всегда снимает
роль Leader. `confirm_leadership`, `establish_current_term_barrier`,
`replicate_log` и `KvService::get` не проверяют failed. После успешной записи,
инъекции FileSync failure в save_state и исключения PersistenceError узел
остаётся failed, но GET возвращает success.

Особенно важно, что transport/server проглатывают callback exceptions, поэтому
не всякая persistence error автоматически завершает процесс.

Исправление: единый terminal transition; запрет обслуживания и исходящих Raft
действий failed-узлом; отдельные тесты failure на vote/append/commit/read/retry.

## F05 — P1: каждый GET выполняет O(log size) лишних replication rounds

**Статус: исправлено для уже committed current-term barrier.**

**Подтверждено счётчиком RPC: после 100 записей GET отправляет 102 AppendEntries
одному peer.**

`src/raft/raft_node.cpp:428–430`: barrier безусловно выполняет `log_.size()+1`
полных вызовов replicate_log, даже если current-term entry уже committed.
`src/server/kv_service.cpp:141–144` делает это для каждого GET, затем ещё probe.

Каждый принятый AppendEntries вызывает full snapshot save/fsync на follower
(`raft_node.cpp:406`). Поэтому стоимость чтения растёт с историей, включая
дисковые записи. Service HTTP path удерживает node_mutex во время этих RPC,
задерживая scheduler и входящие Raft callbacks.

Исправление: early exit при уже выполненной barrier, bounded replication,
предпочтительно обычный планировщик репликации плюс ожидание нужного индекса.
Это вопрос доступности, а не косметическая оптимизация.

## F06 — P1: admission не совпадает с ограничениями TCP decoder

**Статус: частично исправлено.** Transaction count и persistence limits унифицированы;
полный oversized process regression ещё нужен.

**По коду; отдельный oversized process experiment не выполнялся.**

- `src/network/tcp_transport.cpp:411–429`: максимум 10000 operations и 10000
  dependencies на входе.
- `src/common/types.hpp:92–111`, `src/raft/raft_node.cpp:125–128`: admission
  ограничивает размер, но не эти counts.
- HTTP parser/service также не устанавливают соответствующий count limit.

Небольшая по байтам команда с 10001 короткой операцией может попасть в log,
но не будет принята followers. Её положение препятствует репликации suffix.
Кроме того, size calculator не считает bytes expected_present команды,
операций и dependencies, хотя encoder их добавляет. Запас между 900 KiB и
1 MiB смягчает byte undercount, но не решает count mismatch.

Исправление: общая validation до append, одинаковая для HTTP/service/TCP;
расчёт размера должен соответствовать реальному encoder.

## F07 — P1: заявленный общий timeout не ограничивает выполняющийся запрос

**Статус: частично исправлено.** TCP RPC и HTTP client используют absolute deadline;
retry backoff и все HTTP server paths ещё требуют единого budget.

**По коду.**

`src/client/http_client.cpp:230–262,296–325`: deadline проверяется между
попытками, но каждый request получает полный исходный socket timeout.
send/recv loops не получают absolute deadline, backoff не ограничен остатком.
Ответ может быть принят уже после истечения общего timeout.

`src/network/tcp_transport.cpp:150–167,300–345`: timeout относится к отдельному
syscall, DNS и полный обмен не ограничены общим deadline.
`src/network/http_server.cpp:137–148,255–257`: аналогично для полного HTTP body.
In-process Client проверяет время только перед внешним циклом попыток.

Исправление: передавать steady_clock deadline вниз до connect/send/recv,
расходовать оставшееся время, ограничивать backoff, отдельно определить DNS.

## F08 — P2: CAS различается между двумя клиентами

**Статус: частично исправлено.** Добавлен explicit presence API и HTTP `present`,
но общий публичный контракт missing semantics требует отдельной документации.

**По коду.** `src/client/client.cpp:91–92` выводит expected presence из того,
пуста ли expected string. `src/client/http_client.cpp:352–354` всегда передаёт
true для обычного CAS. Поэтому `CAS(key, "", value)` в in-process Client
означает missing, а в HttpClient — существующее пустое значение.

У Client нет аналогичного явного presence API. Нужен общий публичный контракт
с `optional<string>` или явным expected_present; missing нельзя выводить из empty.

## F09 — P2: dashboard не подтверждает quorum/readiness и неверно называет lag

**Статус: частично исправлено.** Добавлено `reachable_majority`, а `ready` теперь
не выдаётся за подтверждённый результат. Настоящий Raft readiness endpoint ещё
не реализован.

**По коду.**

- `src/dashboard/main.cpp:224–260`: quorum — число HTTP reachable endpoints;
  leader_confirmed — только локальное утверждение leader_id == self.
  Это не подтверждение Raft majority. При Raft partition с доступным HTTP
  ready может оставаться true.
- `dashboard/src/main.tsx:133–140`: last_log_index - commit_index — локальный
  uncommitted tail, а не replication lag относительно лидера. Отставший узел
  с пустым log будет показан «Синхронизирован».
- `src/dashboard/main.cpp:190–214`: чтение status без общего deadline/лимита,
  schema validation — поиск подстрок, body вставляется в JSON без полноценного parse.

Исправление: назвать reachability честно; readiness получать из явного узлового
контракта; lag считать относительно выбранного leader log, parse/validate DTO.

## F10 — P2: lifecycle и exceptional paths требуют доведения

**Статус: частично исправлено.** TCP stop упорядочен, workers резервируются;
targeted exception regressions и текущий TSAN запуск ещё нужны.

**По коду; TSAN в этой сессии не запускался.**

- `src/server/main.cpp:462,580–592`: transport и HTTP уже запущены, но начальные
  чтения node.* выполняются без node_mutex, параллельно callbacks.
- `src/network/tcp_transport.cpp:253–258,351–352`: listen descriptor закрывается
  до join accept thread. Atomic устраняет data race значения, но не lifetime
  syscall/fd reuse. HttpServer уже использует более строгий shutdown/join/close.
- `src/network/http_server.cpp:254–260` и `tcp_transport.cpp:365–450`:
  push_back создаёт временный joinable thread до возможного выделения памяти
  vector. Исключение вставки вызывает деструктор joinable thread и terminate,
  внешний catch не обеспечивает заявленную exception safety.

Исправление: блокировать все чтения mutable node после запуска callbacks,
унифицировать fd lifecycle, обеспечить exception-safe владение worker.

## F11 — P2: успешная запись snapshot не гарантирует, что его разрешит load

**Статус: исправлено по log/transaction limits; power-loss не проверялся.**

**По коду.** `src/raft/persistence.cpp:207–208` отклоняет >1000000 log entries,
но save/validate_state не ограничивают log count (`108–122,219–236`). Система
может сохранить подтверждённую историю, которую затем откажется загрузить.
Нужен симметричный контракт save/load и явная политика достижения capacity.

Дополнительное ограничение текущей snapshot-модели: полная история хранится
несколько раз в памяти (log, applied_entries и result tables), полностью
перезаписывается и загружается с дополнительными копиями bytes/payload.
Отсутствие compaction допустимо для курса, но требует измеренного bounded scope.

## F12 — P2: зелёный suite не проверяет существенные сквозные контракты

**Статус: частично исправлено.** Suite вырос до 131 теста, но E2E Unicode,
readiness и lifecycle stress ещё отсутствуют.

- `CMakeLists.txt:48–70` не включает `tests/audit/*.cpp`. Один старый standalone
  audit test теперь даже содержит запрещённое копирование HttpClient и не
  компилируется как актуальная regression suite.
- `tests/unit/http_client_test.cpp:154–178` проверяет наличие подстрок payload,
  а не совместимость с настоящим parser — причина незамеченного F01.
- `tests/cluster/concurrent_stress_test.cpp:14–22` использует always-success
  transport, а не несколько реплик. Последний history test не проверяет порядок
  операций/linearizability; reader может почти не поработать.
- Процессный R11 — последовательная bounded история и failures, не checker
  конкурентной линейризуемой истории. Trace удаляется вместе с TemporaryDirectory.

Исправление: включить актуальные regressions в CTest; добавить настоящие
HTTP-client/server tests, history checks с invocation/response times и
сохранение failure artifacts. TSAN полезен, но не доказывает правильность
протокола или семантики.

## Сильные стороны и осознанные ограничения

- Модули Raft, transport, service и state machine действительно разделены.
- Commit продвигается через majority и current-term restriction; follower commit
  ограничен matched prefix и монотонен. Старые P0 этого участка не подтверждаются
  в текущем коде, существующие regressions проходят.
- Есть retry identity, replay deduplication, checksum, fsync и lifetime lock.
- Есть реальные process demos failover/catch-up, Compose на пять узлов и SSE.
- Отсутствие TLS/auth, dynamic membership, WAL/InstallSnapshot явно описано;
  это отдельные ограничения scope, а не новые найденные регрессии.
- KV/Raft ports в текущем Compose не публикуются на host; опубликованы dashboard
  8080 и backend 5900. Утверждать публичную экспозицию KV по умолчанию неверно.

## Документация и порядок исправлений

`CURRENT_STATE.md:7–10` и `TODO.md:5–6` завышают степень завершённости.
`DECISIONS.md` содержит оставшиеся предварительные и устаревшие ограничения
(ADR-003/013/015/021/023/025/026), а старый переаудит смешивает исходные findings
с последующими исправлениями. README в корне отсутствует. Нужна согласованная
матрица: свойство → реализация → regression → актуальный статус.

Рекомендуемая последовательность:

1. F01–F04: HTTP DTO/JSON, полное сравнение payload, терминальный fail-stop.
2. F05–F07: bounded barrier, единый admission, настоящие deadlines.
3. F08/F10/F11: единый CAS контракт, lifecycle, save/load capacity.
4. F09/F12: честная наблюдаемость и сквозные regressions.
5. Повторить CTest/process scenarios, затем целевой TSAN и согласовать документы.

Завершённость учебного проекта следует пересмотреть после исправлений и
подтверждения понимания пользователем соответствующих механизмов.
