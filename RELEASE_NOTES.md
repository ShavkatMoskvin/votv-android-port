# v0.1.1-beta — Game Mode, разрешения и настройки полного экрана

Неофициальный Android ARM64 / Desktop Vulkan SM5 порт Voices of the Void и русский `Game.locres` (**19 263 ключа**) для Android и ПК.

**BYOA:** получите оригинал у **mrdrnose / EternityDev**: https://mrdrnose.itch.io/votv. `VotV-WindowsNoEditor.pak` не распространяется. [Установка и ограничения](https://github.com/ShavkatMoskvin/votv-android-port#readme), [DISCLAIMER](https://github.com/ShavkatMoskvin/votv-android-port/blob/main/DISCLAIMER.md).

## Изменения APK

- В обновлённый APK этого же тега добавлены ненавязчивые кнопки Telegram, Boosty и Ko-fi: в мастере настройки, вверху главного меню/паузы и предпоследний пункт «Поддержать порт».
- Android Game Mode metadata и удержание экрана `FLAG_KEEP_SCREEN_ON`.
- Разрешения 720p / 1080p / 1440p / Native Max и настройки выреза `bExpandCutout`.
- Скомпилировано скрытие `ui_menu borders` и снятие aspect-ограничения в `FMobileAspectViewExtension::SetupViewPoint`.
- Сохранены встроенный SAF-установщик, сенсорное управление, RU/EN мобильный UI, Adreno SampleMask sanitizer и защита Blueprint VM.

## Проверки и открытые ошибки

По живым тестам владельца на OnePlus Pad OPD2403 (Android 15, экран 3000×2120) проверены Game Mode overlay, удержание экрана, переключение разрешения и полноэкранный геймплей; наблюдалось 60–74 FPS. Это не длительный бенчмарк на всех настройках.

Финальный фикс рамок меню/камеры скомпилирован (`BUILD_EXIT=0` по результату сборки владельца), **но именно этот APK ещё ждёт проверки на устройстве**. На RMX5011 остаётся вылет при возврате из фона (`SIGSEGV`, Adreno `vkCmdPipelineBarrier`); `DelayAcquireBackBuffer=1` не подтверждён повторным тестом. Длительная игра и мультиплеер не проверены для финального билда.

APK: **67 390 454 байт**, SHA-256:

```text
0f1b32d197f5ebbd79ceee6bef4106a9e646004acd914b5f67b96fc9054230d3
```

Патчи относительно предыдущего комплекта не менялись. Если восемь PAK уже совпадают по SHA-256, достаточно обновить APK поверх установленного приложения. Не удаляйте приложение ради обновления: сначала сохраните собственные данные.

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
