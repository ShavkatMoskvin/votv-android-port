# v0.1.1-beta — Game Mode, разрешения, фиксы физики/звука/неба в обучении

Неофициальный Android ARM64 / Desktop Vulkan SM5 порт Voices of the Void и русский `Game.locres` (**19 263 ключа**) для Android и ПК.

**BYOA:** получите оригинал у **mrdrnose / EternityDev**: https://mrdrnose.itch.io/votv. `VotV-WindowsNoEditor.pak` не распространяется. [Установка и ограничения](https://github.com/ShavkatMoskvin/votv-android-port#readme), [DISCLAIMER](https://github.com/ShavkatMoskvin/votv-android-port/blob/main/DISCLAIMER.md).

## Изменения APK

- **Физика ударов, взрыв/пожар/сигнализация у трансформатора и стук камней:** восстановлен `UcppInterface` (`enteredTheWater`, `exitTheWater`, `impactDamageCPP`, `impactSquishCPP`), а вместо заглушек реализованы `processPhysImpact`, `scrapingMath`, `boyoancy`, `boyoancyForce` и `getAudioComponents` по логике ПК-версии; добавлено автовосстановление 2 069 привязок `PhysMaterial` при загрузке ассетов/карт (`GeneratedPhysMaterials.inl` + `UpdatePhysicalMaterials()`).
- **Звуки воды у бассейна и мелкие звуки:** `TrimIdleAudioResources()` больше не вызывает `FreeResources(true)` / остановку для зацикленных, виртуализированных и realtime OGG-звуков (`lakeLoop`, `waterRiverLoop`), а параметры звука выровнены с ПК (`PlatformHeadroomDB=-3.0`, `AudioMaxChannels=64`, `au.SetAudioChannelCount=64`).
- **Голубое небо с облаками в обучении (`/Game/materials/basic/mat_fakeSky`):** пересобран оригинальный материал неба с движущимися облаками для Vulkan SM5 (`VotV-Fix_13_P.pak`, 48 266 байт) и встроен прямо в APK (`GeneratedSkyFixPak.inl`), поэтому **перекачивать архив патчей не нужно**.
- Исправлен вылет Vulkan (`SIGSEGV` при пересоздании Swapchain) при сворачивании/возврате из фона и запуске системной записи экрана: `r.Vulkan.DelayAcquireBackBuffer=1` применяется через `ECVF_SetByCode` до `RHIInit()`, а `Hook_vkAcquireNextImageKHR` переводит `VK_ERROR_SURFACE_LOST_KHR` в `VK_ERROR_OUT_OF_DATE_KHR`.
- Оригинальное название приложения **VotV** и оригинальная иконка игры в лаунчере вместо `VotV Probe`.
- Ненавязчивые кнопки Telegram, Boosty и Ko-fi в мастере настройки, вверху меню/паузы и в пункте «Поддержать порт».
- Android Game Mode metadata, `FLAG_KEEP_SCREEN_ON`, разрешения 720p / 1080p / 1440p / Native Max и настройки выреза `bExpandCutout`.
- Скрытие `ui_menu borders` и снятие aspect-ограничения в `FMobileAspectViewExtension::SetupViewPoint`.

## Проверки и открытые ошибки

По живым тестам на **OnePlus Pad 2 (OPD2403, Snapdragon 8 Gen 3, Adreno 750, Android 15, экран 3000×2120)** проверены Game Mode overlay, удержание экрана, переключение разрешения и полноэкранный геймплей; наблюдалось **60–74 FPS**. Это не длительный бенчмарк на всех настройках.

На **OnePlus 9RT 5G (MT2110, Snapdragon 888, Adreno 660, 8 ГБ LPDDR5, Android 14)** ранее проверена сборка `7c24d49a…`: подтверждены имя/иконка `VotV`, интерфейс проекта и **0 новых `SIGSEGV`** при двукратном сворачивании/возврате и запуске записи экрана. На устройствах с **8 ГБ физической ОЗУ** при тяжёлой нагрузке (запись экрана, фоновые приложения) Android `lowmemorykiller` всё ещё может выгрузить игру (`signal 9`), поскольку файл подкачки (RAM Expansion) не расширяет лимит памяти для буферов Vulkan; для стабильного сворачивания и записи рекомендуется **12+ ГБ физической ОЗУ**.

**Текущий APK (`3bdd781d…`) прошёл сборку (`BUILD_EXIT=0`) и бинарную проверку встроенного кода и `VotV-Fix_13_P.pak`, но живая проверка именно этого билда на телефоне/планшете ещё предстоит** (OPD2403 / MT2110 / RMX5011).

APK: **67 594 411 байт**, SHA-256:

```text
3bdd781dcd6105eef981faafbcba0d459bc232b988b66611ccf4bcebdc7ae759
```

Патчи относительно предыдущего комплекта не менялись (новый фикс неба `VotV-Fix_13_P.pak` встроен прямо в APK). Если восемь PAK уже совпадают по SHA-256, достаточно обновить APK поверх установленного приложения. Не удаляйте приложение ради обновления: сначала сохраните собственные данные.

## 15 файлов

- `VotV-Android-Shipping-arm64.apk`
- `VotV-Mobile-Patches.zip` — те же восемь PAK одним ZIP (1 355 328 746 байт)
- `VotV-AndroidProbe_P.pak`
- `VotV-Fix_10_P.pak`, `VotV-Fix_11_P.pak`, `VotV-Fix_12_P.pak`
- `VotV-RenderStart_SM5_7_P.pak`, `VotV-RenderStart_SM5_8_P.pak`
- `VotV-RussianFull_99_P.pak`
- `VotV-ScriptCPU_1_P.pak`
- `UE4CommandLine.txt`, `SHA256SUMS.txt`
- `install_android.ps1`, `install_android.cmd`, `install_pc_ru.ps1`

Контрольные суммы всех 14 остальных файлов — в `SHA256SUMS.txt`. При установке с телефона скачайте APK и ZIP; через ADB — APK, восемь PAK, конфиг, манифест и установщики. Встроенный загрузчик патчей обращается к `v0.1.0-beta`, где те же PAK; APK берите из этого релиза.

GitHub не назначает prerelease как `/releases/latest`, поэтому используйте прямую ссылку: https://github.com/ShavkatMoskvin/votv-android-port/releases/tag/v0.1.1-beta.

## Ссылки проекта и добровольная поддержка

Обновления: https://t.me/votv_android_ru
Boosty: https://boosty.to/votv_android_port_ru
Ko-fi: https://ko-fi.com/votvandroidru

Страницы добровольной поддержки труда по портированию и локализации: https://boosty.to/votv_android_port_ru / https://ko-fi.com/votvandroidru. Игра, APK и чужие ресурсы не продаются; скачивание не зависит от доната. Готовность приёма платежей пока не подтверждена: она зависит от завершения верификации и подключения выплат автором.
BYOA: оригинальные ресурсы получите самостоятельно у mrdrnose / EternityDev: https://mrdrnose.itch.io/votv.
