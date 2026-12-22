# AotR Access

Мод доступности для Age of the Ring: незрячие играют в стратегию по «Властелину Колец» с экранным диктором, с клавиатуры, без мыши.

English version below.

## Версия игры

- Мод работает с Age of the Ring 10.1.1, её сейчас даёт официальный установщик вместе с обновлением в лаунчере. Место установки прежнее, папка rotwk.
- На 10.1.1 проверены в игре запуск, меню и схватка: сканер, выделение, стройка, режим команд.
- Кампания и «Война Кольца» проверены в игре на прошлой версии, 10.0.2. На 10.1.1 они в игре ещё не проверены. Подсказки миссий в версии мода 0.2.0 составлены по картам 10.0.2, поэтому в нескольких миссиях могут расходиться с новыми заданиями.

## Ссылки для скачивания

- Сама игра Age of the Ring, официальный установщик (standalone): [https://ageofthering.net/download](https://ageofthering.net/download). Около 20 ГБ. Бесплатно, оригинальная «Битва за Средиземье» не нужна: она уже внутри.
- Запасная ссылка на тот же установщик: [страница Age of the Ring Standalone на ModDB](https://www.moddb.com/mods/the-horse-lords-a-total-modification-for-bfme/downloads/age-of-the-ring-version-90).
- Мод доступности AotR Access: [раздел Releases](https://github.com/blindadventurer/AgeOfTheRingAccess/releases).

## Что это

- Age of the Ring — бесплатная игра на основе «Властелин Колец: Битва за Средиземье 2 — Под знаменем Короля-чародея»: сюжетная кампания, схватки на картах и пошаговая «Война Кольца».
- AotR Access подключается к игре и озвучивает её через экранный диктор с помощью библиотеки Prism. Проверено с NVDA.
- Слова самого мода пока только на русском. Тексты игры (названия, меню, задания) звучат на английском, как на экране. Английский язык мода в планах.
- Это тестовая версия. О проблемах пишите во вкладке [Issues](https://github.com/blindadventurer/AgeOfTheRingAccess/issues).

## Что уже умеет

- Меню: главное меню, кампании, схватка, настройки, сохранения, диалоги. Быстрый старт схватки и «Войны Кольца» по шагам.
- Помощник миссии (F1): говорит, что делать сейчас, и предлагает готовые ответы: идти по маршруту, идти с боем, захватить флаг, подобрать предмет, применить умение, отвести раненого героя. Выбрали ответ, мод отдаёт приказ сам.
- Сканер: что вокруг, с расстоянием и направлением, по категориям: свои, цели, чужие, союзники, нейтральные. Называет здоровье раненых и повреждённых.
- Задания кампании: по каждому открытому заданию звучит один текущий шаг. Подсказки без спойлеров: только куда идти и что делать.
- Маршруты: отряд идёт к цели по дорогам карты; если проход закрыт, мод сначала ведёт туда, где он открывается.
- Приказы без мыши: идти, атаковать, идти с боем, захватить здание, умная атака всем войском.
- Режим команд: умения, найм, улучшения, стройка, книга заклинаний, магазин заклинаний. Говорит, сколько ждать перезарядки.
- Стройка: проверка места по правилам самой игры и поиск ближайшего подходящего.
- Сводки боя: какие враги рядом, сколько их и где.
- «Война Кольца»: карта, армии, постройки, найм, ходы врага и помощник, который задаёт вопросы по ходу и сам отдаёт приказы.
- Меню тренировки для одиночной игры: деньги, командные очки, бессмертие своих отрядов, осада волнами, вечная скрытность, облегчённые испытания.

## Что проверено, а что нет

- Незрячий игрок прошёл с модом большую часть кампании «Властелин Колец» и дошёл до миссии «Пеларгир».
- Подсказки для миссий после неё подготовлены по файлам игры, но в игре не проверены.
- В «Войне Кольца» проверены ходы, найм, стройка, движение армий и бои в реальном времени. Автобой после помощника может сбить игру: выбирайте бой вручную и сохраняйтесь.
- Сетевая игра не проверялась.

## Установка

1. Скачайте AotRAccess-Setup.exe из раздела [Releases](https://github.com/blindadventurer/AgeOfTheRingAccess/releases) и закройте игру.
2. Запустите его. Windows может предупредить о неизвестном издателе: выберите «Подробнее», затем «Выполнить в любом случае». Согласитесь на права администратора: они нужны для записи в папку игры.
3. Установщик сам найдёт игру и предложит установить мод. Нажмите Enter: он скачает последнюю версию и поставит её.
4. Запустите игру через лаунчер Age of the Ring. При запуске вы услышите «AotR Access загружен».

Запустите тот же файл ещё раз, чтобы обновить мод, удалить его или собрать журналы. Если после обновления игры мод молчит, тоже запустите установщик ещё раз.

### Установка вручную

1. Скачайте архив AotRAccess из раздела Releases.
2. Закройте игру.
3. Найдите папку игры. В ней есть папка rotwk, например: F:\games\AgeoftheRing\rotwk.
4. Распакуйте архив прямо в папку rotwk. В ней появятся файл winmm.dll и папка scripts. Если ставите поверх старой версии мода, согласитесь на замену файлов.
5. Запустите игру через лаунчер Age of the Ring.
6. При запуске вы услышите «AotR Access загружен».

## Удаление

Запустите AotRAccess-Setup.exe и выберите «Удалить мод». Вручную: удалите из папки rotwk файл winmm.dll, файл scripts\AotRAccess.asi и папку scripts\AotRAccess.

## Клавиши

Буквы указаны для русской раскладки, в скобках та же клавиша в английской.

### В меню

- Стрелки: двигаться по пунктам. В списке буква переводит к строке на эту букву.
- Tab и Shift+Tab: следующая и предыдущая группа пунктов.
- Home и End: первый и последний пункт группы.
- Enter: нажать.
- Э (апостроф): быстрый старт на экране схватки и «Войны Кольца».

### Помощник миссии

- F1: включить и выключить.
- Page Down и Page Up: советы, а после выбора совета — ответы.
- End: открыть ответы на совет, затем выбрать ответ.
- Home: повторить совет; в ответах — вернуться к советам.
- Shift+Home: чего ждёт игра.

### Сканер

- Page Down и Page Up: следующий и предыдущий объект.
- Ctrl+Page Down и Ctrl+Page Up: категория.
- Shift+Page Down и Shift+Page Up: подкатегория: все, герои, войска, постройки. В целях: «сейчас», затем подробные списки по заданиям.
- End и Shift+End: подраздел построек или войск.
- Home: повторить.
- Shift+Home: что это за объект, а на цели миссии — чего игра ещё ждёт.
- Ю (точка): выделить объект.

### Приказы и бой

- Q: выделить всё войско.
- Ctrl+End: приказ на объект: идти, атаковать, войти, захватить.
- Alt+End: идти к объекту с боем.
- Ctrl+Shift+End: маршрут к цели.
- Ctrl+Home: камера к объекту.
- Б (запятая): сводка о врагах рядом.
- Alt+Б: умная атака: каждый отряд бьёт врага, против которого он сильнее.
- Shift+Б: атаковать ближайшего врага выбранного рода войск.
- Ctrl+Б: выбрать род войск для этой атаки.
- Ctrl+Shift+Б: включить и выключить автоматические сводки о врагах.
- Ctrl+Shift+Home: сводка угроз.
- Enter и Backspace: левый и правый щелчок в центре экрана.
- Равно и минус: камера ближе и дальше.

### Состояние и тексты

- Ъ (правая квадратная скобка): что выделено: здоровье, ранг, враги рядом.
- Х (левая квадратная скобка): деньги, командные очки, отсчёты миссии.
- Ж (точка с запятой): прошлые надписи с экрана, с Shift — более новые.
- Ctrl+Ъ: читать реплики персонажей вслух или нет.

### Режим команд

- Э (апостроф): включить и выключить.
- Page Down и Page Up: кнопки.
- Ctrl+Page Down и Ctrl+Page Up: следующий выделенный отряд или герой, затем книга заклинаний.
- End: нажать. Если умению нужна цель, выберите её Page Down и нажмите End ещё раз.
- Ctrl+End: применить умение сразу к ближайшей подходящей цели.
- Shift+End: автоприменение умения.
- Shift+Home: описание.

### Стройка

После выбора здания в режиме команд выйдите из режима клавишей Э:

- End: какое здание ставится и можно ли строить в центре экрана.
- Enter: поставить; если в центре нельзя, мод сам найдёт ближайшее место.
- Shift+End: место с лучшим доходом для добывающего здания.

### Карта «Войны Кольца»

- Б (запятая): помощник. Page Down — вопросы и ответы, End — выбрать, Shift+Home — почему.
- Page Down и Page Up: строки списка, с Ctrl — другой список.
- End: действие с регионом или героем.
- Shift+Home: подробности о регионе.
- Shift+End: казна и ход.
- Ctrl+End: закончить ход.
- Э (апостроф): кнопки карты; в ответах помощника — назад.

### Прочее

- Ctrl+Shift+F9: меню тренировки. Page Down — пункты, End — применить.
- Ctrl+Shift+F7 дважды: перенести выделенных к объекту сканера, если герой застрял.

## Как сообщить об ошибке

1. Запустите AotRAccess-Setup.exe и выберите «Собрать журналы для сообщения об ошибке». Игру закрывать не обязательно.
2. В папке «Загрузки» появится один zip-файл: журнал мода, журналы лаунчера и игры, последние дампы вылетов, версии игры и мода. Он сразу копируется, поэтому в чате или письме достаточно нажать Ctrl+V.
3. Напишите, что вы делали и что пошло не так, и пришлите файл нам или приложите его во вкладке [Issues](https://github.com/blindadventurer/AgeOfTheRingAccess/issues).

Установщик сам ничего не отправляет. Имя пользователя Windows в текстовых файлах скрыто, но в дампах вылетов оно может встретиться. Сохранения в файл не входят.

Журнал самого мода лежит в rotwk\scripts\AotRAccess.log.

## Сборка из исходников

- Нужен Visual Studio с инструментами C++ для x86.
- build.ps1 собирает загрузчик build\AotRAccess.asi и ядро build\AotRAccessCore.dll.
- tools\installer: исходник установщика, его сборка и проверка.
- deploy.ps1 собирает и копирует мод в игру. Путь к игре записан в начале файла.
- make_release.ps1 -Version X собирает архив релиза и установщик в папку release.
- Папка tools: скрипты на Python, которые читают карты и файлы игры и готовят данные в папке data.
- NOTEBOOK.md: рабочий журнал проекта. В нём есть спойлеры.

## Лицензия

MIT, см. LICENSE. Prism распространяется по лицензии MPL-2.0, Ultimate ASI Loader по лицензии MIT.

Age of the Ring принадлежит команде Age of the Ring. «Битва за Средиземье 2» принадлежит Electronic Arts. Этот проект с ними не связан.

---

# AotR Access (English)

An accessibility mod for Age of the Ring: blind players play the Lord of the Rings strategy game with a screen reader and a keyboard, without a mouse.

## Game version

- The mod works with Age of the Ring 10.1.1, which the official installer and the launcher's update give you now. It still goes into the rotwk folder.
- Tested in play on 10.1.1: start, menus and skirmish (scanner, selection, building, command mode).
- The campaign and War of the Ring were tested in play on the previous version, 10.0.2. They have not been tested in play on 10.1.1 yet. The mission hints in mod version 0.2.0 were made from the 10.0.2 maps, so in a few missions they may not match the new objectives.

## Downloads

- The game, official standalone installer: [https://ageofthering.net/download](https://ageofthering.net/download). About 20 GB, free; the original Battle for Middle-earth games are not needed.
- The same installer on ModDB: [Age of the Ring Standalone](https://www.moddb.com/mods/the-horse-lords-a-total-modification-for-bfme/downloads/age-of-the-ring-version-90).
- The accessibility mod: [Releases](https://github.com/blindadventurer/AgeOfTheRingAccess/releases).

## What it is

- Age of the Ring is a free game built on The Battle for Middle-earth II: The Rise of the Witch-king: a story campaign, skirmishes and the turn-based War of the Ring.
- AotR Access hooks into the game and speaks it through your screen reader with the Prism library. Tested with NVDA.
- The mod's own words are in Russian only for now; the game's texts are read in English. English speech is planned.
- This is a test version. Please report problems in [Issues](https://github.com/blindadventurer/AgeOfTheRingAccess/issues).

## Features

- Menus, saves and dialogs read aloud, with a step-by-step quick start for skirmish and War of the Ring.
- Mission assistant (F1): says what to do now and offers answers it carries out itself: walk the route, fight on the way, capture a flag, take an item, use an ability, pull back a wounded hero.
- Object scanner by category, with distance, direction and health.
- One current step for each open campaign objective, without spoilers.
- Routes along the map's roads, through the place that opens a closed way first.
- Orders without the mouse: move, attack, attack-move, capture, smart attack with the whole army.
- Command mode: abilities, recruiting, upgrades, building, spell book and spell store, with recharge times.
- Building placement checked by the game's own rules.
- Battle reports: which enemies are near, how many and where.
- War of the Ring map with an assistant that asks questions and gives the orders.
- Single-player training menu: money, command points, immortal own units, siege waves, eternal stealth, eased trials.

## Tested and untested

- A blind player has played most of the Lord of the Rings campaign with the mod and reached the Pelargir mission. Hints for later missions were made from the game's files and are not tested in play.
- In War of the Ring, turns, recruiting, building, army moves and real-time battles are tested. Auto-resolve from the assistant can upset the game: fight in real time and save often.
- Online play is not tested.

## Install

1. Download AotRAccess-Setup.exe from [Releases](https://github.com/blindadventurer/AgeOfTheRingAccess/releases) and close the game.
2. Run it. If Windows warns about an unknown publisher, choose More info, then Run anyway, and allow administrator rights (it writes into the game folder).
3. It finds the game and offers to install the mod; press Enter and it downloads the newest version.
4. Start the game through the Age of the Ring launcher. You hear "AotR Access загружен" at start.

Run the same file again to update or remove the mod or to collect the logs, and also when the mod falls silent after a game update.

By hand:

1. Download the AotRAccess archive from Releases and close the game.
2. Find the game folder with the rotwk folder inside, for example F:\games\AgeoftheRing\rotwk.
3. Extract the archive straight into rotwk: winmm.dll and a scripts folder appear there. Over an older version of the mod, agree to replace the files.
4. Start the game through the Age of the Ring launcher. You hear "AotR Access загружен" at start.

## Uninstall

Run AotRAccess-Setup.exe and choose Remove the mod, or delete winmm.dll, scripts\AotRAccess.asi and the scripts\AotRAccess folder from rotwk.

## Main keys (US layout)

- Menus: arrows, Tab for the next group, Enter to press, apostrophe for the quick start.
- F1: mission assistant. Page Down/Up: advice or answers, End: choose, Home: repeat or back, Shift+Home: what the game waits for.
- Page Down/Up: scanner objects; with Ctrl: category; with Shift: subcategory. Home: repeat, Shift+Home: describe, period: select.
- Q: select the whole army.
- Ctrl+End: order to the object. Alt+End: attack-move. Ctrl+Shift+End: route to the objective. Ctrl+Home: camera there.
- Comma: enemies near. Alt+comma: smart attack. Shift+comma: attack the nearest. Ctrl+comma: choose the enemy type.
- Right bracket: the selection. Left bracket: money, command points, countdowns. Semicolon: earlier on-screen texts.
- Apostrophe: command mode. Page Down/Up: buttons, End: press, Ctrl+End: quick cast, Ctrl+Page Down/Up: next selected unit, then the spell book.
- Enter and Backspace: left and right click at the screen centre. Equals and minus: camera closer and farther.
- War of the Ring map: comma: assistant, Shift+End: treasury and turn, Ctrl+End: end the turn.
- Ctrl+Shift+F9: training menu.

## Bug reports

Run AotRAccess-Setup.exe and choose "Collect logs for a bug report" (the game may stay open). One zip appears in Downloads with the mod's, launcher's and game's logs, the newest crash dumps and the versions; it is copied too, so Ctrl+V puts it into a chat or letter. Say what you did and what went wrong. The installer sends nothing itself. Your Windows user name is masked in the text files but may appear in crash dumps. Saves are not included. The mod's own log is rotwk\scripts\AotRAccess.log.

## Building

Visual Studio with the x86 C++ tools. build.ps1 builds the loader build\AotRAccess.asi and the core build\AotRAccessCore.dll, deploy.ps1 builds and copies into the game (game path at the top), make_release.ps1 -Version X makes the release archive and the installer (tools\installer). tools\ holds Python scripts that read the game's maps and files and produce data\. NOTEBOOK.md is the project's working log and holds spoilers.

## Licence

MIT, see LICENSE. Prism is MPL-2.0, Ultimate ASI Loader is MIT. Age of the Ring belongs to the Age of the Ring team, The Battle for Middle-earth II to Electronic Arts; this project is not affiliated with either.
