# VotV Android Port + Full RU Localization

Unofficial **Voices of the Void** Android ARM64 port using **UE 4.27 / Desktop Vulkan SM5**, with Russian `Game.locres` localization for Android and PC. **Beta; requires your own original PC assets.** Original game: **mrdrnose / EternityDev**.

**[Download v0.1.2-beta](https://github.com/ShavkatMoskvin/votv-android-port/releases/tag/v0.1.2-beta)** · **[Original game](https://mrdrnose.itch.io/votv)** · **[Telegram-канал](https://t.me/votv_android_ru)** · **[Disclaimer](DISCLAIMER.md)** · **[Release notes](RELEASE_NOTES.md)**

Репозиторий публичный. Используйте прямую ссылку на тег: GitHub исключает prerelease из `/releases/latest`.

> **BYOA — Bring Your Own Assets.** Оригинальный `VotV-WindowsNoEditor.pak` (~8,17 ГБ) здесь не распространяется. Получите ПК-версию у автора на [itch.io](https://mrdrnose.itch.io/votv). Это неофициальный проект; одобрение mrdrnose / EternityDev не заявляется. Патчи и перевод не дают права на чужой контент.

## Что входит

- Android ARM64 APK, сенсорный джойстик, экранные кнопки, редактор раскладки и отдельные оверлеи для терминала, пинпада и телескопа.
- Физика ударов, плавучести и звуковые события: восстановлены события `UcppInterface` и функции `processPhysImpact` / `boyoancy` / `scrapingMath` / `getAudioComponents` (включая срабатывание взрыва/пожара у трансформатора и звуки ударов), плюс автоматическое восстановление **2 069** привязок `PhysMaterial` при загрузке ассетов и карт.
- Аудио и небо в обучении: `TrimIdleAudioResources()` сохраняет зацикленные, виртуализированные и realtime OGG-волны (звуки бассейна и реки не обрываются), параметры звука выровнены с ПК (`PlatformHeadroomDB=-3.0`, `AudioMaxChannels=64`), а пересобранный `/Game/materials/basic/mat_fakeSky` (голубое небо с облаками) встроен прямо в APK через `GeneratedSkyFixPak.inl` (`VotV-Fix_13_P.pak`, 48 266 байт) — перекачивать `VotV-Mobile-Patches.zip` не требуется.
- Desktop Vulkan SM5: ранняя установка хуков SPIR-V / PSO / барьеров на фазе `ShaderTypesReady` (до `CompileGlobalShaderMap` и Slate), санитизация `SampleMask` / `depthBounds` / `dualSrcBlend` для Adreno и ARM Mali, пакет воды `SM5_8`, исправления ландшафта/иконок и защита глубины Blueprint VM `VmDepthGuard`.
- Оптимизация пика ОЗУ и диагностика: lossless `PhysicsDiskCache` (выгрузка ~228 MiB неактивной физики на диск до входа на карту), `r.CreateShadersOnLoad=0`, автоопределение железа/ОЗУ, кнопка «Отправить лог» в настройках и автоматический перехватчик вылетов до меню с красным баннером отправки лога на стартовом экране.
- Встроенный установщик через системный Android Document Picker (SAF): импорт собственного PAK и ZIP с патчами без ПК и ручного доступа к `Android/data`.
- Android Game Mode metadata, `FLAG_KEEP_SCREEN_ON`, разрешение **720p / 1080p / 1440p / Native Max**, настройки выреза и соотношения сторон.
- Оригинальное имя приложения **VotV** и оригинальная иконка спутниковой тарелки вместо `VotV Probe`.
- Исправление вылета Vulkan `SIGSEGV` при сворачивании/возврате и запуске записи экрана (`r.Vulkan.DelayAcquireBackBuffer=1` через `ECVF_SetByCode` + маппинг `VK_ERROR_SURFACE_LOST_KHR -> VK_ERROR_OUT_OF_DATE_KHR` в `Hook_vkAcquireNextImageKHR`).
- Ненавязчивые ссылки Telegram, Boosty и Ko-fi в мастере первичной настройки, вверху главного меню/паузы и в предпоследнем пункте «Поддержать порт». Поддержка добровольная и не открывает платный доступ к игре.
- Русский `Game.locres`: **19 263 ключа**, один `VotV-RussianFull_99_P.pak` для Android и ПК. Полнота относится к таблице локализации; это не заявление о переводе всех текстур, озвучки и любого текста вне неё.

## Проверено и что ещё открыто

По предоставленному владельцем результату живых тестов на **OnePlus Pad 2 (OPD2403, Snapdragon 8 Gen 3, Adreno 750, Android 15, экран 3000×2120)** проверены Game Mode overlay, удержание экрана, переключение разрешения и полноэкранный геймплей. В этих запусках наблюдалось **60–74 FPS**; это отдельные наблюдения, а не длительный бенчмарк на каждом разрешении и не обещание скорости на других устройствах.

На **OnePlus 9RT 5G (MT2110, Snapdragon 888, Adreno 660, 8 ГБ LPDDR5, Android 14)** ранее проверена сборка `7c24d49a…`: подтверждены имя/иконка `VotV`, кнопки проекта в меню и мастере настройки, запуск меню/карты (23–30 FPS) и **0 новых `SIGSEGV`** при двукратном сворачивании/возврате из фона и запуске системной записи экрана.

Актуальный APK **v0.1.2-beta**: **67 671 826 байт** (64,54 МиБ). SHA-256:

```text
f94ac4713c4f9fa27242e890ed212b9ab3fe4edf4fb6bd39e930ee90dc543f74
```

Проверено на **OnePlus 9RT 5G (MT2110, Snapdragon 888, Adreno 660, 8 ГБ LPDDR5, Android 14)**: `PhysicsDiskCache` выгрузил `2 420` неактивных мешей (`228 MiB`) на диск на `preLoad`/`menu` и восстановил `1 890` мешей на карте `Untitled_1` без ошибок; пик RSS до Омеги снизился до **`1 990 MiB`** (`preLoad` `1 565 MiB`), меню — **`1 630 MiB`** (пик с иконками `2 159 MiB` против `2 542 MiB` ранее), в игре через 2 минуты — **`1 602 MiB`** (`pool=420 MiB`). Проверены хуки `ShaderTypesReady`, возврат из фона (`SURFACE_LOST → OUT_OF_DATE`), запись `VotV_EarlyBoot.txt` и экспорт лога из настроек (`2 721` символ).

Ограничения памяти и открытые проверки: проверка на физических устройствах с **6 ГБ ОЗУ**, **ARM Mali (MediaTek)** и слабых **Adreno 610** продолжается (при вылете до меню встроенный баннер позволяет сразу отправить лог). Для комфортной игры со сворачиванием и записью экрана по-прежнему рекомендуется **8–12+ ГБ физической ОЗУ**. Повторная живая проверка на **OnePlus Pad 2 (OPD2403)** и **Realme GT 7 Pro (RMX5011, Adreno 830)** ещё не проводилась. Длительная стабильность и мультиплеер не подтверждены.

## Кадры с устройства

Это кадры предыдущих запусков, не доказательство проверки финального APK `f94ac471…`.

![Полноэкранный геймплей на планшете, предыдущий запуск](assets/screenshots/tablet_fullscreen_gameplay.png)

| Меню на русском | Инвентарь и сенсорные кнопки |
| --- | --- |
| ![Меню, предыдущий запуск](assets/screenshots/v66_after_menu_btn.png) | ![Инвентарь, предыдущий запуск](assets/screenshots/phone_v6_5_inv1.png) |

## Установка на Android

Нужно **Android 8.0+ (API 26), ARM64 userspace и совместимый GPU/драйвер с Vulkan SM5**. Наличие обычного Vulkan само по себе не гарантирует совместимость. При первоначальном копировании ориентируйтесь на **~18 ГБ временно свободного места**, плюс место для скачанного архива оригинала и его распаковки. Целевая база этого комплекта — `a09n`; совместимость с произвольной более новой ПК-версией не гарантируется.

1. Получите официальную ПК-версию с [itch.io](https://mrdrnose.itch.io/votv), распакуйте её на телефоне и найдите `VotV-WindowsNoEditor.pak`.
2. В [релизе v0.1.2-beta](https://github.com/ShavkatMoskvin/votv-android-port/releases/tag/v0.1.2-beta) скачайте актуальный `VotV-Android-Shipping-arm64.apk`, а для чистой установки — также `VotV-Mobile-Patches.zip` (**1 355 328 746 байт**, около 1,26 ГиБ) из [v0.1.1-beta](https://github.com/ShavkatMoskvin/votv-android-port/releases/tag/v0.1.1-beta). ZIP с патчами распаковывать не нужно. Проверьте хеши по [SHA256SUMS.txt](SHA256SUMS.txt).
3. Установите APK, откройте **VotV** и в мастере выберите собственный оригинальный PAK и ZIP с патчами через системный выбор файлов. Дождитесь `[OK]` и нажмите «Запустить игру».

Альтернатива с ПК: скачайте APK, все восемь `.pak`, `UE4CommandLine.txt`, `SHA256SUMS.txt`, `install_android.cmd` и `install_android.ps1` в одну папку. Подключите устройство с разрешённой USB-отладкой и запустите `install_android.cmd`, указав путь к собственному оригиналу. Скрипт проверяет контрольные суммы и свободное место.

Если предыдущий комплект патчей (`v0.1.0-beta` / `v0.1.1-beta`) уже установлен, для обновления достаточно установить новый `VotV-Android-Shipping-arm64.apk` поверх — удалять игру и перекачивать `.pak` не нужно. Актуальный APK скачивайте по прямой ссылке на **v0.1.2-beta**.

## Русификатор для ПК

1. Закройте игру и сохраните собственную резервную копию сохранений.
2. Скачайте `VotV-RussianFull_99_P.pak` из релиза и положите его в `VotV\Content\Paks\`, либо используйте `install_pc_ru.ps1` из того же релиза.
3. В игре выберите «Русский». Для удаления перевода уберите только добавленный PAK.

Установщик не редактирует `Saved\SaveGames`. Одновременно используемые сторонние переводы могут конфликтовать; версия оригинала должна соответствовать базе пакета.

## Исходники и сборка

`src/Source`, `src/Config` и `src/VotV.uproject` — очищенная копия рабочего проекта. Пути SDK/NDK/JDK и staging удалены из INI. Бинарные зависимости `Source/ThirdParty` исключены; оставлены `CoopDeps.Build.cs` и [пояснение](src/Source/ThirdParty/README.md).

Это **не самодостаточная сборка из чистого clone**: UE 4.27, соответствующие Android toolchain, недостающие зависимости, плагины (в том числе `Plugins/VotV` с `bpCodeLib`) и контент нужно получить отдельно на их исходных условиях. Успешная новая UBT-сборка именно опубликованной очищенной копии не заявляется. Инженерная история: [docs/PROGRESS.md](docs/PROGRESS.md), краткое состояние: [docs/STATUS.md](docs/STATUS.md).

## Обратная связь и поддержка

Баги: [GitHub Issues](https://github.com/ShavkatMoskvin/votv-android-port/issues). Укажите модель, Android, GPU/драйвер, версию оригинала, хеш APK, карту, разрешение, действия и лог без личных данных. Не прикладывайте оригинальный PAK, сохранения, пароли или ключи.

Обновления: [Telegram-канал](https://t.me/votv_android_ru). Добровольная поддержка труда по портированию, оптимизации и локализации: [Boosty](https://boosty.to/votv_android_port_ru) / [Ko-fi](https://ko-fi.com/votvandroidru). **Игра, APK и контент mrdrnose не продаются; доступ к релизам не зависит от доната.** Готовность приёма платежей пока не подтверждена: она зависит от завершения верификации и подключения выплат автором.
