#!/usr/bin/env python3
"""Append the mandatory course-project sections to the technical draft.

The original draft already contains the detailed Raft implementation chapters.
This script preserves them and adds the sections required by the supplied
course-project structure: requirements analysis, security, documentation,
occupational safety, economics, and editable placeholders for diagrams.
"""

from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED
from xml.etree import ElementTree as ET


NS = "http://schemas.openxmlformats.org/wordprocessingml/2006/main"
ET.register_namespace("w", NS)


def tag(name: str) -> str:
    return f"{{{NS}}}{name}"


def paragraph(text: str = "", style: str | None = None, page_break: bool = False):
    p = ET.Element(tag("p"))
    if style:
        props = ET.SubElement(p, tag("pPr"))
        ET.SubElement(props, tag("pStyle"), {tag("val"): style})
    if page_break:
        run = ET.SubElement(p, tag("r"))
        ET.SubElement(run, tag("br"), {tag("type"): "page"})
    if text:
        run = ET.SubElement(p, tag("r"))
        node = ET.SubElement(run, tag("t"))
        node.text = text
    return p


def add_text(document, text: str):
    for raw in text.strip().splitlines():
        line = raw.strip()
        if not line:
            document.append(paragraph())
        elif line.startswith("### "):
            document.append(paragraph(line[4:], "Heading3"))
        elif line.startswith("## "):
            document.append(paragraph(line[3:], "Heading2"))
        elif line.startswith("# "):
            document.append(paragraph(line[2:], "Heading1"))
        elif line.startswith("- "):
            document.append(paragraph("• " + line[2:], "ListParagraph"))
        elif line.startswith("[РИСУНОК"):
            document.append(paragraph(line, "IntenseQuote"))
        else:
            document.append(paragraph(line))


