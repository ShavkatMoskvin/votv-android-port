<p align="center">
  <img src="assets/cover_banner.png" alt="Voices of the Void — Unofficial Android ARM64 Port & Russian Localization" width="100%" />
</p>

# Voices of the Void — Android ARM64 (Vulkan SM5) & Full Russian Localization

Неофициальный порт **Voices of the Void** (`a09n` / `0.9.0`) для **Android ARM64 (Desktop Vulkan SM5)** и полный пакет русской локализации `Game.locres` (**19 263** ключа) для **Android** и **ПК**.

> **Приватный бета-репозиторий (`v0.1.0-beta`) · Bring Your Own Assets (BYOA)**  
> Оригинальный игровой архив `VotV-WindowsNoEditor.pak` (~8,17 ГБ) **не распространяется** в репозитории и релизах. Скачайте официальную ПК-версию самостоятельно с [mrdrnose.itch.io/votv](https://mrdrnose.itch.io/votv).

---

## Что нового в актуальной сборке `v0.1.0-beta`

- **Установка полностью с телефона (без ПК и без ADB):** внутри APK добавлен нативный экран первоначальной настройки `VotVPhoneSetupActivity` и встроен стартовый `assets/UE4CommandLine.txt` для Vulkan SM5. Пользователь может выбрать `VotV-WindowsNoEditor.pak` и патчи (включая единый архив `VotV-Mobile-Patches.zip` или папку `Download/`) напрямую через системный файловый пикер Android — приложение само копирует их в защищённую директорию `/Android/data/com.votv.probe/...`.
- **Динамическое переключение языка (RU ↔ EN и все 26 культур оригинала):** `VotV-RussianFull_99_P.pak` переопределяет только `ru/Game.locres`, сохраняя остальные языки оригинала. Кастомные настройки телефона (`MobileTouchSettings`), кнопки HUD, редактор раскладки, оверлеи (телескоп, пинпад, терминал) и кнопки/бейдж мультиплеера `VotV_Coop` автоматически подстраиваются под текущий язык игры (`FInternationalization::GetCurrentLanguage()`).
- **Вода в обучении (`SM5_8`) и защита от рекурсивного краша VM:** в комплект включены `VotV-RenderStart_SM5_8_P.pak` (восстановление `MP_OPACITY`/`MP_OPACITY_MASK` на воде и дочерних MIC) и `VmDepthGuard` в `script_gate.cpp` (прерывание бесконечной Blueprint-рекурсии на глубине `>= 144`).

---

## Краткая история разработки (весь контекст порта)

Подробная инженерная хронология по всем этапам доступна в отдельном документе **[docs/PROGRESS.md](docs/PROGRESS.md)**:

1. **Этап 1 — Реверс-инжиниринг ПК `a09n` и нативные контракты UE 4.27:** разбор `42 941` записей оригинального PAK, восстановление функций `/Script/VotV.bpCodeLib` (`returnMeshTemplateData`, `weightedRandomV2`) и `RHIManager::EGraphicsRHI` из PE-бинарника, интеграция модулей `VotV`, `VotV_Mobile`, `MSC_Record`, `NativeFunctionLibrary`, `RyRuntime`, `HLSLMaterialRuntime`.
2. **Этап 2 — Адаптация cooked-ресурсов через `RenderHost`:** пересборка текстур и материалов под Android, подстановка **378** встроенных текстур (включая карты освещения `tutorial3_BuiltData`) в `/Game/__AndroidPayloads/...` с корректной блокировкой `BulkData`, включение плагина `Water` для устранения стартового вылета `WorldGridMaterial`, перенос `LowEntry` Delay-цепочек и сборка Runtime-шрифтов с кириллицей (`DroidSansFallback`, `FSEX300`).
3. **Этап 3 — Переход на Desktop Vulkan SM5 (`SM5_2` → `SM5_7`) и Adreno SPIR-V фикс:** отказ от NoDBuf ES3.1 Forward ради поддержки `SceneTexture:WorldNormal` и оригинальных DBuffer-декалей; закрытие global shader / Engine material / `ArmV7=False` блокеров; перенос раннего фиксированного пула текстур (`320 MB`) до `RHIInit`; поточный кэш `ConstantQNRT` (`MobileSignalCache`); санитайзер `MobileVulkanSpirvFix.h` против конфликта `Input + Output SampleMask` на Qualcomm Adreno.
4. **Этап 4 — Управление, настройки графики и защита производительности:** настраиваемый плавающий/фиксированный джойстик с авто-бегом, редактор раскладки HUD, коррекция координат наведения (`MobileHoverFix`), живые настройки графики и разрешения 3D внутри меню `ui_settings_C`, адаптивное троттлинг-бюджетирование (`MobileWorldBudget`), атомарная запись сохранений (`MobileSaveCommit`), байткод-патчи CPU (`VotV-ScriptCPU_1_P.pak`) и исправление `AssetFolder` / иконок инвентаря.
5. **Этап 5 — `VotV_Coop`, `SM5_8`, полная локализация и автономный APK:** интеграция мультиплеерного модуля с `VmDepthGuard`, фикс воды и скайбокса `SM5_8` (+ ландшафт `Fix_10`–`Fix_12`), полная русификация `19 263` ключей и встроенный установщик `VotVPhoneSetupActivity`.

---

## Живые кадры с устройства (предыдущие запуски на телефоне)

| Окружение и трава | Главное меню (RU) | Настройки игры | Инвентарь и иконки |
| :---: | :---: | :---: | :---: |
| ![Трава и окружение](assets/screenshots/phone_v6_3_grass_final.png) | ![Главное меню](assets/screenshots/v66_after_menu_btn.png) | ![Настройки](assets/screenshots/v66_menu_ready.png) | ![Инвентарь](assets/screenshots/phone_v6_5_inv1.png) |

---

## Установка на Android

Требования: **Android 8.0+ (API 26+)**, **ARM64 (`arm64-v8a`)**, GPU с поддержкой **Vulkan SM5**, ~**18 ГБ свободного места** при первом копировании базового архива (~8,17 ГБ).

### Вариант А — только с телефона (без ПК и без ADB)

1. На телефоне скачайте официальную ПК-версию с [mrdrnose.itch.io/votv](https://mrdrnose.itch.io/votv) и распакуйте её в `Download` (например, через ZArchiver), чтобы получить `VotV-WindowsNoEditor.pak`.
2. Установите `VotV-Android-Shipping-arm64.apk` и скачайте **`VotV-Mobile-Patches.zip`** (либо все 8 `.pak` файлов по отдельности) в `Download`.
3. Запустите **VotV Probe** на телефоне. При первом старте откроется встроенный экран **`VotVPhoneSetupActivity`** (`DownloadShim` запускает его автоматически, если файлов ещё нет):
   - выберите `VotV-Mobile-Patches.zip` (или отдельные `.pak`) и оригинальный `VotV-WindowsNoEditor.pak` кнопкой **1** (или укажите распакованную папку кнопкой **2**);
   - либо используйте кнопку **3** для докачки патчей по HTTPS (при открытом доступе к релизу);
   - дождитесь зеленого статуса `[OK]` и нажмите **Запустить игру** (`UE4CommandLine.txt` разворачивается из APK автоматически).

### Вариант Б — с ПК через ADB

1. Скачайте релиз целиком (`VotV-Android-Shipping-arm64.apk`, 8 `.pak` файлов, `UE4CommandLine.txt`, `SHA256SUMS.txt`, `install_android.cmd`, `install_android.ps1`) в одну папку.
2. Подключите телефон по USB с включённой отладкой и запустите `install_android.cmd`, указав путь к распакованной ПК-игре (или `VotV-WindowsNoEditor.pak`).
3. Скрипт проверит SHA-256, свободное место и перенесёт файлы на устройство.

---

## Полный русский перевод на ПК (`VotV-RussianFull_99_P.pak`)

1. Закройте игру.
2. Запустите `install_pc_ru.ps1` и укажите папку ПК-игры (либо вручную скопируйте `VotV-RussianFull_99_P.pak` в `VotV\Content\Paks\`).
3. Запустите игру и выберите **Русский** в настройках языка. Ваши сохранения в `Saved\SaveGames` не затрагиваются.

---

## Состав релиза и статус проверок

- Полный список файлов и актуальные контрольные суммы: **[SHA256SUMS.txt](SHA256SUMS.txt)**.
- Подробные заметки о релизе: **[RELEASE_NOTES.md](RELEASE_NOTES.md)** и правовое уведомление **[DISCLAIMER.md](DISCLAIMER.md)**.
- **Что проверено после последнего редактирования:** пересборка `VotV-Android-Shipping-arm64.apk` (`ANDROID_TOUCH_BUILD_EXIT=0`), наличие `assets/UE4CommandLine.txt` и классов `DownloadShim -> VotVPhoneSetupActivity` в `classes2.dex` (`dexdump`), наличие RU/EN-строк в скомпилированном `lib/arm64-v8a/libUE4.so`, валидация `VotV-RussianFull_99_P.pak` (`19 263` ключа, `UnrealPak -Test`) и чистота Git-репозитория.
- **Что требует проверки на физическом устройстве:** установка и живой запуск обновлённого APK с экраном `VotVPhoneSetupActivity` и проверкой живого переключения языка на телефоне (физическое устройство в момент финальной пересборки было отключено по USB).
