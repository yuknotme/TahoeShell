# Строки интерфейса без английского перевода (docs/architecture.md → «Язык интерфейса»).
#   python tools/i18n/strings.py            — список русских строк из src/ и config/menus, которых нет в config/lang/en.json
#   python tools/i18n/strings.py --unused   — ещё и строки таблицы, которых больше нет в коде
# Соседние литералы (L"..." L"...") склеиваются, как их склеит компилятор. Журнал (TLOG), проверки и служебные строки
# не считаются; русские падежи дат и формы множественного числа — тоже (их английский вид собирает код).
import io, json, os, re, sys

sys.stdout.reconfigure(encoding="utf-8")
sys.stderr.reconfigure(encoding="utf-8")
ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
CYR = re.compile("[Ѐ-ӿ]")
SKIP_FILES = {"SelfTest.cpp", "PrefsSelfTest.cpp", "PrefsClickAll.cpp", "PrefsVerify.cpp", "HangReport.cpp", "Specimen.cpp",
              "Autostart.cpp", "DateText.cpp",
              # окна и «программы» для проверок (заголовки и пункты чужого меню — не строки интерфейса)
              "TestTrayApp.cpp", "GenieLab.cpp", "ForeignWindow.cpp", "TestWindowApp.cpp",
              # таблицы имён для поиска Spotlight на обоих языках (по ним находят, в интерфейсе не показываются)
              "SystemSearch.cpp", "Converter.cpp",
              # «Скрыть личное»: имена и слова адресов (по ним ищут, не показываются); ошибки записи экрана — только журнал
              "PrivacyScan.cpp", "ScreenRecorder.cpp"}
SKIP_CALLS = ("TLOG", "LOGF", "sandboxBlocks", "fwprintf", "OutputDebugString")
# Не переводятся: русские падежи дат, формы множественного числа, подстроки поиска, ключи мест (lang::trc)
SKIP = {"января", "февраля", "марта", "апреля", "мая", "июня", "июля", "августа", "сентября", "октября", "ноября", "декабря",
        "янв.", "февр.", "мар.", "апр.", "июн.", "июл.", "авг.", "сент.", "окт.", "нояб.", "дек.",
        " г., ", " г. в ", " в ", "d MMM yyyy 'г.'", "минута", "минуты", "минут", "час", "часа", "часов",
        "объект", "объекта", "объектов", "приложен.", "удален", "сброс", "лицензи", "производ", "эконом", "аеёиоуыэюя", "йъь",
        "окно", "справка", "Соединенные Штаты", "Соединенное Королевство", "Великобритания", "Поделиться", "Отправить",
        "реестр: ", "имя", "дисплей", "ссылка", "сеанс", "программа", "программы", "программ", "меню", "Dock",
        "удал", "лиценз", "обновлен", "файл", "файла", "файлов", "снимок", "снимка", "снимков",
        # Ассистент первого запуска: «Привет» — одно из приветствий на разных языках, «Английский» — подпись карточки языка
        # по-русски (на карточке — оба языка)
        "Привет", "Английский",
        # MenuProvider: по каким названиям узнаются пункты меню самой программы («О программе», «Настройки», «Выход»)
        "о программе", "настройки", "параметры", "настроить krita", "выйти", "выход", "помощь", "изменить", "правка",
        "редактирование",
        # TextRecognizer: таблица кириллических букв, похожих на латинские (не показывается)
        "аАвВеЕкКмМнНоОрРсСтТуУхХ",
        # SearchService: функции калькулятора, слова валют, «настройки» в запросе
        "пи", "корень", "гривн", "доллар", "евро", "руб", "тенге", "юан", "настройка"}


def unescape(s):
    def rep(m):
        e = m.group(0)
        if e.startswith("\\u"):
            return chr(int(e[2:], 16))
        return {"\\n": "\n", "\\t": "\t", '\\"': '"', "\\\\": "\\", "\\'": "'"}.get(e, e)
    return re.sub(r"\\u[0-9a-fA-F]{4}|\\.", rep, s)


