# Повторный аудит безопасности и критических ошибок — 2026-11-26

## Вердикт и границы

**NO-GO: есть незакрытые ошибки целостности данных и доступности.**
Проверено текущее незакоммиченное рабочее дерево, а не только HEAD. Старые
отметки `verified` не подтверждают перечисленные ниже свойства.
Исходники не исправлялись. Findings ниже получены статическим анализом;
отдельные воспроизведения дефектов и нагрузочные атаки не выполнялись.

Проверены Raft, persistence, TCP/HTTP, сервис, оба клиента, транзакции,
dashboard backend и относящиеся к ним тесты/конфигурация. Это не формальное
доказательство безопасности и не полный аудит ОС, контейнерных образов и frontend.

## Фактически выполненные проверки

- `cmake -S . -B /tmp/opencode/current-security-review -DCMAKE_BUILD_TYPE=Debug`
- `cmake --build /tmp/opencode/current-security-review --parallel 2`: успешно,
  есть compiler warnings, преимущественно aggregate initializers.
- `ctest --test-dir /tmp/opencode/current-security-review --output-on-failure`:
  **120/120 passed**, около 0,90 s.
- `npm audit --package-lock-only --ignore-scripts --json` в `dashboard/`:
  **0 известных уязвимостей**, 75 dependencies по metadata npm.

Новые sanitizer, power-loss, Docker и process failure проверки не запускались.
Зелёный существующий suite не покрывает все перечисленные контракты.

## S01 — P0: follower может уменьшить commitIndex

Обновление: исправлено в текущем рабочем дереве. Regressions
`RaftNode.ShortAppendEntriesNeverRollBackCommittedPrefix` и
`RaftPersistence.ShortHeartbeatPreservesCommitAndReplayAfterRestart` до
исправления падали (2/2), подтверждая откат commit и потерю replay KV после
restart. После исправления полный CTest 122/122 passed. Проверка выполнялась
в `/tmp/opencode/current-security-review`. Статус: код проверен; учебный этап
ожидает подтверждения понимания пользователем.

Место: `src/raft/raft_node.cpp:383–386`.

Условие проверяется по `leader_commit > commit_index_`, но присваивается
`min(leader_commit, matched_index)`, который может быть меньше текущего
`commit_index_`. Короткий/задержанный AppendEntries или heartbeat с нулевым
matching prefix при более новом leader_commit нарушает монотонность commit.
`last_applied_` не откатывается: возможно `lastApplied > commitIndex`.
В дальнейшем защита committed prefix использует уже уменьшенный commitIndex;
snapshot/replay также расходится с ранее применённым состоянием.

Исправление: вычислять candidate commit и продвигать индекс только вперёд;
сохранить защиту неизменности committed prefix. Проверить reorder/short-prefix
RPC и restart с инвариантом `lastApplied <= commitIndex <= lastLogIndex`.

## S02 — P1: принятая запись может навсегда блокировать репликацию suffix

Обновление: исправлено admission-проверкой команды до append и ограничением
batch по byte size плюс entry count. Targeted oversized/big-log tests и полный
CTest 123/123 проходят. Process/load проверка не выполнена.

Места: `src/network/http_server.cpp:93,130`,
`src/network/tcp_transport.cpp:58–59,353,370`,
`src/raft/raft_node.cpp:243–248,517–521`,
`src/server/kv_service.cpp:35–38,121–126`.

HTTP допускает body до 16 MiB, RPC — frame до 1 MiB. До append нет проверки
wire-size команды. Batch ограничивается только 256 entries, но не байтами.
Непередаваемая команда остаётся в log; повтор отправляет её снова.
Даже небольшие по отдельности записи могут образовать oversized batch при catch-up.
Поэтому восстановление follower и последующие commits могут остановиться.

Исправление: единые admission limits до append и batching по encoded byte size,
включая transaction/read-set/identity overhead. Проверить большие одиночные
команды и суммарный размер batch, а не только число записей.

