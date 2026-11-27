# Хронология и архитектура разработки порта Voices of the Void (Android ARM64 / Vulkan SM5)

Этот документ фиксирует реальный ход многонедельной разработки порта `Voices of the Void` (`a09n`, версия оригинала `0.9.0`) под Android ARM64: от первичного разбора ПК-контейнера `VotV-WindowsNoEditor.pak` и восстановления нативных контрактов до перехода на Desktop Vulkan SM5, мобильного ввода, защиты памяти/VM, полной локализации и автономного установщика в APK.

---

## Этап 1. Реверс-инжиниринг ПК-версии, нативные контракты и основа UE 4.27 (24–28 октября 2026)

1. **Инвентаризация оригинального контента (`a09n` / `0.9.0`)**:
   - Исследован базовый контейнер `VotV-WindowsNoEditor.pak`: **42 941** запись в индексе (`19 429` `.uasset`, `264` `.umap`, `19 693` `.uexp`).
   - Из конфигурации оригинала зафиксированы точки входа: `GameDefaultMap=/Game/maps/preLoad`, `GlobalDefaultGameMode=/Game/main/mainGamemode.mainGamemode_C`, `GameInstanceClass=/Game/main/mainGameInstance.mainGameInstance_C`.
   - По import-таблицам стартовых ассетов выявлены 26 нативных пакетов зависимостей (`/Script/VotV`, `/Script/MSC_Record`, `/Script/RHIManager`, `/Script/LowEntry*`, `/Script/RealTimeImport`, `/Script/VictoryBPLibrary`, `/Script/AudioSynesthesia`, `/Script/NavigationSystem`, `/Script/PhysicsCore` и др.).

2. **Восстановление нативных контрактов из бинарника `VotV-Win64-Shipping.exe`**:
   - В исходном пространстве имён `/Script/VotV` подтверждены и восстановлены по структурам `FFunctionParams` / `FPropertyParamsBase` и секции `.text`:
     - `UbpCodeLib::returnMeshTemplateData(int32 indexer, FString& rstring)` (метаданные RVA `0x1128150`, тело RVA `0x1123DF0`);
     - `UbpCodeLib::weightedRandomV2(TArray<float> weights, int32& index)` (метаданные RVA `0x1128390`, тело RVA `0x11276A0`).
   - Восстановлены значения перечисления `RHIManager::EGraphicsRHI` (`RHI_DX11=0`, `RHI_DX12=1`, `RHI_VULKAN=2`) и базовые объявления классов модуля `MSC_Record` (`ABaseRecord`, `ARecordCameraManager`, `ACamera2D`).
   - В проекте развёрнуты C++ модули `VotV_Mobile`, `VotV_Coop`, `VotV`, `MSC_Record`, `NativeFunctionLibrary`, `RyRuntime`, `HLSLMaterialRuntime`, `VotVAssetTools` (tooling) и подключены сторонние зависимости.

3. **Геометрия ландшафта и сцены меню**:
   - Отработана проверка геометрии на базе исходных heightmaps (`94` компонента ландшафта, `164` соседние пары граней) и инстансинга (`23 497` сосен в одном `HISM` без дублирования отдельных акторов).

---

## Этап 2. Пакетная адаптация Cooked-контента под Android (3–12 ноября 2026)

1. **Проблема несовместимости Windows-шейдеров и BulkData2**:
   - Обычные cooked Windows `.uasset`-пакеты сохраняют логику Blueprint, но их GPU-данные и шейдеры не запускаются напрямую на Android.
   - Построен изолированный конвейер в `RenderHost` (`UE 4.27`): извлечение исходных текстур, параметров MIC и прешейдеров -> пересборка/перекомпиляция в `RenderHost` -> Android cook (`Cook-AndroidRender.ps1`) -> упаковка патчей с сохранением оригинальных `/Game/...` путей.
   - Реализована система **`/Game/__AndroidPayloads/...` + `embedded-textures.json`** (`378` записей): встроенные текстуры внутри чужих пакетов (например, `40` карт освещения внутри `tutorial3_BuiltData` и текстуры внутри mesh-пакетов) подставляются в mip-данные исходных `Texture2D` в рантайме через безопасную блокировку `BulkData.Lock(LOCK_READ_ONLY)`.