def literals(src):
    """(начало, конец, префикс, текст) строковых литералов; комментарии и символы пропускаются."""
    i, n, out = 0, len(src), []
    while i < n:
        c = src[i]
        if src.startswith("//", i):
            j = src.find("\n", i)
            i = n if j < 0 else j
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            i = n if j < 0 else j + 2
        elif c == "'":
            j = i + 1
            while j < n and src[j] != "'":
                j += 2 if src[j] == "\\" else 1
            i = j + 1
        elif c == '"':
            k = i
            while k > 0 and src[k - 1] in "Lu8U":
                k -= 1
            prefix = "" if k > 0 and (src[k - 1].isalnum() or src[k - 1] == "_") else src[k:i]
            j = i + 1
            while j < n and src[j] != '"' and src[j] != "\n":
                j += 2 if src[j] == "\\" else 1
            out.append((k if prefix else i, j + 1, prefix, src[i + 1:j]))
            i = j + 1
        else:
            i += 1
    return out


def ui_strings():
    found = {}
    for d, _, fs in sorted(os.walk(os.path.join(ROOT, "src"))):
        for f in sorted(fs):
            if not f.endswith((".cpp", ".h")) or f in SKIP_FILES:
                continue
            p = os.path.join(d, f)
            src = io.open(p, encoding="utf-8", errors="replace").read()
            groups = []
            for t in literals(src):
                between = re.sub(r"//[^\n]*|/\*.*?\*/", "", src[groups[-1][-1][1]:t[0]], flags=re.S) if groups else "x"
                if groups and between.strip() == "":
                    groups[-1].append(t)
                else:
                    groups.append([t])
            for g in groups:
                if g[0][2] != "L":
                    continue
                text = "".join(unescape(t[3]) for t in g)
                if not CYR.search(text) or text in SKIP:
                    continue
                start = max(src.rfind(";", 0, g[0][0]), src.rfind("{", 0, g[0][0]), src.rfind("}", 0, g[0][0]))
                if any(k in src[start + 1:g[0][0]] for k in SKIP_CALLS):
                    continue
                # синонимы поиска Spotlight («settings параметры настройки windows»), имена программ на двух языках
                # («Calculator|Калькулятор») и раскладка клавиатуры — не интерфейс
                if f == "SearchService.cpp" and ((" " in text and text == text.lower()) or "|" in text or text.startswith("ёйцукен")):
                    continue
                line = src.count("\n", 0, g[0][0]) + 1
                found.setdefault(text, "%s:%d" % (os.path.relpath(p, ROOT).replace("\\", "/"), line))
    menus = os.path.join(ROOT, "config", "menus")
    for f in sorted(os.listdir(menus)):
        src = io.open(os.path.join(menus, f), encoding="utf-8").read()
        for t in literals(src):
            text = unescape(t[3])
            if CYR.search(text):
                found.setdefault(text, "config/menus/%s:%d" % (f, src.count("\n", 0, t[0]) + 1))
    return found


def table():
    text = io.open(os.path.join(ROOT, "config", "lang", "en.json"), encoding="utf-8").read()
    text = re.sub(r"^\s*//.*$", "", text, flags=re.M)
    return json.loads(text)


def main():
    found, en = ui_strings(), table()
    # Пункты config/menus переводятся через lang::trc("меню", …): сначала «меню|строка», потом сама строка
    todo = [(w, s) for s, w in found.items() if s not in en and not (w.startswith("config/menus/") and "меню|" + s in en)]
    for w, s in sorted(todo):
        print("%s\t%s" % (w, json.dumps(s, ensure_ascii=False)))
    if "--unused" in sys.argv:
        for k in en:
            base = k.split("|", 1)[-1]
            if base not in found:
                print("unused\t%s" % json.dumps(k, ensure_ascii=False))
    print("строк интерфейса: %d, без перевода: %d" % (len(found), len(todo)), file=sys.stderr)
    return 1 if todo else 0


if __name__ == "__main__":
    sys.exit(main())