## S03 — P1: TCP workers растут неограниченно при штатной работе

Обновление: transport теперь reap-ит завершённые client workers и ограничивает
active client sockets; отказ создания worker не завершает accept loop. Полный
CTest 123/123 проходит. Длительная нагрузка не выполнена.

Место: `src/network/tcp_transport.cpp:335–343,419–422,260–263`.

На каждый RPC создаётся thread, его объект остаётся в `client_threads_` до stop.
Завершённые потоки не join/reap-ятся. Heartbeat и replication регулярно создают
новые соединения, поэтому ресурсы растут и без постороннего трафика.
Нет лимита активных соединений. Исключение создания thread/emplace не обработано
в accept-loop и может завершить весь процесс.

Исправление: bounded workers/queue или своевременный reap, лимит connections,
exception-safe регистрация worker и backpressure.

## S04 — P1: identity HttpClient не уникальна между сессиями и копиями

Обновление: исправлено random process-session nonce и запретом copy/move
`HttpClient`. Existing identity/retry tests проходят в составе CTest 126/126.

Места: `src/client/http_client.cpp:154–159,232–233`,
`src/client/http_client.hpp:15–55`.

PID и process-local counter повторяются после PID reuse и между PID namespaces
разных контейнеров. HttpClient также остаётся неявно копируемым: копия получает
тот же client_id и next_request_id. Разные операции могут быть приняты за retry:
другой payload получит InvalidRequest, одинаковый payload — старый результат
вместо новой операции. Это особенно существенно после промежуточных изменений KV.

Исправление: случайная session identity достаточной длины; явный copy/move
контракт. Проверить restart/namespaces и compile-time запрет случайного copy.

## S05 — P1: GET через HttpClient искажает строки

Обновление: исправлен JSON string decoder HttpClient с escape validation;
`HttpClient.DecodesEscapedGetValue` проходит.

Места: `src/client/http_client.cpp:80–87,364–370`,
`src/server/main.cpp:141–157,194–213,473–474`.

`json_field` ищет первую кавычку вместо JSON decode: escapes остаются текстом,
escaped quote обрывает значение. HttpTransaction строит expected/read-set уже
по искажённому значению. На сервере surrogate pairs не объединяются в Unicode
codepoint; часть control characters приводит к возврату пустой строки целиком
из `json_escape`. Успешный GET не гарантирует возврат записанного значения.

Исправление: общий полноценный JSON codec с Unicode/escape validation;
проверить end-to-end именно C++ HttpClient, включая кавычки, backslash,
управляющие символы и supplementary Unicode.

## S06 — P1: transaction parser не проверяет целый JSON-документ

Места: `src/server/main.cpp:245–313`.

Массивы ищутся через find, граница объекта — первая `}`, включая символ внутри
строкового значения. Не проверяются полноценно верхнеуровневая грамматика,
дубли полей и конец документа; операции с неизвестными полями принимаются.
Вариант без read_set с обычным закрывающим `}` отвергается, хотя отсутствие
read_set отдельно трактуется как допустимое. Некоторые некорректные документы
проходят, а корректные строки транзакций отвергаются.

Исправление: parse всего документа, затем строгая DTO/schema validation.
Проверять отсутствие изменения log при rejected DTO и корректные строки с `}`.

## S07 — P1: HttpTransaction забывает ошибку явного READ

Обновление: первая ошибка READ теперь сохраняется до COMMIT; regression
`HttpClient.TransactionCommitPreservesReadFailure` проходит.

Место: `src/client/http_client.cpp:382–387,416–422`.

Неуспешный `read()` возвращается без сохранения pending_error. Последующий
COMMIT может успешно применить ранее накопленные операции, не проверив ключ,
который не удалось прочитать. In-process Transaction сохраняет эту ошибку
(`src/server/transaction.cpp:9–12`), поэтому клиенты имеют разные контракты.

