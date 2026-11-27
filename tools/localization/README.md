# Сборка русской локализации

Скрипты скопированы из существовавшего рабочего конвейера; абсолютные личные пути заменены параметрами. Исходные файлы оригинальной игры и рабочие переводные JSON в репозиторий не включены. Получите оригинал самостоятельно: https://mrdrnose.itch.io/votv.

Для `build_full_ru_locres.py` нужны:

- `<InputRoot>/VotV/Content/Localization/Game/en/Game.locres`;
- `<InputRoot>/ru_tut/VotV/Content/Localization/Game/ru/Game.locres`;
- `<AuditRoot>/existing_en_to_ru.json`, `need_translate.json`;
- `<AuditRoot>/batches/batch_00_ru.json` … `batch_08_ru.json`.

`validate_batch.py` также использует соответствующий `batch_XX.json` с исходными строками. Он проверяет количество, непустые переводы, подстановки и специальные теги. Сборщик рассчитан на существовавший набор **19 263 ключей**; другую версию оригинала нельзя считать совместимой автоматически.

```powershell
python .\validate_batch.py 00 'D:\LocalWork\locres_audit\batches'
python .\build_full_ru_locres.py --input-root 'D:\LocalWork\tut_inspect' --audit-root 'D:\LocalWork\locres_audit' --output-root 'D:\LocalWork\ru-stage'
.\pack_full_ru_locres.ps1 -InputRoot 'D:\LocalWork\tut_inspect' -AuditRoot 'D:\LocalWork\locres_audit' -EngineRoot 'D:\UE_4.27' -OutputDirectory 'D:\LocalWork\ru-release'
```

Упаковщик берёт Python и UnrealPak из указанного UE 4.27, проверяет PAK через `-Test` и выводит `VotV-RussianFull_99_P.pak` только в `OutputDirectory`. На ПК/телефон он автоматически ничего не устанавливает. Результат сборки не проверялся заново в рамках публикации; в Release загружен предоставленный готовый пакет.
