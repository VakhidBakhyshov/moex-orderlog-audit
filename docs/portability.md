# Воспроизводимость на macOS и Linux

Для версии 1.0 проверены нативная сборка macOS arm64 (Apple Clang 21, CMake Release) и
статический ELF для Linux x86_64 с musl (Zig 0.14.1, режим C++20). При локальной проверке
Linux ELF исполнялся на Mac через Blink 1.1.0, ревизия `f006a4f`, с ключами `-jm`.
Этот прогон проверяет формат ELF, libc и Linux ABI с эмуляцией системных вызовов. Статус
проверки текущей версии на ядре Linux доступен в [Ubuntu CI](https://github.com/Warlordg9/moex-orderlog-audit/actions/workflows/ci.yml).

Сквозной тест CLI прошёл в обоих окружениях. Все 35 модульных тестов в Linux ELF прошли.
Выходные файлы сверены побайтно в трёх сценариях:

| Сценарий | Что сравнивалось |
|---|---|
| Синтетический журнал и справочник из `tests/data/` | `events.csv`, `best_quotes.csv`, `quality_report.json` |
| Тот же журнал с подтверждёнными границами SBER на NO 3 и 5 | Три основных файла и `transaction_ends.csv` |
| Первые 10 000 событий SBER за 01.09.2014, включая события с одинаковым временем | Три основных файла с историческим справочником |

Чтобы повторить сравнение, на каждой платформе в свежем каталоге результата выполнить:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/olv tests/data/sample_orderlog.csv --instruments tests/data/sample_instruments.csv \
  --source-id fixture --out report
```

Перенесите два каталога результатов в одно место и выполните `diff -qr mac/report linux/report`.
Идентификатор источника, вход и справочник должны совпадать. Контрольные SHA-256 этого прогона:

| Файл | SHA-256 |
|---|---|
| events.csv | `dcc822174567b9c76ebf6aa0d7fc08312c9979161a6d5073fa5d30ae7c222121` |
| best_quotes.csv | `3eb0c58e913d8b343339246d39d4be18182858c95f921a12a5cb9e7cb2805e79` |
| quality_report.json | `bf7c92cd18cef30acbe0e94e49f2621397ee3b9ca4dcd1437145973ac75928e1` |