Исправление: запоминать первую ошибку каждого READ до COMMIT/ABORT;
проверить явный неуспешный read после успешного buffered write.

## S08 — P1: нет полного deadline; HTTP framing проверяется неполно

Обновление: сервер отвергает unsupported Transfer-Encoding и некорректный
Content-Length; HttpClient ограничивает полный response size. Общий monotonic
deadline на всю multi-node операцию пока не реализован.

Места: `src/network/tcp_transport.cpp:147–164,344–347`,
`src/network/http_server.cpp:82–95,99–135,234–236`,
`src/client/http_client.cpp:171–217,240–378`.

SO_RCVTIMEO/SO_SNDTIMEO ограничивают отдельный blocking syscall, а не полный
frame/request. Нет общего monotonic deadline; HttpClient timeout повторно
расходуется на каждый узел/попытку, backoff присутствует не во всех методах.
HTTP-клиент читает response без лимита размера до закрытия соединения.
Сервер не отвергает Transfer-Encoding явно, а stoull не проверяет полный
разбор Content-Length. Два прохода разбора заголовков используют разные правила.

Следствия: заявленный timeout не ограничивает длительность операции;
ограниченность ресурсов не обеспечена полными deadlines; возможна разная
интерпретация HTTP посредниками. Конкретная request-smuggling цепочка не проверялась.

Исправление: единый строгий framing parser, reject неподдерживаемого TE,
строгий decimal length и общий deadline/response limits.

## S09 — P1: гонки lifecycle и порядок уничтожения runtime

Места: `src/network/tcp_transport.cpp:249–255,299,318,337,419–421`,
`src/network/http_server.cpp:195–201,219`,
`src/server/main.cpp:381–416,525–536`.

`listen_fd_` — обычный int: stop пишет его, accept-loop читает без общей
синхронизации. Закрытие listen fd происходит до join accept-loop, создавая
также окно повторного использования descriptor. Изменение peers_ защищено
lifecycle mutex, чтение send-методами — нет. TCP worker закрывает client fd до
удаления из client_fds_, что создаёт окно повторного использования fd.

В runtime transport запущен до создания service и части последующего состояния;
node_mutex/advertised_term объявлены после transport и уничтожаются раньше него
при exception unwinding. Callbacks transport могут обращаться к уже уничтоженным
объектам. Первичные чтения node после запуска transport также вне node_mutex.

Исправление: явное владение lifetime runtime, stop/join до уничтожения callback
dependencies, единый fd ownership и синхронизация чтения/записи shared fields.
Динамическое TSAN evidence в этом аудите не получено.

## S10 — P1: persistence не обеспечивает exclusive writer и integrity payload

Обновление: snapshot format v4 использует FNV-1a checksum payload и advisory
exclusive lock-файл. Corruption regression и полный persistence suite проходят.

Места: `src/raft/persistence.cpp:93–107,150–172,175–203`.

Нет lock data path; два процесса используют один и тот же `<path>.tmp` и
snapshot. Возможны взаимное перетирание файлов и нарушение stable storage.
Нет checksum: повреждение байтов значения может пройти structural validation
и дать иное KV при replay. fsync/rename защищают порядок записи, но не решают
эти две проблемы. Они отмечались ранее и не устранены.

Исправление: exclusive process lock до load/save; versioned checksum snapshot;
проверить отказ второго владельца и payload corruption.

## S11 — P1: отсутствующий ключ и пустая строка не различаются в read-set

Обновление: `TransactionOperation.expected_present` протянут через state machine,
HTTP DTO, TCP и persistence; missing/empty теперь различаются. CAS API отдельно
ещё требует явной модели presence.

Места: `src/storage/state_machine.cpp:14,20–27`,
`src/server/transaction.cpp:14,27`, `src/client/http_client.cpp:386`.

