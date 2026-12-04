# v0.1.2-beta — Снижение пика ОЗУ, фиксы ARM Mali и перехватчик вылетов

Неофициальный Android ARM64 / Desktop Vulkan SM5 порт Voices of the Void и русский `Game.locres` (**19 263 ключа**) для Android и ПК.

**BYOA:** получите оригинал у **mrdrnose / EternityDev**: https://mrdrnose.itch.io/votv. `VotV-WindowsNoEditor.pak` не распространяется. [Установка и ограничения](https://github.com/ShavkatMoskvin/votv-android-port#readme), [DISCLAIMER](https://github.com/ShavkatMoskvin/votv-android-port/blob/main/DISCLAIMER.md).

## Как обновиться

**Патчи `.pak` не менялись.** Если игра уже установлена с комплектом патчей `v0.1.0-beta` / `v0.1.1-beta`, **достаточно скачать `VotV-Android-Shipping-arm64.apk` из этого релиза и установить поверх** — удалять приложение не нужно, все `.pak` и сохранения останутся на месте.

Для чистой установки с нуля: скачайте `VotV-Android-Shipping-arm64.apk` из этого релиза, а архив патчей `VotV-Mobile-Patches.zip` (8 `.pak`) — из [релиза v0.1.1-beta](https://github.com/ShavkatMoskvin/votv-android-port/releases/tag/v0.1.1-beta) (или через встроенный загрузчик патчей внутри приложения, который тянет те же 8 `.pak` из `v0.1.0-beta`).

## Изменения APK (v0.1.2-beta)

- **Снижение пика ОЗУ до главного меню (~1,5–2,0 ГБ вместо ~2,5–2,7 ГБ):**
  - Добавлен lossless `PhysicsDiskCache` с CRC32-проверкой (`Saved/PhysicsCache/PhysXCache_v1.bin`): неактивные PhysX-меши каталога (~228 MiB) временно выгружаются на диск на `preLoad` / `menu` и бесшовно восстанавливаются при входе на карту.
  - Отключена синхронная компиляция ~3 100 шейдеров при старте (`r.CreateShadersOnLoad=0`, `r.ShaderPipelineCache.Enabled=0`), уменьшены `PakCacheMaxBlockMemory=16` и `r.Vulkan.DSetCacheTargetSetsPerPool=4096`.
  - Временное ограничение пула текстур на этапе загрузки и меню (`128 MiB` на `<=6 ГБ` / `160 MiB` на `8+ ГБ`) с автоматическим возвратом к полному качеству текстур на карте (`420 / 512 MiB` на `8+ ГБ`, `200 MiB` на `<=6 ГБ`).
- **Фиксы запуска на ARM Mali (MediaTek Dimensity и др.) и слабых Adreno:**
  - Перехватчики SPIR-V / PSO / Vulkan-барьеров (`InstallMobileVulkanPsoDiag`) теперь ставятся на фазе `EDelayedRegisterRunPhase::ShaderTypesReady` — сразу после `RHIInit()`, ещё до `CompileGlobalShaderMap` и инициализации Slate.
  - Упреждающая санитизация PSO: отключение `depthBoundsTestEnable` + `VK_DYNAMIC_STATE_DEPTH_BOUNDS` при `!GSupportsDepthBoundsTest`, `polygonMode = FILL`, `alphaToOneEnable = VK_FALSE`, фолбэк при отказе `dualSrcBlend` даже для `attachmentCount == 1`.
  - Упреждающая перепись конфликтного `SampleMask` (Input+Output) в `Hook_vkCreateShaderModule` на не-Qualcomm GPU и защита `vkCmdPipelineBarrier` для всех вендоров GPU.
- **Автоопределение железа и ОЗУ:**
  - Профиль памяти и графики подбирается автоматически по модели SoC/GPU и объёму ОЗУ (`<=6 ГБ` / `8 ГБ` / `12+ ГБ`); ручной тумблер «Экономия ОЗУ» убран, в настройках отображаются характеристики устройства и кнопка «Сброс (Авто)».
- **Отправка диагностического лога (включая вылеты ДО меню / чёрный экран):**
  - Async-signal-safe обработчик нативных крашей (`SIGSEGV / SIGABRT / SIGBUS / SIGFPE / SIGILL`) ставится до `RHIInit()` и фиксирует этап загрузки (`VotV_EarlyBoot.txt`), сигнал, библиотеку (`.so`), смещение и `ApplicationExitInfo` Android.
  - Если прошлый запуск упал **до главного меню**, при следующем запуске движок ставится на паузу и автоматически открывается стартовое окно с красным баннером и кнопкой **«Отправить лог вылета разработчику»** (копирует отчёт, сохраняет `Saved/VotV_DiagReport.txt` и открывает системное меню «Поделиться»).
  - В настройках внутри игры также добавлена кнопка **«Отправить лог»** (включает текущую сессию и сохранённый отчёт о прошлом вылете/LMK).

## Живая проверка на устройстве

Проверено на **OnePlus 9RT 5G (MT2110, Snapdragon 888, Adreno 660, 8 ГБ LPDDR5, Android 14)** на финальном APK `f94ac471…`:
- `PhysicsDiskCache` открылся без ошибок, выгрузил `2 420` неактивных мешей (`228 MiB`) на диск при загрузке и без единой ошибки CRC восстановил `1 890` мешей на карте `Untitled_1`.
- Пик RSS до Омеги снизился до **`1 990 MiB`** (`preLoad` устоялся на **`1 565 MiB`**), меню — **`1 630 MiB`** (пик с иконками **`2 159 MiB`** против `2 542 MiB` ранее), в игре `Untitled_1` через 2 минуты — **`1 602 MiB`** при полном пуле текстур `420 MiB`.
- Проверены ранние хуки Vulkan (`ShaderTypesReady`), возврат из фона (`SURFACE_LOST → OUT_OF_DATE`), запись `VotV_EarlyBoot.txt` (`STAGE=GAME_LOADED`) и экспорт лога из настроек (`2 721` символ).

Проверка на **ARM Mali (MediaTek)**, слабых **Adreno 610** и физических устройствах с **6 ГБ ОЗУ** продолжается с помощью встроенного сборщика логов.

## Файлы этого релиза

APK: **67 671 826 байт** (64,54 МиБ), SHA-256:

```text
f94ac4713c4f9fa27242e890ed212b9ab3fe4edf4fb6bd39e930ee90dc543f74
```

- `VotV-Android-Shipping-arm64.apk` — актуальный APK (v0.1.2-beta)
- `UE4CommandLine.txt` — обновлённая командная строка (`-PakCacheMaxBlockMemory=16`)
- `SHA256SUMS.txt` — контрольные суммы всех файлов комплекта
- `install_android.ps1`, `install_android.cmd`, `install_pc_ru.ps1` — скрипты установки через ADB и ПК-русификатор

Неизменившиеся 8 `.pak` файлов и единый архив `VotV-Mobile-Patches.zip` (1 355 328 746 байт) доступны в [релизе v0.1.1-beta](https://github.com/ShavkatMoskvin/votv-android-port/releases/tag/v0.1.1-beta) и [v0.1.0-beta](https://github.com/ShavkatMoskvin/votv-android-port/releases/tag/v0.1.0-beta).

GitHub не назначает prerelease как `/releases/latest`, поэтому используйте прямую ссылку: https://github.com/ShavkatMoskvin/votv-android-port/releases/tag/v0.1.2-beta.

## Ссылки проекта и добровольная поддержка

Обновления: https://t.me/votv_android_ru
Boosty: https://boosty.to/votv_android_port_ru
Ko-fi: https://ko-fi.com/votvandroidru

BYOA: оригинальные ресурсы получите самостоятельно у mrdrnose / EternityDev: https://mrdrnose.itch.io/votv.
