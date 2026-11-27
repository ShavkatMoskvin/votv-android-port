![Voices of the Void — неофициальный Android-порт и русский перевод](assets/cover_banner.png)

# Voices of the Void · Android + RU

**v0.1.0-beta — первый бета-пререлиз.** Неофициальный порт для Android ARM64 на UE 4.27 и отдельный полный русский пакет локализации для Android и ПК.

[Пререлиз и файлы](https://github.com/ShavkatMoskvin/votv-android-port/releases/tag/v0.1.0-beta) · [Оригинальная игра](https://mrdrnose.itch.io/votv) · [Авторские права и BYOA](DISCLAIMER.md)

Репозиторий и этот пререлиз **приватные**: ссылки доступны только владельцу и приглашённым участникам. Для будущего публичного анонса потребуется отдельная доступная ссылка; текущая приватность этим не меняется.

## Что входит

| Возможность | Состояние беты |
| --- | --- |
| Android ARM64, Vulkan SM5 | APK и отдельные PAK-патчи в Release |
| Экранные кнопки и виртуальный джойстик | Реализация в `src/Source/VotV_Mobile` |
| Графика, UI, иконки, AssetFolder | Мобильные исправления в исходниках и релизном наборе |
| Вода в обучении | Исправление `SM5_8` включено в релизный комплект; ждём обратную связь |
| Защита от рекурсивного краша VM | Включена в предоставленный билд; ограничитель глубины есть в `script_gate.cpp` |
| Полная русская локализация Game.locres | `VotV-RussianFull_99_P.pak`, один пакет для Android и ПК |
| Сетевые и VM-обёртки | Исходники `VotV_Coop`; готовность мультиплеера этим не заявляется |

Бета может содержать ошибки рендера, UI и стабильности. Часть подписей мобильного интерфейса и динамических строк может оставаться на английском. Предоставленные снимки показывают предыдущие запуски на телефоне; это не новая проверка всей игры или всех устройств. При подготовке релиза выполнены проверки файлов, APK, установщиков и загрузки на GitHub; новый игровой прогон не проводился.

## Живые кадры с телефона

Диагностические сообщения на снимках сохранены. Кадры не ретушировались.

| Вода и окружение | Трава и русские подсказки |
| --- | --- |
| ![Вода в сцене на телефоне](assets/screenshots/phone_v6_3_grass_final.png) | ![Трава, тач-интерфейс и русские подсказки](assets/screenshots/v66_after_menu_btn.png) |
| **Настройки на русском** | **Инвентарь** |
| ![Русские настройки с диагностическими сообщениями](assets/screenshots/v66_menu_ready.png) | ![Инвентарь с частично английскими подписями](assets/screenshots/phone_v6_5_inv1.png) |

## Требования и оригинальные файлы

- Android **8.0+**, ARM64 Android, GPU и драйвер с поддержкой используемого Vulkan SM5. Наличие обычного Vulkan само по себе совместимость не гарантирует; универсальная поддержка устройств не проверена.
- Windows, USB-кабель, включённая отладка USB и [Android SDK Platform-Tools](https://developer.android.com/tools/releases/platform-tools). На телефоне нужно подтвердить доверие этому ПК.
- Распакованная официальная ПК-версия игры с `VotV/Content/Paks/VotV-WindowsNoEditor.pak`. Получите её самостоятельно на [странице mrdrnose](https://mrdrnose.itch.io/votv). Совместимость пакета с произвольными новыми версиями оригинала не подтверждена.
- Для набора с исходным PAK около 8,17 ГБ нужно примерно **18 ГиБ свободного места** на телефоне при первой установке: временная копия самого большого файла плюс конечные данные. Установщик рассчитывает объём по вашим файлам. После копирования временные файлы удаляются.

**BYOA — Bring Your Own Assets.** Оригинальный `VotV-WindowsNoEditor.pak` отсутствует в Git и Release. Установщик читает ваш локальный файл и копирует его на ваш телефон; он ничего не скачивает с неофициальных источников.

## Android: автоматическая установка

1. Скачайте **все 9 бинарных файлов** из Release: APK и 8 PAK, а также `UE4CommandLine.txt`, `install_android.ps1`, `install_android.cmd`, `SHA256SUMS.txt`. Положите их в одну папку, например `C:\Games\VotV-Android`. Не используйте архив исходников вместо релизных файлов.
2. Подключите и разблокируйте один телефон, разрешите отладку USB. Дважды щёлкните `install_android.cmd`. Укажите папку распакованной ПК-игры, когда появится запрос.
3. Дождитесь окончания проверки и копирования. Откройте **VotV Probe** на телефоне. Первая компиляция шейдеров может занять время.

Для явных путей в PowerShell:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\install_android.ps1 -ReleaseDir 'C:\Games\VotV-Android' -PcPath 'D:\Games\WindowsNoEditor'
```

Из клона репозитория передайте `-ReleaseDir` с отдельно скачанными бинарниками. Поддерживаются и плоская папка, и структура `apk/` + `paks/`. При нескольких устройствах добавьте `-Serial <серийный_номер>`; можно передать `-AdbPath`.

Установщик проверяет SHA-256 APK, всех патчей и `UE4CommandLine.txt` до установки, использует `adb install -r`, останавливает приложение и переносит **исходный PAK + все релизные PAK**. Копирование идёт через `/data/local/tmp`, затем `adb shell cp`, проверку размера и переименование. Это обходит наблюдавшийся сбой `remote fchown failed` при прямом `adb push` в `Android/data`. В корень `UE4Game/VotV` устанавливается существовавший файл запуска SM5 из сохранённого локального материала от 26.11.2026; прежний `UE4CommandLine.txt`, если он есть, сохраняется рядом с суффиксом `.previous-<id>`. Этот файл необходим: в APK он отсутствует, а базовый PAK содержит настройки ES3.1. Установщик не удаляет сохранения и не выполняет `uninstall`/`pm clear`. При отличающейся подписи APK обновление остановится; не удаляйте приложение без резервной копии сохранений.

Если Android запрещает и `shell cp` в `Android/data`, скрипт остановится с ошибкой. Автоматический обход ограничений прошивки/root не применяется. Свои дополнительные PAK в релизной папке должны иметь записи в локальном `SHA256SUMS.txt`; сторонние моды из папки ПК-игры не подхватываются.

## Android: ручная установка

Проверьте контрольные суммы через `Get-FileHash -Algorithm SHA256`. Ниже команды для **PowerShell**, при подключённом одном телефоне. Закройте игру. `$paks` — действительный путь данного APK (`com.votv.probe`).

```powershell
adb devices
adb install -r .\VotV-Android-Shipping-arm64.apk
# Продолжайте, только если adb install завершился Success.
adb shell am force-stop com.votv.probe
$paks = '/sdcard/Android/data/com.votv.probe/files/UE4Game/VotV/VotV/Content/Paks'
adb shell "mkdir -p '$paks' /data/local/tmp/votv-manual"

$original = 'D:\Games\WindowsNoEditor\VotV\Content\Paks\VotV-WindowsNoEditor.pak'
# APK и восемь патчей скачаны в текущую папку.
$files = @((Get-Item -LiteralPath $original)) + @(Get-ChildItem -LiteralPath . -Filter '*.pak' -File | Where-Object Name -ne 'VotV-WindowsNoEditor.pak')
foreach ($file in $files) {
    $tmp = '/data/local/tmp/votv-manual/' + $file.Name
    adb push $file.FullName $tmp
    if ($LASTEXITCODE -ne 0) { throw "push failed: $($file.Name)" }
    adb shell "cp '$tmp' '$paks/$($file.Name)'"
    if ($LASTEXITCODE -ne 0) { throw "cp failed: $($file.Name)" }
    $size = (adb shell "stat -c %s '$paks/$($file.Name)'").Trim()
    if ($size -ne [string]$file.Length) { throw "size mismatch: $($file.Name)" }
    adb shell "rm -f '$tmp'"
}
adb shell rmdir /data/local/tmp/votv-manual

# Обязательный файл запуска из того же Release; существующий файл сначала сохраните.
$phoneRoot = '/sdcard/Android/data/com.votv.probe/files/UE4Game/VotV'
$backupId = [Guid]::NewGuid().ToString('N')
adb shell "if [ -f '$phoneRoot/UE4CommandLine.txt' ]; then cp '$phoneRoot/UE4CommandLine.txt' '$phoneRoot/UE4CommandLine.txt.previous-$backupId'; fi"
if ($LASTEXITCODE -ne 0) { throw 'command line backup failed' }
adb push .\UE4CommandLine.txt /data/local/tmp/votv-commandline.txt
if ($LASTEXITCODE -ne 0) { throw 'command line push failed' }
adb shell "cp /data/local/tmp/votv-commandline.txt '$phoneRoot/UE4CommandLine.txt'"
if ($LASTEXITCODE -ne 0) { throw 'command line copy failed' }
adb shell rm -f /data/local/tmp/votv-commandline.txt
```

Копируйте весь набор: `SM5_8` дополняет `SM5_7`, а не заменяет его. Не меняйте суффиксы и имена PAK: они задают приоритет патчей. Папки `Saved/SaveGames` не трогайте.

## Русификатор на ПК

Закройте игру. Скачайте `VotV-RussianFull_99_P.pak` и скопируйте его в:

```text
<распакованная ПК-игра>\VotV\Content\Paks\VotV-RussianFull_99_P.pak
```

Запустите игру и выберите русский язык в настройках. Остальные Android-патчи и APK для этого не нужны. Для автоматической установки положите рядом `install_pc_ru.ps1` и, желательно, `SHA256SUMS.txt`:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\install_pc_ru.ps1 -PcPath 'D:\Games\WindowsNoEditor'
```

Скрипт проверяет установленную копию по SHA-256 и сохраняет предыдущий одноимённый пакет с суффиксом `.disabled`, если его содержимое отличается. Сохранения игры не затрагиваются. Удаление только этого PAK отменяет перевод. Совместимость с другими русификаторами и иными версиями оригинала отдельно не проверена.

## Состав релиза

| Файл | Назначение |
| --- | --- |
| `VotV-Android-Shipping-arm64.apk` | Android-приложение |
| `VotV-AndroidProbe_P.pak` | Базовые данные Android-порта |
| `VotV-Fix_10_P.pak`, `VotV-Fix_11_P.pak`, `VotV-Fix_12_P.pak` | Набор исправлений |
| `VotV-RenderStart_SM5_7_P.pak` | Основной пакет рендера SM5 |
| `VotV-RenderStart_SM5_8_P.pak` | Дополнительные исправления рендера и воды в обучении |
| `VotV-RussianFull_99_P.pak` | Полная русская локализация Game.locres, Android/ПК |
| `VotV-ScriptCPU_1_P.pak` | Патч скриптового выполнения |
| `install_android.ps1`, `install_android.cmd`, `install_pc_ru.ps1` | Установщики Windows |
| `SHA256SUMS.txt` | Контрольные суммы бинарников и установщиков |
| `UE4CommandLine.txt` | Существовавший файл запуска preLoad с Vulkan SM5; нужен и при ручной установке |

## Исходники и сборка

В `src/` — копия существовавших `Source/`, `Config/*.ini` и `VotV.uproject`, без оригинального контента, SDK, плагинных бинарников и тяжёлых библиотек. В `tools/Build-AndroidTouch.ps1` — адаптация локального скрипта с явными путями. В `tools/localization/` — три существовавших скрипта локализации с параметрами вместо личных абсолютных путей.

**Это не самодостаточный проект для сборки с нуля.** Для повторной сборки нужны совместимый UE 4.27, локальные заголовки/ARM64-библиотеки `CoopDeps`, используемые внешние плагины, данные и подготовленный проект. В `Source/ThirdParty` оставлен только `CoopDeps.Build.cs`; его библиотечные зависимости перечислены там. Оригинальный cooked Windows PAK сам по себе не является редактируемым Android-проектом. Свежая UBT-сборка очищенной копии в этой публикации не выполнялась.

Пример для уже подготовленного локального проекта:

```powershell
.\tools\Build-AndroidTouch.ps1 -ProjectPath 'C:\VR\Touch\VotV.uproject' -EngineRoot 'D:\UE_4.27' -AndroidSdkRoot "$env:LOCALAPPDATA\Android\Sdk" -NdkRoot "$env:LOCALAPPDATA\Android\Sdk\ndk\21.4.7075529" -JavaRoot 'C:\Path\To\JDK11'
```

Скрипт сборки не устанавливает APK на телефон и изменяет переменные среды только внутри своего процесса. Личные пути SDK и staging из копии Config удалены. Инструкции локализации: [tools/localization/README.md](tools/localization/README.md).

`.gitignore` исключает бинарники, сохранения, ключи и кэши. Git не умеет игнорировать файлы по размеру: перед коммитом и push запускайте `scripts/check_repository.ps1`, который запрещает индексируемые файлы больше 10 МиБ. Релизные бинарники хранятся только как Release assets.

## Обратная связь

Для сообщения об ошибке укажите модель телефона, Android, GPU, версию оригинальной ПК-игры, место и действия до сбоя, а также приложите скриншот/лог без личных данных. Особенно полезна проверка воды в обучении и случаев рекурсивного падения VM. Воспроизводимость и стабильность длительных сессий ещё требуют проверки.

## Авторские права

Voices of the Void, оригинальные материалы и связанные права принадлежат **mrdrnose / EternityDev** и соответствующим правообладателям. Это независимый неофициальный проект; одобрение автора не заявляется. Бесплатная доступность оригинала не означает разрешения на его перепубликацию. Мы не включаем исходный `VotV-WindowsNoEditor.pak`; BYOA не отменяет прав на содержимое модифицированных ресурсов. См. [DISCLAIMER.md](DISCLAIMER.md).

## English

Unofficial Android ARM64 / Vulkan SM5 port and full Russian Game.locres localization for Android and PC. **v0.1.0-beta is the first beta prerelease**, with the tutorial water fix (`SM5_8`) and recursive VM crash protection included in the supplied release set, awaiting feedback. Device compatibility and stability are not guaranteed. Bring your own original PC assets from [mrdrnose.itch.io/votv](https://mrdrnose.itch.io/votv); the original PC PAK is not distributed here. Download all release assets for Android, or only `VotV-RussianFull_99_P.pak` for PC. This repository and its prerelease are private.
