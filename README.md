# Flipper apps by Data Diver

Три открытых приложения для Flipper Zero: одна игра и два инструмента защиты. Всё только читает и слушает: ничего не передаёт, не эмулирует и не записывает на чужие карты.

> ⚖️ Используйте только со своими картами, брелоками и машиной. Чтение чужих карт и вмешательство в чужой эфир без разрешения владельца может быть незаконным.

| Приложение | Что делает | Раздел |
| --- | --- | --- |
| 🐉 **Rune Keeper** | Игра. Растите дракона на рунах: прикладывайте свои NFC-карты и брелоки 125 кГц, куйте руны, кормите дракона и охотьтесь на монстров барона. | Games |
| 🪪 **Card Insight** | Приложите свою карту и узнайте простыми словами, что она о себе рассказывает и насколько легко её скопировать. | NFC |
| 📡 **Jam Watch** | Предупреждает, если рядом глушат частоты автомобильных брелоков (315 / 433 / 868 МГц). | Sub-GHz |

![Rune Keeper](docs/rune_keeper_preview.png)

## 🐉 Rune Keeper
- **Яйцо → Детёныш → Дрейк → Дракон → Старейшина.** Дракон растёт по мере того, как вы кормите его рунами.
- **Руны из ваших карт.** NFC даёт Лёд, Бурю или Свет, брелок 125 кГц даёт Огонь или Землю. Каждая карта рождает одну руну в день, а редкость меняется каждый день.
- **Охота.** Ловите момент удара (OK), уворачивайтесь по сигналу «!!» (вниз), копите дыхание дракона (вверх). Каждый пятый этаж — босс, Змей барона.
- **Приватность.** Номер карты не сохраняется, только солёный 32-битный хеш, чтобы помнить, что карту уже прикладывали сегодня.

## 🪪 Card Insight
Определяет тип карты и объясняет риски: MIFARE Classic (старое шифрование Crypto1, проверка заводских ключей на первых секторах), Ultralight / NTAG, DESFire, MIFARE Plus, банковские и другие смарт-карты, ISO 15693, а также брелоки 125 кГц (EM4100, HID и другие). Показывает, меняется ли UID при каждом касании (защита от слежки) или он постоянный.

Для MIFARE Classic приложение пробует только четыре общеизвестных заводских ключа на двух первых секторах. Оно ничего не перебирает, не читает содержимое секторов и ничего не сохраняет.

`<` `>` переключают NFC и 125 кГц, `OK` сканирует заново.

## 📡 Jam Watch
Постоянно замеряет уровень сигнала. Короткое нажатие чужого брелока — это просто «Activity». Если частота забита **без перерыва больше 3 секунд**, срабатывает тревога **JAMMING!** со звуком и вибрацией. Так угонщики мешают машине закрыться.

`OK` включает и выключает автоперебор частот, `<` `>` выбирают частоту вручную, `↑` `↓` выключают звук.

## Установка
1. Скачайте `.fap` из папки [releases](releases).
2. Через qFlipper скопируйте его на SD-карту Флиппера в `apps/Games`, `apps/NFC` или `apps/Sub-GHz`.
3. Откройте приложение: Apps → нужный раздел.

Собрано под официальную прошивку (API 88.2, прошивка 1.5.x). Проверено на настоящем Flipper Zero с прошивкой Unleashed (unlshd-081): все три приложения запускаются и работают с реальными картами.

## Сборка из исходников
```
pip install ufbt
cd rune_keeper
ufbt          # сборка
ufbt launch   # сборка и запуск на подключённом Флиппере
```

---

## English

Three open-source Flipper Zero apps: a game and two defensive tools. All of them only read or listen. They never transmit, emulate or write to anyone's cards.

> ⚖️ Use only with your own cards, fobs and car.

- 🐉 **Rune Keeper**: raise a dragon (egg → elder) on runes forged from your own NFC cards and 125 kHz fobs. Timing-based hunts, a boss every 5th floor. Only a salted hash of the card ID is stored.
- 🪪 **Card Insight**: tap your card and see in plain words what it reveals and how easy it is to clone (Crypto1, factory keys, random vs fixed UID, 125 kHz tags). For MIFARE Classic it only tries four well-known factory keys on the first two sectors: no brute force, no sector dumps, nothing is stored.
- 📡 **Jam Watch**: receive-only RSSI monitor for 315/433/868 MHz that alarms when the band stays flooded for more than 3 seconds, which is a typical sign of a car-key jammer.

Install: copy the `.fap` from [releases](releases) to your Flipper's SD card with qFlipper. Built for the official firmware (API 88.2). Tested on a real Flipper Zero running Unleashed (unlshd-081).

MIT License · [Data Diver](https://github.com/datadiver-ru)