2. **Стартовые блокеры ранних запусков**:
   - Включён плагин `Water` в `RenderHost` с полным (не-итеративным) cook базовых шейдеров движка для закрытия вылета `WorldGridMaterial missing TWaterVertexFactory<false>`.
   - Восстановлены 6 `LowEntry` Delay-функций (`DelayFrames`) в нативном коде для корректного возврата Blueprint-коллбэков `Update Season`, `updateLandscapeVT` и `backroomsPass`.
   - Собраны мобильные Runtime-шрифты для `font_ui` (`ShareTechMono` + fallback `DroidSansFallback` с покрытием кириллицы 66/66) и `font_terminal` (`FSEX300`), а также 3D/UI материалы рамок, неба, диссолва фигур у автоматов (`mat_voidDissolve_sk`) и декалей.

---

## Этап 3. Переход на Desktop Vulkan SM5 и санитизация Adreno SPIR-V (13–18 ноября 2026)

Профиль Mobile Forward (`NoDBuf`) ограничивал `SceneTexture:WorldNormal` и оригинальные DBuffer-декали грязи и не совпадал с рендером ПК. Было принято решение перевести порт на **Desktop Vulkan SM5** (`-vulkan -detectvulkan`, `bSupportsVulkanSM5=True`, `r.ForwardShading=0`, `r.DBuffer=1`, `r.DistanceFields=0`, `r.MobileMSAA=1`).

| Итерация | Ключевое изменение / причина | Результат |
|---|---|---|
| `SM5_2` | Первый кандидат с `bSupportsVulkanSM5=True` | Остановка в `VerifyGlobalShaders` на `TCompositeObjectDistanceFieldsCS` (`r.DistanceFields=0` отсутствовал в ini/DPCVars) |
| `SM5_3` | Добавлен `r.DistanceFields=False` в конфиг и командную строку | Прошёл global shaders; остановка на отсутствующих Engine-материалах (`MAT_LevelColorationLitLightmapUV`) |
| `SM5_4` | Полный closure `162` Engine/Plugin-ресурсов + исправление `bBuildForArmV7=False` | Первый выход через `preLoad` -> меню -> `BeginPlay` карты `Untitled_1`; зафиксирован foreground `LOW_MEMORY` |
| `SM5_5` | Перенос `PoolSize=320`, `UseFixedPoolSize=1`, `PoolSizeVRAMPercentage=0` до `RHIInit` | Подтверждён стартовый пул `320 MB`; выявлен пиковый расход кэша сигналов `UConstantQNRT` |
| `SM5_6` | Восстановление `20` startup-материалов и всего семейства камер-фильтров `pp_camEffect*` | Полноценные пост-эффекты и устранение пустых шейдеров на старте |
| **`SM5_7`** | Консолидированный базовый графический пакет (`1.23 GB`, `23 889` записей) | Рабочая база текстур, материалов, шрифтов и ландшафта Vulkan SM5 |

Параллельно в нативном модуле `VotV_Mobile`:
- **`MobileVulkanSpirvFix.h` + `MobileVulkanPsoDiag.cpp`**: перехват `vkCreateShaderModule` / `vkCmdPipelineBarrier` через `VulkanDynamicAPI` для очистки конфликтующих декораций `Input + Output BuiltIn SampleMask` в SPIR-V (исправляет `VK_ERROR_UNKNOWN` в `vkCreateGraphicsPipelines` на драйверах Qualcomm Adreno).
- **`MobileSignalCache.cpp`**: поточный lossless-кэш для `UConstantQNRT` с выгрузкой декодированных буферов на накопитель и ограничением резидентного пула (~8 МБ).
- **`VotV_Mobile.cpp` (PhysX & Retainer)**: ленивый ремап `PhysXPC -> PhysXGeneric` на `UBodySetup`, обход desktop-эффектов `URetainerBox` (`MOBILE_STARTUP_WARNING_DIRECT_UI`) и исправление Windows-путей в `AssetFolder` на путь в `Saved/` для корректного отображения иконок (`propRenderer` / `texs_GAMEINST`).

---

## Этап 4. Мобильное управление, графика, оптимизация FPS и стабильность (18–24 ноября 2026)

1. **Сенсорное управление и интерфейс (`MobileTouchInput.*`, `MobileVirtualJoystick.h`)**:
   - Настраиваемый виртуальный джойстик с выбором режима (**Фиксированный / Плавающий** под пальцем в левой половине экрана), регулировкой размера, мёртвой зоны, непрозрачности и авто-бегом при упоре вперёд.
   - Полноценный редактор раскладки с перетаскиванием и сохранением координат джойстика и каждой кнопки (`MobileTouchSettings.cfg`), горячим баром `img_slot_0..9` и опциональными доп. кнопками (`Alt / Q / C / СКМ / Ввод`).
   - `MobileHoverFix.cpp`: точная синхронизация Slate/Viewport курсора под letterbox и DPI мобильного экрана, чтобы подсказки наведения и перетаскивание инвентаря совпадали с касаниями.
   - Специализированные оверлеи для терминалов (`MobileTerminalKeyboard.h`), пинпадов (`MobilePinpadOverlay.h`) и телескопа (`MobileTelescopeOverlay.h`).

