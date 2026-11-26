# Сценарий защиты

## Краткая формулировка проекта

Проект представляет собой учебное отказоустойчивое распределённое KV-хранилище
на C++20. Каждый узел хранит копию Raft-журнала и локальную state machine.
Клиентская команда сначала попадает в журнал лидера, затем реплицируется на
большинство узлов, после чего committed команда применяется к KV storage.

Важно разделять три факта:

1. запись существует в журнале лидера;
2. запись реплицирована на часть узлов;
3. запись committed и применена к state machine.

Только третий случай позволяет считать изменение принятым системой.

## Почему Raft

Raft разделяет выбор лидера, репликацию журнала и применение команд. В каждый
момент для term допускается не более одного лидера, а committed команда сначала
получает большинство копий журнала.

## Election

Follower запускает election timeout, увеличивает term, становится Candidate,
голосует за себя и отправляет `RequestVote`. Кандидат становится Leader после
получения majority. Сообщение с большим term переводит узел в Follower.

### Что нужно объяснить на защите

- `term` — логическое поколение выборов;
- голос сохраняется не более чем за одного кандидата в term;
- кандидат должен иметь не менее актуальный log, чем voter;
- majority для пяти узлов равна трём;
- узел с большим term всегда заставляет старый узел перейти в Follower;
- election timeout нужен, чтобы система могла начать новый раунд после отказа
  лидера.

## Commit и state machine

Leader отслеживает `nextIndex` и `matchIndex`. Команда считается committed только
после majority replication и проверки current-term правила. Затем она применяется
к KV state machine; uncommitted entries состояние KV не меняют.

### Инварианты

- `commitIndex` не уменьшается;
- `lastApplied <= commitIndex <= lastLogIndex`;
- committed prefix не заменяется конфликтующей записью;
- одна committed entry применяется к state machine один раз;
- запись предыдущего term может стать committed после добавления current-term
  barrier, но сама по себе не подтверждается лидером без current-term условия.

### AppendEntries

Перед добавлением entries follower проверяет `prev_log_index` и
`prev_log_term`. При конфликте незакоммиченный suffix удаляется и заменяется
leader suffix. Committed prefix изменять нельзя. Batch предварительно проверяется
целиком, поэтому ошибка в конце сообщения не оставляет частично применённый log.

## Reads, CAS и transactions

GET выполняется только лидером после current-term barrier и majority leadership
probe. CAS является одной Raft-командой, поэтому compare и set применяются
атомарно. TransactionCommit содержит операции и полный read-set; state machine
сначала проверяет все зависимости, затем применяет изменения.

### Почему GET не читается с follower

Роль `Leader` сама по себе не является доказательством актуальности: старый
leader может потерять quorum и ещё не узнать о новом term. Поэтому перед GET
выполняется current-term barrier и majority probe. При потере quorum GET
возвращает ошибку, а не потенциально устаревшее значение.

### CAS

CAS не выполняется как локальная последовательность `GET` + `PUT`. Сравнение и
изменение находятся внутри одной Raft-команды и применяются одной state-machine
операцией. Поэтому два конкурентных CAS получают общий порядок из Raft log, и
только один может успешно сравнить одно и то же старое значение.

### Transactions

В проекте используется optimistic conflict detection, а не snapshot isolation.
Клиент читает значения, сохраняет `read_set`, буферизует операции и отправляет
один `TransactionCommit`. State machine сначала проверяет весь read-set и
expected values, затем применяет все изменения. При конфликте не применяется
ни одна операция транзакции.

## Retry и persistence

Одна логическая операция сохраняет пару `client_id/request_id` на всех retry.
Узел хранит результат применённой команды и не применяет её повторно. Snapshot
имеет checksum, atomic replace, fsync файла и каталога, а также lock владельца.

### Почему retry безопасен

Сетевой разрыв может произойти после commit, но до получения ответа клиентом.
Без request identity повтор мог бы создать вторую запись. Identity входит в
Raft command, сохраняется при persistence и переносится на нового лидера.
Повторная команда с тем же payload возвращает исходный результат, а другая
команда с той же identity отклоняется как collision.

Перед успешным ответом service дополнительно проверяет, что по ожидаемому
индексу всё ещё находится исходный term и полный payload команды, а также что
entry применена. Это защищает от ложного success при изменении состояния между
RPC и ответом клиенту.

## HTTP и JSON

HTTP слой отделён от Raft: handler разбирает запрос и вызывает `KvService`.
Общий JSON parser используется server, HTTP client и dashboard. Он проверяет
полный документ, duplicate fields, типы, escapes, Unicode surrogate pairs и
trailing data. Для response framing `Content-Length` разбирается без учёта
регистра имени заголовка; конфликтующие повторные значения отклоняются.

## Concurrency

Доступ runtime-потоков к `RaftNode` сериализуется `node_mutex`. Исходящий RPC
выполняется вне mutex, поэтому недоступный peer не блокирует callbacks и
scheduler на весь сетевой timeout. Ответ RPC повторно проверяется под mutex и
применяется только если term/role ещё актуальны. HTTP leader hint строится из
mutex-protected snapshot.

## Persistence

Сохраняются term, vote, commit index и полный log. Snapshot сначала записывается
во временный файл, затем проходит fsync, atomic rename и fsync каталога. Checksum
обнаруживает повреждение payload. Второй владелец того же snapshot path
отклоняется lock-файлом. Это учебная snapshot-модель, а не WAL.

## Как интерпретировать тесты

- unit tests проверяют локальные инварианты и state machine;
- cluster tests проверяют election, partition, failover и concurrency;
- process release gate проверяет реальный TCP/HTTP runtime пяти узлов;
- TSAN проверяет data races в unit/cluster suite;
- Docker smoke проверяет демонстрационный deployment;
- отсутствие power-loss VM и длительного production soak означает, что
  production certification не заявляется.

## Ограничения

Учебная реализация не заявляет WAL/compaction/InstallSnapshot, dynamic membership,
TLS/authentication, sharding или production security certification. Soak и
power-loss testing требуют отдельной среды.
