# Звук

Сделано 2026-12-24 (AUDIO-MIX), ветка `feat/water`. Владелец — `cpp/src/core/vivid_audio.{h,cpp}`.

## Шины

```
Master <- Music, Voice, Interface, World <- Effects, Ambience
```

| Шина | Что туда идёт | По умолчанию |
|---|---|---|
| Music | музыка | 70 |
| Voice | речь | 100 |
| Interface | меню, уведомления | 80 |
| Effects | что делает кто-то: удары, заклинания, шаги, обвалы | 100 |
| Ambience | что звучит само: вода, ветер, дождь | 80 |

- **Новый звук всегда идёт в шину из `vivid_audio.h`, никогда прямо в Master или World.** Иначе у него нет громкости. `water_smoke.gd` проверяет это на главной сцене.
- **Новая категория — одна строка таблицы `CHANNELS`:** из неё берутся шина, ползунок и ключ `settings.cfg [sound]`. Потом пересобрать `default_bus_layout.tres`: `Godot_console.exe --headless --path game -s res://tests/make_bus_layout.gd -- settings=user://bus_layout.cfg`.
- **World** — всё, что слышно ушами персонажа. Под водой глушится целиком (фильтр 600 Гц), музыка и меню — нет.
- На Master стоит жёсткий ограничитель: сумма звуков не хрипит.
- Ползунок: `10·log2(x)` дБ. Громкость на слух удваивается каждые 10 дБ (закон Стивенса, по памяти), поэтому половина ползунка звучит вдвое тише.
- «Play in the background» выключает звук, когда окно не в фокусе.

Набор категорий — по [Xbox Accessibility Guideline 105](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/105); шины — [AudioServer](https://docs.godotengine.org/en/4.5/classes/class_audioserver.html). Числа по умолчанию свои. У Music, Voice и Interface пока нет ни одного звука, ползунки ждут их.
