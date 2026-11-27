# Состояние на 27.11.2026
- [x] Приватный GitHub: https://github.com/ShavkatMoskvin/votv-android-port (`private=true`) и пререлиз `v0.1.0-beta`.
- [x] В репо добавлена полная хронология многоэтапной разработки порта (`docs/PROGRESS.md` и обновлённый `README.md`), синхронизированы актуальные исходники `VotV_Mobile` и `VotV_Coop`.
- [x] Пересобран `VotV-Android-Shipping-arm64.apk` (`67 376 356` байт): встроен `assets/UE4CommandLine.txt`, подключён автономный установщик `VotVPhoneSetupActivity` через UPL `DownloadShim` (подтверждено `dexdump`), добавлено динамическое двуязычие RU/EN в `VotV_Mobile` и `VotV_Coop` (подтверждено в `libUE4.so`).
- [x] Полная локализация `VotV-RussianFull_99_P.pak` (`19 263` ключа в `Game.locres`, версия 3) проверена `UnrealPak -Test`, совпадает по SHA-256 на ПК и Android.
- [ ] Физический телефон отсоединён по USB на финальной итерации: живой прогон нового `VotVPhoneSetupActivity` и визуальная проверка переключения языка на новом APK ждут теста на устройстве.
- [ ] Водный фикс `SM5_8` и защита рекурсии VM (`VmDepthGuard`) включены в комплект и ждут расширенного бета-фидбэка.
