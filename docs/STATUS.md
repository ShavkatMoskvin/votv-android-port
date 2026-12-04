# Состояние на 04.12.2026
- [x] Синхронизированы актуальные Source/Config (`PhysicsDiskCache`, `MobileDeviceDiagnostics`, `ShaderTypesReady` Vulkan PSO/SPIR-V хуки для ARM Mali и Adreno, автоопределение железа, перехватчик вылетов до меню в `VotVPhoneSetupActivity.java`, `UE4CommandLine.txt`).
- [x] Размер и SHA-256 актуального APK (`v0.1.2-beta`): 67 671 826 байт, `f94ac4713c4f9fa27242e890ed212b9ab3fe4edf4fb6bd39e930ee90dc543f74`.
- [x] Живая проверка `v0.1.2-beta` на OnePlus 9RT 5G (MT2110, Adreno 660, 8 ГБ, Android 14): `PhysicsDiskCache` выгрузил `2 420` мешей (`228 MiB`) на диск и восстановил `1 890` мешей на `Untitled_1` без ошибок; пик RSS до Омеги `1 990 MiB`, `preLoad` `1 565 MiB`, `menu` `1 630 MiB` (пик `2 159 MiB`), `Untitled_1` t120 `1 602 MiB` (`pool=420 MiB`); ранние хуки Vulkan, возврат из фона и экспорт лога подтверждены.
- [x] BYOA и DISCLAIMER актуальны; личные пути и email отсутствуют.
- [ ] Проверка на физических устройствах с 6 ГБ ОЗУ, ARM Mali (MediaTek Dimensity) и Adreno 610 (сбор логов через встроенный перехватчик).
- [ ] RMX5011 (Adreno 830) и OPD2403: повторный тест актуальной сборки.
- [ ] Новая сборка очищенной Git-копии (без внешних плагинов/бинарников ThirdParty), длительный прогон и мультиплеер не проверены.