`value_or("")` сводит разные наблюдаемые состояния в одно expected value.
GET различает missing/empty, но transaction validation этого не делает.
Изменение absent ↔ empty может остаться незамеченным при commit.
Если read-set должен проверять прочитанное состояние, такой контракт нарушается.

Исправление: хранить expected presence отдельно от expected value; явно
определить CAS missing semantics. Миграция касается HTTP/TCP/persistence.

## S12 — P2: dashboard выдаёт reachability за quorum/readiness

Места: `src/dashboard/main.cpp:203–214,225–254`.

Schema validation состоит из поиска имён полей, без проверки типов/инвариантов.
quorum вычисляется по числу доступных dashboard HTTP endpoints, а не по Raft
связности. ready — это reachable majority плюс хотя бы одна локальная роль
Leader. При межузловой partition HTTP может оставаться доступным: dashboard
показывает ready=true, хотя операции не выполняются.

Исправление: назвать показатель reachable_majority; readiness получать из
явного подтверждённого контракта узла, отделить observed leader от confirmed.

Обновление: dashboard добавляет `leader_confirmed`, а `ready` требует quorum,
наблюдаемого leader и подтверждения, что status leader_id указывает на самого
leader. Статус: исправлено в bounded monitoring scope.

## Дополнительные незакрытые контракты

- Длительный runtime race/TSAN и power-loss matrix требуют отдельной среды;
  текущий CTest не является их доказательством.

## Mandatory code pass

Последующий pass устранил lifetime persistence lock: второй владелец snapshot
отклоняется уже при создании `RaftPersistence`. CAS получил явный
`expected_present`, HTTP CAS сохраняет leader hint, а HTTP request parser строго
отвергает duplicate/invalid framing. Targeted tests и полный CTest 126/126
проходят; production certification по-прежнему ограничена TSAN/power-loss/
long-soak evidence.

- TSAN workaround `setarch -R` + PRE_TEST discovery проверен: unit 111/111 и
  cluster 15/15 passed без race reports после исправления
  `HttpServer::listen_fd_`. Длительный soak всё ещё не выполнялся.
- `src/raft/persistence.cpp`: snapshot version migration для старых форматов
  не реализована; старый snapshot отклоняется с явной PersistenceError.
- `src/client/http_client.cpp:112–120`: числовой префикс поля index принимается
  без полной проверки JSON/schema, включая отсутствие требования index > 0.
- API не имеет authentication/TLS; ADR-017 это явно признаёт. Допустимая граница
  для учебного deployment — доверенная изолированная сеть. Request ID не является
  authentication. Compose сейчас не публикует KV/Raft порты на host; нельзя
  утверждать, что эти endpoints публичны по умолчанию.

## Почему существующие проверки недостаточны

Тест `IndependentClientsUseDifferentIdentities` проверяет два объекта в одном
процессе, не restart/namespaces/copy. Большой transport test проверяет число
маленьких entries, не byte-aware batching. HTTP boundary script проверяет
PUT/GET `/kv/key/cas` между собой: оба запроса ошибочно удаляют suffix, поэтому
проверка проходит, не доказывая независимость ключей `key` и `key/cas`
(`src/server/main.cpp:461–465`). Это отдельная P1 ошибка адресации ключей.
Тестирование Unicode через Python не проверяет JSON decoder C++ HttpClient.

## Рекомендуемый порядок исправлений

1. S01: монотонность commit и сохранность committed prefix.
2. S02–S03: admission/batching и bounded transport resources.
3. S09–S10: ownership/lifetime и persistence integrity/exclusive writer.
4. S04–S08, S11 и адресация `/cas`: identity, JSON/DTO, транзакции и deadlines.
5. S12 и пересмотр evidence ledger после независимых regressions.

Каждое исправление закрывать отдельным regression, затем связанным suite.
Повторный аудит показывает, что R1/R3/R4/R5/R6/R7/R8/R9/R10 нельзя считать
полностью закрытыми на основании существующих записей evidence.