2. **Реальные настройки графики внутри меню игры (`MobileTouchSettings.cpp`, `MobileGraphicsBudget.cpp`)**:
   - Встроены в штатный виджет `ui_settings_C` (`VerticalBox_3` и `EA_graphics`) через `UNativeWidgetHost` с наследованием стиля шрифтов и ползунков самой игры.
   - Реализованы рабочие профили (`Минимум`, `Баланс`, `Оригинал`, `Из настроек игры`, `Свои`), слайдер «Разрешение 3D» с отображением реального разрешения в пикселях, переключатели теней, дальности, травы, эффектов, детализации, сглаживания (`FXAA / TAA / MSAA`), лимита FPS (`24–120`), автоэкспозиции, разрешения порталов и гаммы.

3. **Защита CPU, памяти и сохранений**:
   - **`MobileWorldBudget.cpp`**: адаптивное троттлинг-бюджетирование далёких `WidgetComponent`, `SceneCaptureComponent2D`, локальных источников света, скелетных анимаций, неактивных коллизий (`CrowbarBudget`) и задач `RecastNavMesh` (`votv.MobileNavJobs`).
   - **`MobileSaveCommit.cpp`**: атомарная запись сохранений через временный файл `.pending-*`, `Flush(true)` и POSIX `rename()`.
   - **`VotV-ScriptCPU_1_P.pak`**: точечные байткод-патчи оригинальных Blueprint-скриптов `directionalWind` (замена деления на `SafeDivide`) и `NewBlueprint11` (`SphereOverlapActors` -> защита пустого массива перед `Array_Get(0)`).

---

## Этап 5. Вода в обучении (`SM5_8`), кооператив + защита VM, локализация и установка без ПК (24–27 ноября 2026)

1. **`VotV-RenderStart_SM5_8_P.pak` и точечные патчи `Fix_10`–`Fix_12`**:
   - Исправлен рендер воды в обучении (`inst_frozenWater`) и прозрачных/маскированных материалов: восстановлены пины `MP_OPACITY` / `MP_OPACITY_MASK` у 9 opaque-мастеров с BlendMode-переопределением у дочерних MIC (`ue_apply_sm5_8_fixes.py`).
   - Исправлена видимость травы и ландшафта (`AndroidWeight_visibility` в `mat_landscape` / `MobileLandscape`, патч `VotV-Fix_12_P.pak`), дым (`VotV-Fix_10_P.pak`) и границы рамок/неба (`VotV-Fix_11_P.pak`, цельный скайбокс `space2` `8192×4096`).

2. **Модуль `VotV_Coop` и защита от рекурсии VM (`script_gate.cpp`)**:
   - Интегрирован кооперативный модуль с сетевым транспортом, синхронизацией сессии/чата/игроков/инвентаря и мобильной панелью.
   - В `ue_wrap/core/script_gate.cpp` добавлен потоковый счётчик глубины `VmDepthGuard`: диагностическое предупреждение при глубине вызовов Blueprint VM `>= 112` и безопасное прерывание бесконечной рекурсии (`RECURSION_GUARD`) на глубине `>= 144` (предотвращает переполнение стека и вылет при циклах виджетов/скриптов).

3. **Полная русская локализация (`19 263` ключа) и живое переключение языка**:
   - Собран пакет `VotV-RussianFull_99_P.pak` (`19 263 / 19 263` ключей в `VotV/Content/Localization/Game/ru/Game.locres`, подходит для Android и ПК), не затрагивающий остальные 25 языков оригинала.
   - Настроечные панели `VotV_Mobile`, HUD-кнопки, редактор раскладки, оверлеи и кнопки/бейдж `VotV_Coop` динамически переключаются между RU и EN при смене языка игры в настройках `ui_langs` (`FInternationalization::Get().GetCurrentLanguage()`).

4. **Автономная установка прямо на телефоне (`VotVPhoneSetupActivity.java`)**:
   - `UE4CommandLine.txt` (конфигурация Vulkan SM5) встроен внутрь APK (`assets/UE4CommandLine.txt`) и разворачивается при запуске автоматически.
   - Переопределён `DownloadShim` через `MobileTouch_UPL.xml`: если на телефоне ещё нет `VotV-WindowsNoEditor.pak` или обязательных патчей, APK открывает встроенный экран настройки с импортом `.pak` / `.zip` через системный Android Document Picker и проверкой SHA-256 — без подключения к ПК и без ADB.
