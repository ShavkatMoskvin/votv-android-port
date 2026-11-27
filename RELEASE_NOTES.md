# v0.1.0-beta — Первый бета-пререлиз (обновлённая автономная сборка)

**Voices of the Void (Android ARM64 / Vulkan SM5)** + **Полная русская локализация (`Game.locres`, 19 263 ключа)** для телефона и ПК.

> **Важно (BYOA):** оригинальный `VotV-WindowsNoEditor.pak` (~8,17 ГБ) в релиз не входит. Получите официальную ПК-версию самостоятельно на [mrdrnose.itch.io/votv](https://mrdrnose.itch.io/votv). Подробности — в [README.md](README.md) и [DISCLAIMER.md](DISCLAIMER.md).

## Изменения обновлённой сборки `v0.1.0-beta`

- **Установка с телефона без ПК и без ADB:**
  - `UE4CommandLine.txt` встроен внутрь `VotV-Android-Shipping-arm64.apk` (`assets/UE4CommandLine.txt`) и извлекается при старте.
  - В APK добавлен экран `VotVPhoneSetupActivity` (подключён через `DownloadShim` и `MobileTouch_UPL.xml`) для импорта `.pak` / `.zip` или папки через системный Document Picker Android с проверкой SHA-256 патчей.
  - В релиз добавлен единый архив **`VotV-Mobile-Patches.zip`** (Store-упаковка без сжатия всех 8 `.pak` патчей, ~1,35 ГБ) для удобного выбора одним файлом на телефоне.
- **Живое переключение RU ↔ EN в кастомном UI:** панели настроек телефона, экранные кнопки HUD, редактор раскладки, оверлеи (телескоп, пинпад, терминал) и кнопки/бейдж `VotV_Coop` теперь динамически подстраиваются под язык игры (`FInternationalization`), оставляя все 26 культур оригинала рабочими.
- **Включённые фиксы движка и рендера:** вода в обучении (`VotV-RenderStart_SM5_8_P.pak`), ландшафт/трава (`VotV-Fix_10..12_P.pak`), CPU-патчи (`VotV-ScriptCPU_1_P.pak`), санитайзер Adreno SPIR-V `SampleMask`, защита от бесконечной рекурсии Blueprint VM (`VmDepthGuard` в `script_gate.cpp`) и кэш `ConstantQNRT`.

## Список ассетов релиза

- `VotV-Android-Shipping-arm64.apk` — обновлённый ARM64 APK со встроенным `UE4CommandLine.txt` и экраном автономной настройки `VotVPhoneSetupActivity`
- `VotV-Mobile-Patches.zip` — все 8 `.pak` патчей одним Store-ZIP архивом для импорта с телефона
- `VotV-RenderStart_SM5_7_P.pak`, `VotV-RenderStart_SM5_8_P.pak`, `VotV-AndroidProbe_P.pak`, `VotV-Fix_10_P.pak`, `VotV-Fix_11_P.pak`, `VotV-Fix_12_P.pak`, `VotV-ScriptCPU_1_P.pak`
- `VotV-RussianFull_99_P.pak` — полная русская локализация (`Game.locres`, 19 263 ключа) для Android и ПК
- `UE4CommandLine.txt`, `SHA256SUMS.txt`, `install_android.cmd`, `install_android.ps1`, `install_pc_ru.ps1`

Все контрольные суммы зафиксированы в [`SHA256SUMS.txt`](SHA256SUMS.txt).

Репозиторий и этот пререлиз **приватные**. Доступ возможен только с правами на репозиторий.