SUPPLEMENT = r'''
# ДОПОЛНИТЕЛЬНЫЕ РАЗДЕЛЫ ПО СТРУКТУРЕ КУРСОВОГО ПРОЕКТА

## Перечень условных обозначений

ПО — программное обеспечение; API — программный интерфейс приложения; БД — база данных; KV — Key-Value, хранилище пар «ключ–значение»; Raft — алгоритм консенсуса и репликации журнала; RPC — удалённый вызов процедуры; TCP — протокол транспортного уровня; HTTP — протокол передачи гипертекста; JSON — текстовый формат обмена данными; UI — пользовательский интерфейс; UML — унифицированный язык моделирования; IDEF0 — методология функционального моделирования; CAS — Compare-And-Set, условная атомарная запись; WAL — Write-Ahead Log; MVCC — Multi-Version Concurrency Control; SSE — Server-Sent Events; TLS — криптографический протокол защиты соединения; ПДн — персональные данные; КС — конечное состояние; КСМ — конечная машина состояний.

## 1. ПОСТАНОВКА ЗАДАЧИ: ДОПОЛНИТЕЛЬНЫЙ АНАЛИЗ

### 1.1 Обзор аналогов

Разрабатываемое хранилище относится к классу распределённых систем хранения, поэтому в качестве аналогов рассмотрены не только локальные базы данных, но и системы, в которых присутствует репликация и согласование состояния.

Redis удобен как быстрое in-memory хранилище и поддерживает репликацию, Sentinel и кластерный режим. Однако базовая асинхронная репликация Redis не является заменой консенсусу Raft для строгого порядка операций. etcd является близким аналогом по модели: это распределённое хранилище конфигурации, использующее Raft и линейризуемые операции. Consul предоставляет распределённый каталог сервисов и использует консенсус для состояния кластера, но его прикладная модель шире KV-хранилища. Apache ZooKeeper ориентирован на координацию и древовидное пространство имён, а не на произвольные транзакции над KV-ключами.

| Критерий | Проект | Redis | etcd | ZooKeeper |
| Назначение | Учебное CP KV-хранилище | Быстрое KV | Конфигурация и координация | Координация |
| Консенсус | Raft | Зависит от режима | Raft | Zab |
| Линейризуемое чтение | Да, через majority probe | Не во всех режимах | Да | Да для соответствующих операций |
| CAS | Да | Да | Да | Через version/watch-механику |
| Многоключевая транзакция | Да, optimistic read-set | Да в пределах сценария Redis | Ограниченно | Нет как основная модель |
| Цель проекта | Обучение реализации | Промышленная эксплуатация | Промышленная эксплуатация | Промышленная эксплуатация |

Основное преимущество проекта перед готовыми аналогами заключается не в производительности, а в прозрачности реализации: можно проследить путь команды от HTTP-запроса до записи журнала, commitIndex и применения к машине состояний. Это делает систему пригодной для изучения распределённых алгоритмов и демонстрации отказов.

### 1.2 SWOT-анализ

Сильные стороны: модульная архитектура; явное разделение Raft, транспорта и State Machine; поддержка кворума из пяти узлов; тестируемые сценарии отказа лидера и сетевого разделения; наличие CAS, транзакций, request identity и Dashboard.

Слабые стороны: учебный масштаб; отсутствие WAL и compaction; синхронный majority probe перед чтением; отсутствие TLS, аутентификации и авторизации; ограниченный HTTP/1.1; отсутствие шардирования.

Возможности: переход к Multi-Raft и шардированию; добавление MVCC и ReadIndex batching; реализация mTLS и RBAC; подключение внешних нагрузочных тестов; использование проекта как лабораторной платформы для изучения консенсуса.

Угрозы: повреждение данных при сценариях, не покрытых тестами; рост полного snapshot при длинной истории; неправильное применение retry клиентом; эксплуатация Dashboard Docker socket в недоверенной сети; сравнение с промышленными системами по производительности без одинаковой методики.

### 1.3 PEST-анализ

Политические и правовые факторы: при использовании реальных данных необходимо соблюдать требования к защите информации и не передавать открытые данные через учебный кластер. Экономические факторы: проект использует свободные инструменты C++, CMake, GoogleTest, Docker и React, поэтому стоимость разработки прототипа минимальна. Социальные факторы: система предназначена прежде всего для обучения и демонстрации, поэтому важны объяснимость, повторяемость экспериментов и понятное отображение состояния. Технологические факторы: развитие сетевого программирования, контейнеризации и методов fault injection позволяет расширять проект, но одновременно требует контроля зависимостей и защиты каналов.

### 1.4 Формирование требований

#### 1.4.1 Бизнес-требования

Заказчиком в учебной постановке является образовательный проект, а заинтересованными сторонами — студент-разработчик, руководитель и пользователь, выполняющий операции KV. Система должна демонстрировать, что согласованное хранилище продолжает работать после отказа части узлов и не подтверждает данные, которые не защищены кворумом.

Критерии достижения: запускается кластер из пяти узлов; выбирается один лидер; операции записи сохраняются после отказа лидера; меньшинство при partition не выдаёт stale read; восстановленный узел догоняет журнал; результаты тестов воспроизводимы; пользователь может наблюдать состояние через Dashboard.

#### 1.4.2 Пользовательские требования и варианты использования

Актор «клиент» передаёт PUT, GET, DELETE, CAS и transaction commit. Актор «оператор» запускает кластер, проверяет health/ready/status и просматривает Dashboard. Актор «оператор сценария» запускает остановку лидера, остановку follower, потерю кворума или partition через Scenario Lab.

Основной поток PUT: клиент выбирает известный endpoint; если это follower, получает подсказку лидера; лидер добавляет команду; после репликации на большинство применяет её; клиент получает индекс записи. Альтернативные потоки: при отсутствии quorum возвращается NoQuorum; при смене лидера retry выполняется с тем же request identity; при повторной доставке уже применённой команды возвращается прежний результат.

Основной поток GET: клиент обращается к известному узлу; запрос принимается только лидером; лидер проверяет current-term barrier и majority probe; затем читает State Machine. При отсутствии ключа возвращается NotFound, при потере лидерства — NotLeader или NoQuorum.

Основной поток CAS: клиент передаёт ожидаемое наличие ключа, ожидаемое значение и новое значение. Сравнение и изменение выполняются одной committed-командой. При несовпадении состояние не меняется и возвращается Conflict.

Основной поток транзакции: клиент выполняет чтения, формирует read-set и буферизует изменения; COMMIT отправляет одну TransactionCommit-команду; машина состояний проверяет все зависимости; при конфликте не применяется ни одна операция.

#### 1.4.3 Функциональные требования

FR-01: система должна выбирать лидера при запуске и отказе лидера. FR-02: лидер должен реплицировать журнал через AppendEntries. FR-03: запись должна считаться committed только после большинства и правила current-term. FR-04: State Machine должна применять только committed entries. FR-05: должны поддерживаться PUT, GET, DELETE, CAS и многоключевой commit. FR-06: клиент должен использовать ограниченные retry и leader hint. FR-07: Dashboard должен отображать узлы, роли, term, commit index, last applied и lag. FR-08: persistence должна восстанавливать committed prefix после перезапуска.

#### 1.4.4 Нефункциональные требования

Система должна быть детерминированной при одинаковом журнале, сохранять инвариант lastApplied <= commitIndex <= lastLogIndex, не допускать двух лидеров одного term в проверяемом сценарии, ограничивать сетевые операции deadline и не выполнять исходящие RPC под node_mutex. Код должен собираться CMake, тестироваться GoogleTest/CTest и запускаться локально или в Docker Compose.

#### 1.4.5 Ограничения

Фиксируется пять узлов и статический состав кластера. Не реализуются WAL, compaction, InstallSnapshot, dynamic membership, sharding, TLS, authentication, authorization, MVCC и production-grade connection pool. Ограничения являются границами учебной реализации, а не скрытыми требованиями.

#### 1.4.6 Требования к интерфейсам

Внутренний интерфейс использует бинарные TCP RPC RequestVote и AppendEntries. Клиентский интерфейс использует HTTP/1.1: `/health`, `/ready`, `/status`, `/kv/<key>`, `/transactions/commit`. Dashboard backend предоставляет `/api/cluster`, `/api/metrics`, `/api/events` и сценарии Scenario Lab. Формат прикладных сообщений — строгий JSON с проверкой типов, размеров и отсутствия trailing garbage.

#### 1.4.7 Требования к данным

Ключ и значение являются строками. Команда содержит тип операции, ключи, значения, expected state и RequestIdentity. Snapshot содержит currentTerm, votedFor, commitIndex и журнал. Пустая строка является допустимым значением, поэтому наличие ключа хранится отдельно от значения. Повреждённый или несовместимый snapshot отклоняется.

### 1.5 Программные и аппаратные средства разработки

Программная среда: C++20, CMake, GoogleTest, CTest, POSIX sockets, Docker Compose, React, TypeScript, Vite и Nginx. Для анализа кода применяются компилятор с предупреждениями `-Wall -Wextra -Wpedantic`, ThreadSanitizer и сценарии Python. Минимальная аппаратная конфигурация для локальной демонстрации — компьютер с Linux, четырьмя логическими ядрами, 8 ГБ ОЗУ и 20 ГБ свободного места; Docker-демон должен иметь возможность запустить пять узлов, backend и frontend.

## 2. ПРОЕКТИРОВАНИЕ ПРОГРАММНЫХ МОДУЛЕЙ: МАТЕРИАЛЫ ДЛЯ ДИАГРАММ

В текущий документ необходимо вставить подготовленные в графическом редакторе диаграммы. Текстовые описания ниже предназначены как исходные данные для UML/IDEF0 и не заменяют графические материалы.

[РИСУНОК 13 — IDEF0-контекстная диаграмма A-0: «Обеспечить согласованное хранение данных». Входы: клиентские команды и события отказа. Управление: правила Raft, таймауты и политика кворума. Механизм: пять узлов, TCP transport, State Machine и persistence. Выходы: ответ клиенту, новый snapshot и состояние Dashboard.]

[РИСУНОК 14 — UML use-case diagram. Акторы: Client, Operator, Dashboard. Варианты: execute PUT/GET/DELETE, execute CAS, commit transaction, inspect cluster, run failure scenario.]

[РИСУНОК 15 — UML component diagram. Компоненты: HttpClient, HttpServer, KvService, RaftNode, TcpTransport, RaftPersistence, KeyValueStateMachine, dashboard_backend и React UI.]

[РИСУНОК 16 — UML sequence diagram для PUT и commit. Отразить проверку лидера, append, AppendEntries, majority ack, apply и response.]

[РИСУНОК 17 — UML activity diagram для failover. Отразить timeout, Candidate, RequestVote, quorum, Leader, Noop barrier и recovery.]

[РИСУНОК 18 — UML class diagram. Показать не менее пяти классов: RaftNode, RaftPersistence, KeyValueStateMachine, KvService, HttpClient, TcpTransport, Transaction.]

[РИСУНОК 19 — ERD/модель данных. Для схемы без реляционной БД показать сущности LogEntry, Command, RequestIdentity, Snapshot, KVPair и связи «содержит»/«идентифицирует».]

[РИСУНОК 20 — wireframe Dashboard. Отдельно показать Cluster Overview, Scenario Lab и KV Operations.]

## 3. РАЗРАБОТКА ПРОГРАММНОГО ПРОДУКТА

Разработка выполнялась поэтапно: сначала локальное ядро Raft и выборы, затем репликация журнала, commit и State Machine, после этого линейризуемые чтения, внешний API, клиент, persistence и Dashboard. Такое разделение соответствует учебной последовательности и позволяет проверять каждый инвариант до добавления следующего уровня.

Файловая организация проекта разделяет `src/raft`, `src/storage`, `src/network`, `src/server`, `src/client`, `src/serialization`, `src/dashboard` и `tests`. Публичные границы модулей задаются заголовочными файлами. HTTP handlers не реализуют Raft напрямую: они вызывают сервисный слой. Dashboard не участвует в кворуме и получает только наблюдаемые DTO.

При реализации особое внимание уделено обработке ошибок: NotLeader, NoQuorum, Timeout, Conflict, InvalidRequest, NotFound, NotCommitted и PersistenceError не смешиваются. Для сетевых операций используется абсолютный deadline всей логической операции, а не независимый timeout каждого шага. Это предотвращает неограниченное увеличение времени из-за повторных попыток.

## 4. ТЕСТИРОВАНИЕ ПРОГРАММНОГО ОБЕСПЕЧЕНИЯ

### 4.1 История изменений

В первой версии проверялись типы и локальная State Machine. Затем добавлены выборы, AppendEntries и commit. Следующий этап включил внешний TCP runtime и HTTP API. После этого реализованы CAS, транзакции, request identity, persistence, Dashboard и Scenario Lab. На финальном этапе проведены security hardening, строгий JSON parsing, deadline checks, исправление shutdown race и повторный аудит.

### 4.2 Терминология

Тест-кейс — описание условий и ожидаемого результата. Регрессионный тест — повторная проверка ранее работающего поведения. Smoke-тест — короткая проверка запуска и основного пути. Stress/soak-тест — длительная или повторная проверка под нагрузкой. Fault injection — управляемое внесение задержки, блокировки или отказа. Data race — конкурентный доступ к памяти без корректной синхронизации.

### 4.3 Стратегия и объекты тестирования

Unit-тесты проверяют типы, хранилище, сериализацию, переходы Raft, CAS, transaction commit и persistence. Cluster-тесты проверяют пять узлов, выборы, репликацию, partition, retry и восстановление. Process-тесты проверяют отдельные executable и реальные TCP/HTTP boundaries. Docker integration проверяет Compose, Dashboard и Scenario Lab. TSAN применяется для проверки конкурентного доступа в bounded-наборе.

### 4.4 Архитектура тестируемой системы и процесс

Для каждого теста фиксируются исходный term, состав узлов, ожидаемый quorum и критерий завершения. В сценарии отказа сначала выполняется PUT/GET до отказа, затем отключается узел или link, проверяется доступность majority, после этого выполняется операция в оставшемся кворуме, узел возвращается и проверяется catch-up. Нельзя считать сценарий успешным только по HTTP-доступности: дополнительно проверяются роль, commit index и реальная KV-операция.

Фактические результаты текущего состояния проекта: 141/141 тест CTest Debug; 140/140 тестов TSAN без отчётов; пройдены release gate и bounded soak; frontend build и `docker compose config` проходят; Scenario Lab проходит четыре сценария и recovery; npm audit сообщает ноль известных уязвимостей. Эти значения следует повторить перед сдачей на целевой машине.

## 5. ИНФОРМАЦИОННАЯ БЕЗОПАСНОСТЬ

### 5.1 Модель угроз

Проект не предназначен для обработки персональных данных. Защищаемыми активами в учебном сценарии являются содержимое KV, журнал команд, snapshot, RequestIdentity и доступность кворума. Нарушитель может получить доступ к локальной сети, отправить malformed HTTP/RPC, повторить запрос, попытаться занять snapshot одновременно с другим процессом или использовать Docker socket.

### 5.2 Сценарии угроз

Угроза T1 — подмена или повреждение RPC: снижается за счёт валидации framing, типов, размеров и term. Угроза T2 — повтор записи после потери ответа: снижается RequestIdentity и deduplication. Угроза T3 — stale read старого лидера: снижается leader-only GET и majority probe. Угроза T4 — переполнение ресурсов большими кадрами или телами: применяются лимиты. Угроза T5 — конкурентная запись snapshot: применяется exclusive lock. Угроза T6 — злоупотребление Scenario Lab: разрешены только allowlisted контейнеры и сети, произвольные команды запрещены.

### 5.3 Организация защиты

JSON parser отклоняет дублирующиеся поля, неверные числа, Unicode-ошибки и trailing garbage. HTTP использует ограничения Content-Length и размеров ответа. RPC проверяет длину frame и term. Состояние snapshot записывается через временный файл, fsync, rename и fsync каталога. В production необходимо добавить TLS/mTLS, authentication, authorization, secrets management и audit log. Отсутствие этих функций является ограничением, поэтому кластер нельзя публиковать в Интернет.

## 6. ТЕХНИЧЕСКАЯ ДОКУМЕНТАЦИЯ

### 6.1 Руководство пользователя

1. Собрать проект командами `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug`, `cmake --build build --parallel`.
2. Запустить пять узлов и Dashboard командой `docker compose up --build -d`.
3. Открыть `http://localhost:8080` и проверить вкладку Cluster Overview.
4. Выполнить PUT, GET, DELETE, CAS или transaction в панели KV Operations.
5. Для отказоустойчивости открыть Scenario Lab, выбрать сценарий и дождаться подтверждений до и после восстановления.
6. Для командной строки использовать `raftkv_client` и список всех пяти HTTP endpoints.

Пользователь должен различать `/health` и `/ready`: первый подтверждает доступность процесса, второй — готовность текущего лидера после majority probe. Ответ 503 не означает потерю данных: он может означать follower, отсутствие quorum или временный failover.

### 6.2 Руководство администратора

Перед запуском администратор проверяет доступность TCP-портов, отдельные каталоги snapshot и уникальные идентификаторы узлов. В Docker Compose рекомендуется сохранить отдельные volumes для node1–node5. Состояние проверяется через `/status`, логи — средствами Docker. При остановке узла сначала проверяется наличие quorum, после восстановления ожидается catch-up и совпадение committed prefix. Snapshot не следует редактировать вручную. При PersistenceError узел нужно остановить и исследовать файл, не запускать несколько владельцев одного каталога.

### 6.3 Метрики качества

К функциональным метрикам относятся доля пройденных тестов, успешность failover, отсутствие stale read и корректность восстановления. В текущем наборе автоматизированных тестов доля пройденных тестов составляет 100% на момент последнего аудита. К структурным метрикам относятся разделение модулей, отсутствие предупреждений компилятора в принятой warning policy и отсутствие TSAN reports. К эксплуатационным метрикам относятся время выборов, latency RPC и число ошибок Dashboard; их следует измерять отдельным нагрузочным экспериментом, не выдавая bounded smoke за SLA.

## 7. ТЕХНИКА БЕЗОПАСНОСТИ И ОХРАНА ТРУДА

Работа выполняется за исправным рабочим местом с устойчивым столом, регулируемым креслом и достаточным освещением. Монитор располагается примерно на расстоянии 50–70 см, верхняя граница экрана — на уровне глаз. При непрерывной работе необходимо делать регулярные короткие перерывы и менять положение тела. Электрические соединения компьютера и сетевого оборудования должны быть исправны; запрещается работать с повреждёнными кабелями и корпусами под напряжением.

При работе с Docker и сетевыми сценариями нельзя запускать тесты в продуктивной сети без разрешения. Docker Engine socket предоставляет высокий уровень привилегий, поэтому Scenario Lab запускается только локально в доверенной среде. Перед удалением контейнеров проверяются имена Compose project и volumes. При обнаружении перегрева, запаха, дыма или повреждения оборудования работу следует прекратить и сообщить ответственному лицу.

## 8. ЭКОНОМИЧЕСКОЕ ОБОСНОВАНИЕ

Проект является учебным прототипом и не требует приобретения коммерческих лицензий. Используются свободно распространяемые инструменты: Linux, C++ toolchain, CMake, GoogleTest, Docker, React, TypeScript и Vite. Основные затраты относятся к времени разработчика.

Для ориентировочного расчёта примем трудоёмкость 240 часов и условную стоимость часа 500 рублей. Трудовые затраты составляют 120000 рублей. Дополнительные расходы на электроэнергию и амортизацию рабочего компьютера примем укрупнённо 8000 рублей. Итого ориентировочная себестоимость разработки — 128000 рублей. Поскольку проект выполняется в рамках учебного задания, прямые денежные расходы могут быть близки к нулю, а расчёт показывает стоимость затраченного труда.

Экономический эффект выражается в создании повторяемого учебного стенда без покупки коммерческой распределённой СУБД, возможности демонстрировать отказоустойчивость на одном компьютере и повторного использования модулей в лабораторных работах. Расчёт не является бизнес-планом промышленного сервиса: не учитываются поддержка 24/7, резервное копирование, SLA, безопасность и стоимость эксплуатации production-кластера.

## ЗАКЛЮЧЕНИЕ К ДОПОЛНИТЕЛЬНЫМ РАЗДЕЛАМ

Требования структуры курсового проекта дополнены анализом аналогов, SWOT/PEST, требованиями, безопасностью, эксплуатационной документацией, охраной труда и экономической оценкой. Техническая часть сохраняет фактические границы реализации: проект является учебным, а не production-системой. Перед печатью следует заменить поля титульного листа, вставить графические диаграммы, актуализировать номера рисунков и страниц, повторить тесты и оформить список источников по методическим требованиям кафедры.

## СПИСОК ДОПОЛНИТЕЛЬНЫХ ИСТОЧНИКОВ

13. Kleppmann M. Designing Data-Intensive Applications. — O'Reilly Media, 2017.
14. Tanenbaum A. S., Van Steen M. Distributed Systems: Principles and Paradigms. — 3rd ed. — 2017.
15. Coulouris G., Dollimore J., Kindberg T., Blair G. Distributed Systems: Concepts and Design. — 5th ed. — 2012.
16. Herlihy M. P., Shavit N. The Art of Multiprocessor Programming. — Revised 1st ed. — Morgan Kaufmann, 2020.
17. Williams A. C++ Concurrency in Action. — 2nd ed. — Manning, 2019.
18. ISO/IEC 25010:2023. Systems and software engineering — Product quality model. — ISO, 2023.
19. RFC 9112. HTTP/1.1. — IETF, 2022. URL: https://www.rfc-editor.org/rfc/rfc9112 (дата обращения: 27.11.2026).
20. Docker Documentation. Compose file reference. URL: https://docs.docker.com/compose/compose-file/ (дата обращения: 27.11.2026).
21. React Documentation. URL: https://react.dev/ (дата обращения: 27.11.2026).
22. CMake Documentation. URL: https://cmake.org/cmake/help/latest/ (дата обращения: 27.11.2026).
23. GoogleTest Documentation. URL: https://google.github.io/googletest/ (дата обращения: 27.11.2026).
24. USENIX. Proceedings of the 2014 USENIX Annual Technical Conference. URL: https://www.usenix.org/conference/atc14 (дата обращения: 27.11.2026).
25. Lamport L. The Part-Time Parliament // ACM Transactions on Computer Systems. — 1998. — Vol. 16, No. 2. — P. 133–169.
26. Fischer M. J., Lynch N. A., Paterson M. S. Impossibility of Distributed Consensus with One Faulty Process // Journal of the ACM. — 1985. — Vol. 32, No. 2. — P. 374–382.
27. Dwork C., Lynch N., Stockmeyer L. Consensus in the Presence of Partial Synchrony // Journal of the ACM. — 1988. — Vol. 35, No. 2. — P. 288–323.
28. Gilbert S., Lynch N. Brewer's Conjecture and the Feasibility of Consistent, Available, Partition-Tolerant Web Services // ACM SIGACT News. — 2002. — Vol. 33, No. 2. — P. 51–59.
29. Howard H., Mortier R. Paxos vs Raft: Have We Reached Consensus on Distributed Consensus? // Proceedings of the 7th Workshop on Principles and Practice of Consistency for Distributed Data. — 2020.

## ПРИЛОЖЕНИЕ 1. ЛИСТИНГ ПРОГРАММНЫХ МОДУЛЕЙ

В приложение следует включить листинги выбранных файлов в соответствии с требованиями кафедры. Рекомендуемый порядок: `src/common/types.hpp`, `src/raft/raft_node.hpp`, ключевые методы `src/raft/raft_node.cpp`, `src/storage/state_machine.cpp`, `src/server/kv_service.cpp`, `src/network/tcp_transport.cpp`, `src/client/http_client.cpp`, `src/dashboard/scenario_lab.cpp`. Полный исходный код передаётся отдельно в репозитории или архиве проекта. В печатную записку не следует включать build artifacts и повторять все автоматически сгенерированные файлы.

## ПРИЛОЖЕНИЕ 2. ПОЛИТИКА БЕЗОПАСНОСТИ

Учебный кластер запускается только в изолированной сети. Внешняя публикация HTTP и TCP-портов запрещена. Snapshot-каталоги доступны только пользователю процесса. В запросах запрещаются управляющие символы, превышение размеров и повторное использование RequestIdentity с другим payload. Docker socket разрешён только локальному Dashboard backend и только для allowlisted объектов. При переходе к эксплуатации обязательны TLS/mTLS, authentication, authorization, rotation secrets, audit logging и резервное копирование.

## ПРИЛОЖЕНИЕ 3. РУКОВОДСТВО ПОЛЬЗОВАТЕЛЯ

Привести пошаговый сценарий: запуск Compose; проверка пяти узлов; PUT `example=hello`; GET `example`; CAS с правильным и неправильным expected; двухключевая transaction; остановка лидера; ожидание нового лидера; повторный GET; возврат узла; проверка convergence. Для каждого шага вставить скриншот Dashboard и фактический JSON-ответ.

## ПРИЛОЖЕНИЕ 4. РУКОВОДСТВО АДМИНИСТРАТОРА

Указать параметры `raft_node`: `--id`, `--bind`, повторяемые `--peer`, `--data`, `--http-bind`. Привести таблицу портов 5001–5005 для Raft и 6001–6005 для HTTP. Описать команды сборки, запуска, остановки, просмотра логов, проверки `/health`, `/ready`, `/status`, восстановления узла и очистки только тестового Compose project.

## ПРИЛОЖЕНИЕ 5. ЧЕК-ЛИСТ ПЕРЕД СДАЧЕЙ

- [ ] Заполнены организация, кафедра, группа, ФИО и руководитель.
- [ ] Вставлены UML, IDEF0, ERD, wireframe и скриншоты Dashboard.
- [ ] Номера рисунков, таблиц и страниц обновлены автоматически.
- [ ] Список источников содержит требуемое число учебников, интернет-источников и журнальных публикаций.
- [ ] Повторены Debug/Release CTest, frontend build и Docker smoke.
- [ ] Проверены уникальность и отсутствие секретов, логов и build artifacts в архиве.
- [ ] Ограничения проекта явно указаны и не выданы за реализованные функции.
'''


def main():
    root = Path(__file__).resolve().parents[1]
    source = root / "primer" / "Пояснительная_записка_Raft_KV_Store.docx"
    output_dir = root / "kursach"
    output_dir.mkdir(exist_ok=True)
    output = output_dir / "Пояснительная_записка_Raft_KV_Store_расширенный_черновик.docx"

    with ZipFile(source, "r") as archive:
        document_xml = archive.read("word/document.xml")
        tree = ET.fromstring(document_xml)
        body = tree.find(tag("body"))
        if body is None:
            raise RuntimeError("word/document.xml does not contain w:body")
        sect_pr = body.find(tag("sectPr"))
        if sect_pr is None:
            raise RuntimeError("word/document.xml does not contain w:sectPr")

        body.remove(sect_pr)
        body.append(paragraph(page_break=True))
        add_text(body, SUPPLEMENT)
        body.append(sect_pr)
        new_document_xml = ET.tostring(tree, encoding="utf-8", xml_declaration=True)

        with ZipFile(output, "w", ZIP_DEFLATED) as result:
            for item in archive.infolist():
                result.writestr(item, new_document_xml if item.filename == "word/document.xml" else archive.read(item.filename))

    print(output)


if __name__ == "__main__":
    main()
